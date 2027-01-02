using System;
using System.Linq;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;
#if !KANS_GAME
using System.Reflection.Metadata;
using System.Reflection.PortableExecutable;
#endif

namespace Kans.Interop;

public static unsafe partial class Host
{
    private sealed record Table(ScriptField[] Fields, JsonObject Defaults);
    private static readonly Dictionary<string, Table> tables = new();
    private static readonly HashSet<string> warnings = new();

    private sealed class AnimatedField(Instance instance, ScriptField field)
    {
        internal readonly Instance Script = instance;
        internal readonly ScriptField Field = field;
        internal readonly Action Restore = field.CaptureOriginal!(instance.Target);
        internal readonly List<Contribution> Layers = new();
    }
    private sealed class Contribution(AnimatedField target, ulong handle)
    {
        internal readonly AnimatedField Target = target;
        internal readonly ulong Handle = handle;
        internal Vector4 Sample;
    }
    private static ulong nextContribution;
    private static readonly Dictionary<ulong, Contribution> contributions = new();
    private static readonly Dictionary<(ulong, ScriptField), AnimatedField> animated = new();

    private static void RestoreCinematics(Instance? instance = null)
    {
        if (animated.Count == 0) return;
        foreach (var pair in animated)
        {
            var target = pair.Value;
            if (instance != null && target.Script != instance) continue;
            target.Restore();
            foreach (var layer in target.Layers) contributions.Remove(layer.Handle);
            animated.Remove(pair.Key);
        }
    }

