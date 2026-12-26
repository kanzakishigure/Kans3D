using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json.Nodes;

namespace Kans
{
    [AttributeUsage(AttributeTargets.Field)]
    public sealed class ExposeToCinematicsAttribute : Attribute { }
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property)]
    public sealed class SerializeAttribute : Attribute { }
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property)]
    public sealed class HideInInspectorAttribute : Attribute { }
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property)]
    public sealed class TooltipAttribute(string text) : Attribute { public string Text => text; }
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property)]
    public sealed class HeaderAttribute(string text) : Attribute { public string Text => text; }
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property)]
    public sealed class RangeAttribute(double from, double to) : Attribute
    {
        public double From => from;
        public double To => to;
    }
    [AttributeUsage(AttributeTargets.Field | AttributeTargets.Property, AllowMultiple = true)]
    public sealed class FormerlySerializedAsAttribute(string name) : Attribute { public string Name => name; }
}

namespace Kans.Interop
{
    // Generated delegates are owned by the registry, never by a static generic cache.
    public sealed class FieldCodec<T>(string type, Func<T, JsonNode?> write, Func<JsonNode, T> read, JsonObject? metadata = null)
    {
        public string Type => type;
        public JsonNode? Write(T value) => value is null ? null : write(value);
        public T Read(JsonNode? node) => node == null ? default! : read(node);
        public JsonObject Describe() => new() { ["type"] = type, ["meta"] = metadata?.DeepClone(),
            ["zero"] = Write(default!) };
    }

    public sealed class ScriptField
    {
        internal string Name = "";
        internal string[] Aliases = [];
        internal JsonObject Info = new();
        internal Func<object?, JsonObject> Capture = null!;
        internal Action<object, JsonNode?> Apply = null!;
        internal Action<JsonNode?> Validate = null!;
        internal Action<object>? ClearDestroyed;
        internal string? CinematicType;
        internal Action<object, Vector4>? WriteSample;
        internal Func<object, Action>? CaptureOriginal;
        private static bool Destroyed(object? value) => value is Entity { ID: 0 } or Component { Entity.ID: 0 };

        public static ScriptField Make<T>(string name, string[] aliases, bool hidden, string header,
            string tooltip, double? from, double? to, FieldCodec<T> codec, Func<object,T> get, Action<object,T> set,
            string? cinematicType = null, Func<Vector4,T>? convert = null)
        {
            var info = codec.Describe();
            info["name"] = name;
            info["hidden"] = hidden;
            info["header"] = header;
            info["tooltip"] = tooltip;
            info["from"] = from;
            info["to"] = to;
            if (convert != null)
            {
                info["cinematic"] = true;
                info["width"] = cinematicType switch { "Kans.Vector2" => 2, "Kans.Vector3" => 3,
                    "Kans.Vector4" or "Kans.Color" => 4, _ => 1 };
            }
            return new ScriptField { Name = name, Aliases = aliases, Info = info,
                CinematicType = cinematicType,
                WriteSample = convert == null ? null : (o,v) => set(o,convert(v)),
                CaptureOriginal = convert == null ? null : o => { T original = get(o); return () => set(o,original); },
                Capture = o => new JsonObject { ["type"] = codec.Type, ["value"] = codec.Write(o == null ? default! : get(o)) },
                Apply = (o,n) => set(o,codec.Read(n)),
                Validate = n =>
                {
                    if (n == null && default(T) is not null)
                        throw new ArgumentException("Expected " + codec.Type);
                    codec.Read(n);
                },
                ClearDestroyed = !codec.Type.Contains("ref:", StringComparison.Ordinal) ? null : o =>
                {
                    var value = get(o);
                    if (Destroyed(value)) set(o, default!);
                    else if (value is System.Collections.IList list)
                        for (int n = 0; n < list.Count; ++n)
                            if (Destroyed(list[n])) list[n] = null;
                } };
        }

        internal JsonNode? Stored(JsonObject values)
        {
            var stored = values[Name] ?? Aliases.Select(a => values[a]).FirstOrDefault(v => v != null);
            if (stored == null) return null;
            string type = stored["type"]!.GetValue<string>();
            string expected = Info["type"]!.GetValue<string>();
            var value = stored["value"];
            if (type.StartsWith("enum:",StringComparison.Ordinal) && expected.StartsWith("enum:",StringComparison.Ordinal))
            {
                var names = Info["meta"]!["names"]!.AsArray();
                string text = value!.GetValue<string>();
                if (ulong.TryParse(text,out _) ? type == expected :
                    text.Split(',').All(part => names.Any(n => n!.GetValue<string>() == part.Trim())))
                    return new JsonObject { ["type"] = expected, ["value"] = text };
            }
            else if (type == expected) return stored;
            else if (ConvertNumber(value,type,expected) is JsonNode converted)
                return new JsonObject { ["type"] = expected, ["value"] = converted };
            Host.WarnField(Name,type,expected);
            return null;
        }

        internal static void Restore(object target, ScriptField[] fields, JsonObject values)
        {
            foreach (var f in fields)
                if (f.Stored(values) is JsonNode stored) f.Apply(target,stored["value"]);
        }

