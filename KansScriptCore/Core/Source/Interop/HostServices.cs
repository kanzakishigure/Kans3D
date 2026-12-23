using System;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text.Json.Nodes;

namespace Kans.Interop;

public static unsafe partial class Host
{
    private static readonly List<Instance> services = new();
    // Build generated field tables once per type at attachment. Avoid compiling
    // registry code or constructing metadata while the switch is in progress.
    private static readonly Dictionary<string, ScriptField[]> fieldTables = new();
    private static ScriptField[] FieldsFor(string name)
    {
        if (!fieldTables.TryGetValue(name, out var fields))
            fieldTables[name] = fields = s_Registry!.Fields(name);
        return fields;
    }

    internal static T Service<T>() where T : GameService
    {
        foreach (var i in services)
            if (i.Target is T value) return value;
        throw new InvalidOperationException($"No active service {typeof(T)}");
    }

    private static void StartServices(List<Saved>? saved = null)
    {
        if (s_Registry == null) return;
        foreach (string name in s_Registry.ServiceNames)
        {
            try
            {
                FieldsFor(name);
                var target = (GameService)s_Registry.Create(name)!;
                var i = new Instance { Target = target, Class = name, Handle = ++s_NextHandle,
                    Order = s_Registry.Order(target) };
                i.Context = target.Lifetime = new(i.Handle, i.Order) { Label = $"service={name}" };
                live.Add(i.Handle, i);
                services.Add(i);
                var prior = saved?.Find(row => row.Owner == 0 && row.Name == name);
                if (prior != null)
                {
                    i.Started = i.Awake = true;
                    i.Failed = !prior.Enabled;
                    i.Pending = JsonNode.Parse(prior.Values)!.AsObject();
                }
            }
            catch (Exception ex) { Error(ex, null, name); }
        }
        services.Sort(Compare);
        foreach (var i in services)
            if (i.Pending != null)
                try
                {
                    ScriptField.Restore(i.Target, FieldsFor(i.Class), i.Pending);
                    i.Pending = null;
                }
                catch (Exception ex) { Fail(i, ex); }
        RunServices(GameService.Phase.Awake);
        RunServices(GameService.Phase.Start);
    }

    private static void RunServices(GameService.Phase phase)
    {
        foreach (var i in services)
        {
            if (i.Failed && phase != GameService.Phase.Destroy) continue;
            if (phase == GameService.Phase.Awake && i.Awake || phase == GameService.Phase.Start && i.Started) continue;
            if (phase == GameService.Phase.Awake) i.Awake = true;
            if (phase == GameService.Phase.Start) i.Started = true;
            using var scope = new UI.ScriptScope(i.Context);
            try { ((GameService)i.Target).Invoke(phase); }
            catch (Exception ex) { Fail(i, ex); }
        }
    }

    private static void ClearDestroyedReferences()
    {
        if (s_Registry == null) return;
        foreach (var i in new List<Instance>(live.Values))
        {
            if (i.Released || i.Failed) continue;
            using var scope = new UI.ScriptScope(i.Context);
            try
            {
                foreach (var field in FieldsFor(i.Class)) field.ClearDestroyed?.Invoke(i.Target);
            }
            catch (Exception ex) { Fail(i, ex); }
        }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static void SceneEvent(int kind, ulong ticket, float progress, byte* path, byte* detail)
    {
        try
        {
            var load = SceneManager.Pending;
            if (load?.Ticket != ticket) load = null;
            switch (kind)
            {
                case 0:
                    SceneManager.Current = new(Read(path), Read(detail));
                    if (Scene.LostReferences) ClearDestroyedReferences();
                    Scene.LostReferences = false;
                    Scene.Unloading = false;
                    break;
                case 1:
                    if (load != null) load.Progress = progress;
                    break;
                case 2:
                    if (load != null)
                    {
                        load.Switching = true;
                        SceneManager.Switching = load;
                        SceneManager.Pending = null;
                    }
                    Scene.Unloading = true;
                    SceneManager.Unloading.Invoke(SceneManager.Current);
                    break;
                case 3:
                    if (SceneManager.Switching is { } active)
                    {
                        active.IsDone = true;
                        SceneManager.Switching = null;
                    }
                    RunServices(GameService.Phase.Loaded);
                    SceneManager.Loaded.Invoke(SceneManager.Current);
                    break;
                case 4:
                    if (load != null) { load.Error = Read(detail); load.IsDone = true; }
                    break;
            }
        }
        catch (Exception ex) { Error(ex); }
    }
}