    private static Contribution? ResolveContribution(ulong owner, ulong slot, string path, string type)
    {
        int split = path.LastIndexOf('/');
        string script = path[7..split], name = path[(split + 1)..];
        if (!groups.TryGetValue(owner, out var group) || !fieldTables.TryGetValue(script, out var fields))
            return null;
        Instance? instance = null;
        foreach (var item in group)
            if (!item.Removed && item.Class == script && (slot == 0 || item.ID == slot))
            {
                if (instance != null) return null;
                instance = item;
            }
        if (instance == null) return null;
        var field = Array.Find(fields, f => f.Name == name);
        if (field == null)
            foreach (var candidate in fields)
                if (candidate.CinematicType == type && Array.IndexOf(candidate.Aliases, name) >= 0)
                {
                    if (field != null) return null;
                    field = candidate;
                }
        if (field == null || field.CinematicType != type) return null;
        ApplyPending(instance);
        var key = (instance.Handle, field);
        if (!animated.TryGetValue(key, out var target))
            animated.Add(key, target = new(instance, field));
        var layer = new Contribution(target, ++nextContribution);
        contributions.Add(layer.Handle, layer);
        return layer;
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static ulong CinematicField(ulong handle, ulong owner, ulong slot, byte* path, byte* type, PropertyValue* value)
    {
        try
        {
            if (!contributions.TryGetValue(handle, out var layer))
            {
                if (value == null || !s_Playing) return 0;
                layer = ResolveContribution(owner, slot, Read(path), Read(type));
                if (layer == null) return 0;
            }
            var target = layer.Target;
            var layers = target.Layers;
            if (value == null)
            {
                contributions.Remove(handle);
                layers.Remove(layer);
                if (layers.Count == 0)
                {
                    animated.Remove((target.Script.Handle, target.Field));
                    target.Restore();
                }
                else target.Field.WriteSample!(target.Script.Target, layers[^1].Sample);
                return 0;
            }
            if (layers.Count == 0 || layers[^1] != layer)
            {
                layers.Remove(layer);
                layers.Add(layer);
            }
            layer.Sample = new(value->X, value->Y, value->Z, value->W);
            target.Field.WriteSample!(target.Script.Target, layer.Sample);
            return layer.Handle;
        }
        catch (Exception ex) { Error(ex, null, null); return 0; }
    }

    internal static void WarnField(string name, string type, string expected)
    {
        string message = $"Cannot convert script field {name} from {type} to {expected}. Keeping stored data.";
        if (warnings.Add(message)) Log.Warn(message);
    }

    private static Table Describe(string name)
    {
        if (tables.TryGetValue(name, out var table)) return table;
        var fields = FieldsFor(name);
        object? sample = null;
        try { if (fields.Length > 0) sample = s_Registry!.Create(name); }
        catch (Exception ex) { Error(ex, null, name); }
        return tables[name] = new(fields, ScriptField.CaptureAll(sample, fields));
    }

    private static void ApplyPending(Instance i)
    {
        if (i.Pending == null) return;
        var data = i.Pending;
        i.Pending = null;
        ScriptField.Restore(i.Target, Describe(i.Class).Fields, data);
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static int Fields(ulong owner, ulong slot, byte* name, byte* input, byte* buffer, int capacity)
    {
        try
        {
            string key = Read(name);

            if (s_Registry == null || Array.IndexOf(s_Registry.Names,key) < 0) return -1;
            Instance? i = null;
            if (groups.TryGetValue(owner,out var group)) i = group.Find(x=>x.ID == slot && x.Class == key);
            JsonObject? preview = null;
            if (input != null && owner == 0)
            {
                preview = JsonNode.Parse(Read(input))!.AsObject();
                if (preview["$validate"] is JsonObject candidate)
                {
                    string field = candidate["name"]!.GetValue<string>();
                    var descriptor = Describe(key).Fields.Single(f => f.Name == field);
                    try
                    {
                        descriptor.Validate(candidate["value"]);
                    }
                    catch (Exception ex)
                    {
                        return Reply(new JsonObject { ["error"] = ex.Message }, buffer, capacity);
                    }
                    return Reply(new JsonObject { ["valid"] = true }, buffer, capacity);
                }
                foreach (var pair in preview.ToArray())
                    preview[pair.Key] = JsonNode.Parse(pair.Value!.GetValue<string>());
            }
            else if (input != null)
            {
                if (i == null) return -1;
                try
                {
                    var values = JsonNode.Parse(Read(input))!.AsObject();
                    if (values["$enabled"] is JsonNode state && i.Script != null)
                    {
                        Enable(i.Script,state.GetValue<bool>());
                        return 0;
                    }
                    foreach (var pair in values.ToArray())
                        values[pair.Key] = JsonNode.Parse(pair.Value!.GetValue<string>());
                    i.Pending = values;
                    if (i.Awake) ApplyPending(i);
                }
                catch (Exception ex) { Fail(i,ex); }
                return 0;
            }
            var table = Describe(key);
            var rows = new JsonArray();
            foreach (var f in table.Fields)
            {
                var row = f.Info.DeepClone();
                row["default"] = table.Defaults[f.Name]?.DeepClone();
                if (i != null) row["live"] = f.Capture(i.Target);
                if (preview != null)
                {
                    var stored = f.Stored(preview);
                    row["restored"] = stored != null;
                    row["authored"] = (stored ?? table.Defaults[f.Name])?.DeepClone();
                }
                var aliases = new JsonArray();
                foreach (var alias in f.Aliases) aliases.Add((JsonNode?)JsonValue.Create(alias));
                row["aliases"] = aliases;
                rows.Add(row);
            }
            return Reply(rows, buffer, capacity);
        }
        catch (Exception ex) { Error(ex); return -1; }
    }

    private static int Reply(JsonNode result, byte* buffer, int capacity)
    {
        string text = result.ToJsonString();
        int size = Encoding.UTF8.GetByteCount(text);
        if (size <= capacity) Encoding.UTF8.GetBytes(text, new Span<byte>(buffer, capacity));
        return size;
    }

#if !KANS_GAME
    // Inspect the exact release images without changing Play's registry or instances.
    private static string InspectExport(string request)
    {
        try
        {
            if (request == "close")
            {
                try { inspectionLifetime?.Close(); }
                finally
                {
                    inspectionLifetime = null;
                    inspection?.Context.Unload();
                    inspection = null;
                }
                return "ok";
            }
            var query = JsonNode.Parse(request)!.AsObject();
            if (query["references"] is JsonObject assemblies)
            {
                // Scan the published game and its libraries, including generated code. A component
                // passed to AddComponent<T> is a type reference even without a constructor call.
                var names = new HashSet<string>(StringComparer.Ordinal);
                foreach (var file in assemblies)
                {
                    using var stream = System.IO.File.OpenRead(file.Value!.GetValue<string>());
                    using var image = new PEReader(stream);
                    var metadata = image.GetMetadataReader();
                    foreach (var handle in metadata.TypeReferences)
                    {
                        var type = metadata.GetTypeReference(handle);
                        var outer = type;
                        while (outer.ResolutionScope.Kind == HandleKind.TypeReference)
                            outer = metadata.GetTypeReference((TypeReferenceHandle)outer.ResolutionScope);
                        var space = metadata.GetString(outer.Namespace);
                        if ((space.StartsWith("System.Reflection", StringComparison.Ordinal) &&
                             !metadata.GetString(type.Name).EndsWith("Attribute", StringComparison.Ordinal)) ||
                            space.StartsWith("Microsoft.CSharp.RuntimeBinder", StringComparison.Ordinal))
                            names.Add("*");
                        if (space == "Kans" || space.StartsWith("Kans.", StringComparison.Ordinal))
                            names.Add(metadata.GetString(type.Name));
                    }
                    foreach (var handle in metadata.MemberReferences)
                    {
                        var member = metadata.GetMemberReference(handle);
                        if (member.Parent.Kind != HandleKind.TypeReference) continue;
                        var type = metadata.GetTypeReference((TypeReferenceHandle)member.Parent);
                        if (metadata.GetString(type.Namespace) == "System" &&
                            metadata.GetString(type.Name) == "Type" &&
                            metadata.GetString(member.Name) is "GetMethod" or "GetProperty" or "GetMember" or "InvokeMember")
                            names.Add("*");
                        if (metadata.GetString(type.Namespace) == "Kans")
                            names.Add(metadata.GetString(member.Name));
                    }
                }
                return new JsonArray(names.Select(n => JsonValue.Create(n)).ToArray()).ToJsonString();
            }
            if (query["images"] is JsonObject files)
            {
                if (inspection != null) throw new InvalidOperationException("Another export is using scripts");
                var images = new Dictionary<string, byte[]>(StringComparer.OrdinalIgnoreCase);
                foreach (var file in files)
                    images.Add(file.Key, System.IO.File.ReadAllBytes(file.Value!.GetValue<string>()));
                inspectionLifetime = new PlayContext(0, 0);
                try
                {
                    using var scope = new UI.ScriptScope(inspectionLifetime);
                    LoadHosted("GameScripts", images, true);
                }
                catch
                {
                    inspectionLifetime.Close();
                    inspectionLifetime = null;
                    throw;
                }
                return "ok";
            }
            using var lifetime = new UI.ScriptScope(inspectionLifetime!);
            var registry = inspection!.Value.Registry;
            string name = query["class"]!.GetValue<string>();
            if (!registry.Names.Contains(name)) throw new ArgumentException($"Missing script class {name}");
            var saved = query["fields"]!.AsObject();
            foreach (var pair in saved.ToArray())
                saved[pair.Key] = JsonNode.Parse(pair.Value!.GetValue<string>());
            var rows = new JsonArray();
            var fields = registry.Fields(name);
            var sample = fields.Length == 0 ? null : registry.Create(name);
            foreach (var field in fields)
            {
                var value = field.Stored(saved);
                if (value != null)
                {
                    field.Validate(value["value"]);
                    field.Apply(sample!, value["value"]);
                }
                else if (saved.ContainsKey(field.Name) || field.Aliases.Any(saved.ContainsKey))
                    throw new ArgumentException($"Incompatible field {name}.{field.Name}");
                rows.Add((JsonNode)new JsonObject { ["name"] = field.Name, ["authored"] = field.Capture(sample) });
            }
            return rows.ToJsonString();
        }
        catch (Exception ex) { return ex.Message; }
    }
#endif
    private static string testReply = "";

    // Null output starts a command. Copying its reply never executes it again.
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static int ProjectCommand(byte* name, byte* output, int capacity)
    {
        try
        {
            if (output == null)
            {
                string key = Read(name);
#if KANS_GAME
                if (!key.StartsWith("action:", StringComparison.Ordinal)) return -1;
                testReply = InputAction.Mapping(key.Substring(7));
#else
                testReply = RuntimeFeature.IsDynamicCodeSupported && key.StartsWith("export:", StringComparison.Ordinal)
                    ? InspectExport(key.Substring(7)) : RuntimeFeature.IsDynamicCodeSupported && key.StartsWith("agent:", StringComparison.Ordinal)
                    ? AgentCommand(key).ToJsonString() : key.StartsWith("action:", StringComparison.Ordinal)
                    ? InputAction.Mapping(key.Substring(7)) : TestCommand(key).ToJsonString();
#endif
                int count = Encoding.UTF8.GetByteCount(testReply);
                if (count > 8 * 1024 * 1024) testReply = "";
                return count;
            }
            try { return Encoding.UTF8.GetBytes(testReply, new Span<byte>(output, capacity)); }
            finally { testReply = ""; }
        }
        catch (Exception) { return -1; }
    }
    private sealed record Saved(ulong Owner, ulong Slot, string Name, bool Enabled, bool Awake, bool Started, int Rank, string Values);
    [MethodImpl(MethodImplOptions.NoInlining)]
    private static List<Saved> SaveInstances()
    {
        var saved = new List<Saved>();
        Rebuild();
        foreach (var i in ordered)
        {
            if (i.Removed) continue;
            bool enabled = !i.Failed && (i.Script?.Requested ?? true);
            string values = "{}";
            try { values = (i.Pending ?? ScriptField.CaptureAll(i.Target,Describe(i.Class).Fields)).ToJsonString(); }
            catch (Exception ex) { Error(ex,i.Owner,i.Class); enabled = false; }
            saved.Add(new(i.Owner.ID,i.ID,i.Class,enabled,i.Awake,i.Started,i.Rank,values));
        }
        foreach (var i in services)
        {
            string values = "{}";
            try { values = ScriptField.CaptureAll(i.Target, FieldsFor(i.Class)).ToJsonString(); }
            catch (Exception ex) { Error(ex, null, i.Class); }
            saved.Add(new(0,0,i.Class,!i.Failed,true,true,0,values));
        }
        return saved;
    }

    internal static void TraceAssetFields()
    {
        static void Trace(string name, object target)
        {
            s_Registry!.TraceAssets(name, target, RuntimeAsset.Mark);
            // The codecs also descend into nested serializable records.
            ScriptField.CaptureAll(target, FieldsFor(name));
        }
        foreach (var i in ordered)
            if (i.Target != null) Trace(i.Class, i.Target);
        foreach (var i in services)
            if (i.Target != null) Trace(i.Class, i.Target);
    }

    private static void ResumeInstances(List<Saved> saved)
    {
        UI.SetPlaying(true);
        foreach (var item in saved)
        {
            if (item.Owner == 0) continue;
            try
            {
                var i = Attach(item.Owner,item.Name,item.Slot,item.Enabled);
                i.Awake = item.Awake;
                i.Started = item.Started;
                i.Rank = item.Rank;
                i.Pending = JsonNode.Parse(item.Values)!.AsObject();
            }
            catch (Exception ex)
            {
                Error(ex,null,item.Name,item.Owner);
                Scene.Call(SceneOp.EnableScript,item.Owner,item.Slot,size:0);
            }
        }
        Rebuild();
        foreach (var i in ordered)
            try { ApplyPending(i); }
            catch (Exception ex) { Fail(i,ex); }
        StartServices(saved);
        foreach (var i in ordered) Activate(i);
    }
}