        // Compare integer conversions in integer space. A double cannot distinguish adjacent large IDs.
        private static JsonNode? ConvertNumber(JsonNode? node, string type, string expected)
        {
            if (node == null) return null;
            System.Numerics.BigInteger integer;
            if (type is "float" or "double")
            {
                double d = type == "float" ? node.GetValue<float>() : node.GetValue<double>();
                if (expected == "double") return JsonValue.Create(d);
                if (expected == "float" && (double)(float)d == d) return JsonValue.Create((float)d);
                if (!double.IsFinite(d) || Math.Truncate(d) != d) return null;
                integer = new(d);
            }
            else if (type is "int" or "uint" or "long" or "ulong")
                integer = System.Numerics.BigInteger.Parse(node.ToJsonString(), System.Globalization.CultureInfo.InvariantCulture);
            else return null;
            if (expected == "float" && new System.Numerics.BigInteger((float)integer) == integer)
                return JsonValue.Create((float)integer);
            if (expected == "double" && new System.Numerics.BigInteger((double)integer) == integer)
                return JsonValue.Create((double)integer);
            if (expected == "long" && integer >= long.MinValue && integer <= long.MaxValue) return JsonValue.Create((long)integer);
            if (expected == "ulong" && integer >= 0 && integer <= ulong.MaxValue) return JsonValue.Create((ulong)integer);
            if (expected == "int" && integer >= int.MinValue && integer <= int.MaxValue) return JsonValue.Create((int)integer);
            if (expected == "uint" && integer >= 0 && integer <= uint.MaxValue) return JsonValue.Create((uint)integer);
            return null;
        }

        public static FieldCodec<T[]> ArrayOf<T>(FieldCodec<T> element) => new(element.Type + "[]",
            a => new JsonArray(a.Select(element.Write).ToArray()), n => n.AsArray().Select(element.Read).ToArray(), element.Describe());
        public static FieldCodec<List<T>> ListOf<T>(FieldCodec<T> element) => new("List<" + element.Type + ">",
            a => new JsonArray(a.Select(element.Write).ToArray()), n => n.AsArray().Select(element.Read).ToList(), element.Describe());
        public static FieldCodec<T> Record<T>(string type, ScriptField[] fields) where T : new() =>
            new(type, item => CaptureAll(item!,fields), n => {
                object item = new T()!;
                Restore(item, fields, n.AsObject());
                return (T)item;
            }, new JsonObject { ["fields"] = new JsonArray(fields.Select(f => f.Info.DeepClone()).ToArray()),
                ["initial"] = CaptureAll(new T()!, fields) });

        internal static JsonObject CaptureAll(object? item, ScriptField[] fields)
        {
            var result = new JsonObject();
            foreach (var f in fields) result[f.Name] = f.Capture(item);
            return result;
        }

        public static FieldCodec<T> Enumeration<T>(string type, bool flags, string[] names, ulong[] values,
            Func<T,ulong> bits, Func<ulong,T> fromBits) where T : struct, Enum
        {
            JsonNode? Write(T item)
            {
                var code = bits(item);
                int exact = Array.IndexOf(values,code);
                if (exact >= 0) return JsonValue.Create(names[exact]);
                var parts = new List<string>();
                var remaining = code;
                if (flags)
                    for (int j = 0; j < values.Length; ++j)
                        if (values[j] != 0 && (remaining & values[j]) == values[j])
                        {
                            parts.Add(names[j]);
                            remaining &= ~values[j];
                        }
                return JsonValue.Create(remaining == 0 && parts.Count != 0 ? string.Join(", ",parts) :
                    code.ToString(System.Globalization.CultureInfo.InvariantCulture));
            }
            T Read(JsonNode input)
            {
                var text = input.GetValue<string>();
                if (ulong.TryParse(text,out ulong result)) return fromBits(result);
                string[] parts = text.Split(',');
                if (!flags && parts.Length > 1) throw new ArgumentException(text);
                foreach (string part in parts)
                {
                    int index = Array.IndexOf(names,part.Trim());
                    if (index < 0) throw new ArgumentException(text);
                    result |= values[index];
                }
                return fromBits(result);
            }
            return new(type,Write,Read,new JsonObject { ["flags"] = flags,
                ["names"] = new JsonArray(names.Select(s => (JsonNode?)JsonValue.Create(s)).ToArray()),
                ["bits"] = new JsonArray(values.Select(s => (JsonNode?)JsonValue.Create(s)).ToArray()) });
        }

        // `classes`: the script classes of this type, for the lists of the editor.
        public static FieldCodec<T> Reference<T>(string type, params string[] classes) where T : class =>
            new(type, item => {
                var owner = item as Entity ?? (item as Component)?.Entity;
                if (owner?.IsValid != true) return null;
                return new JsonObject { ["$entity"] = owner.ID, ["slot"] = (item as Script)?.InstanceID ?? 0 };
            }, n => {
                    var owner = Scene.Resolve(n["$entity"]!.GetValue<ulong>());
                    if (owner?.IsValid != true) return null!;
                    if (owner is T entity) return entity;
                    ulong slot = n["slot"]?.GetValue<ulong>() ?? 0;
                    if (slot == 0) return owner.GetComponent<T>()!;
                    var all = new List<T>();
                    owner.GetComponents(all);
                    return all.Find(x => (x as Script)?.InstanceID == slot) ?? owner.GetComponent<T>()!;
                }, classes.Length == 0 ? null : new JsonObject {
                    ["classes"] = new JsonArray(classes.Select(c => (JsonNode?)JsonValue.Create(c)).ToArray()) });
    }
}
