using System;
using System.Linq;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;

namespace Kans.Interop;

public static unsafe partial class Host
{
    private sealed record Table(ScriptField[] Fields, JsonObject Defaults);
    private static readonly Dictionary<string, Table> tables = new();
    private static readonly HashSet<string> warnings = new();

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
                testReply = key.StartsWith("action:", StringComparison.Ordinal)
                    ? InputAction.Mapping(key.Substring(7)) : TestCommand(key).ToJsonString();
                return Encoding.UTF8.GetByteCount(testReply);
            }
            return Encoding.UTF8.GetBytes(testReply, new Span<byte>(output, capacity));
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
