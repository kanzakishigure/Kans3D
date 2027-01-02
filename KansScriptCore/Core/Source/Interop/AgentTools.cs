using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Globalization;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Text;
using System.Text.Json.Nodes;
using Kans.Editor;

namespace Kans.Editor
{
    [AttributeUsage(AttributeTargets.Method, Inherited = false)]
    public sealed class AgentToolAttribute(string name, string description) : Attribute
    {
        public string Name { get; } = name;
        public string Description { get; } = description;
    }

    public sealed class AgentContext
    {
        private ulong handle;
        internal Func<string, JsonObject?, JsonObject>? Dispatch;
        internal AgentContext(ulong id) => handle = id;
        internal void Close()
        {
            lock (Messages)
            {
                if (pending.Length != 0)
                {
                    Messages.Add((JsonNode)pending.ToString());
                    pending.Clear();
                }
                handle = 0;
                Dispatch = null;
            }
        }
        private readonly StringBuilder pending = new();
        private int logged;
        internal void ConsoleText(string? text)
        {
            lock (Messages)
            {
                if (handle == 0 || text == null) return;
                if ((logged += text.Length) > 1048576) throw new InvalidOperationException("Log exceeds the editor reply limit");
                foreach (char ch in text)
                {
                    if (ch != '\n') pending.Append(ch);
                    else
                    {
                        Messages.Add((JsonNode)pending.ToString().TrimEnd('\r'));
                        pending.Clear();
                    }
                }
            }
        }
        internal JsonArray Messages { get; } = new();
        public void Log(string message)
        {
            lock (Messages)
            {
                if (handle == 0) throw new ObjectDisposedException(nameof(AgentContext));
                if ((logged += message.Length + 1) > 1048576) throw new InvalidOperationException("Log exceeds the editor reply limit");
                Messages.Add((JsonNode)message);
            }
        }
        public JsonObject Read(string entity, string path) =>
            Call("read", new() { ["entity"] = entity, ["path"] = path });
        public JsonObject Write(string entity, string path, JsonNode? value) =>
            Call("write", new() { ["entity"] = entity, ["path"] = path, ["value"] = value?.DeepClone() });
        public JsonObject AssetRead(string asset, string path = "") =>
            Call("read", path.Length == 0 ? new() { ["asset"] = asset } : new() { ["asset"] = asset, ["path"] = path });
        public JsonObject AssetWrite(string asset, string revision, string path, JsonNode? value) =>
            Call("write", new() { ["asset"] = asset, ["revision"] = revision,
                                  ["path"] = path, ["value"] = value?.DeepClone() });

        public JsonObject Call(string name, JsonObject? args = null) =>
            Dispatch == null ? Invoke(name, args) : Dispatch(name, args);

        internal unsafe JsonObject Invoke(string name, JsonObject? args)
        {
            if (handle == 0) throw new ObjectDisposedException(nameof(AgentContext));
            var request = new JsonObject { ["name"] = name, ["args"] = args?.DeepClone() ?? new JsonObject() };
            var call = InternalCalls.Api.AgentCall;
            fixed (byte* input = Encoding.UTF8.GetBytes(request.ToJsonString() + "\0"))
            {
                int count = call(handle, input, null, 0);
                if (count <= 0) throw new InvalidOperationException("Editor call unavailable or reply exceeds 8 MiB");
                byte[] data = new byte[count];
                fixed (byte* output = data)
                    if (call(handle, input, output, count) != count) throw new InvalidOperationException("Editor call closed");
                var reply = JsonNode.Parse(data)!.AsObject();
                if (reply["error"] is JsonNode error) throw new InvalidOperationException(error.ToString());
                return reply;
            }
        }
    }
}

namespace Kans.Interop
{
    public static unsafe partial class Host
    {
        private static ulong agentGeneration;
        private static int Dimensions(Type t) => t == typeof(Vector2) ? 2 : t == typeof(Vector3) ? 3 : t == typeof(Vector4) ? 4 : 0;
        private static bool AssetParameter(Type t) => t == typeof(AssetHandle) ||
            (t.Assembly == typeof(AssetHandle).Assembly && t.IsValueType && typeof(IAssetReference).IsAssignableFrom(t));

        private static JsonObject ParameterSchema(ParameterInfo p)
        {
            Type t = p.ParameterType;
            int count = Dimensions(t);
            var schema = new JsonObject();
            if (count > 0)
            {
                schema["type"] = "array";
                schema["items"] = new JsonObject { ["type"] = "number" };
                schema["minItems"] = count;
                schema["maxItems"] = count;
            }
            else if (t.IsEnum)
            {
                schema["type"] = "string";
                schema["enum"] = new JsonArray(Enum.GetNames(t).Select(x => (JsonNode)x).ToArray());
            }
            else if (t == typeof(Entity) || AssetParameter(t))
            {
                schema["type"] = "string";
                schema["description"] = t == typeof(Entity) ? "Decimal entity ID" : t.Name + " ID (source:local)";
            }
            else if (t == typeof(string)) schema["type"] = "string";
            else if (t == typeof(bool)) schema["type"] = "boolean";
            else if (Type.GetTypeCode(t) is >= TypeCode.SByte and <= TypeCode.UInt64)
            {
                schema["type"] = "integer";
                if (t == typeof(int)) { schema["minimum"] = int.MinValue; schema["maximum"] = int.MaxValue; }
                if (t == typeof(uint)) { schema["minimum"] = 0; schema["maximum"] = uint.MaxValue; }
                if (t == typeof(short)) { schema["minimum"] = short.MinValue; schema["maximum"] = short.MaxValue; }
                if (t == typeof(ushort)) { schema["minimum"] = 0; schema["maximum"] = ushort.MaxValue; }
                if (t == typeof(byte)) { schema["minimum"] = 0; schema["maximum"] = byte.MaxValue; }
                if (t == typeof(sbyte)) { schema["minimum"] = sbyte.MinValue; schema["maximum"] = sbyte.MaxValue; }
                if (t == typeof(ulong)) schema["minimum"] = 0;
            }
            else if (t == typeof(float) || t == typeof(double) || t == typeof(decimal)) schema["type"] = "number";
            else throw new ArgumentException($"Unsupported parameter {p.Name} ({t.Name})");
            if (p.HasDefaultValue)
            {
                object? value = p.DefaultValue;
                schema["default"] = value switch
                {
                    null when count > 0 => new JsonArray(Enumerable.Range(0, count).Select(_ => (JsonNode)0).ToArray()),
                    null => null,
                    string s => s,
                    bool b => b,
                    Enum e when Enum.IsDefined(t, e) => e.ToString(),
                    Enum => throw new ArgumentException($"Choose a named enum default for {p.Name}"),
                    _ => JsonNode.Parse(Convert.ToString(value, CultureInfo.InvariantCulture)!)
                };
            }
            return schema;
        }

        [UnconditionalSuppressMessage("Trimming", "IL2067", Justification = "Only hosted ScriptCore asset records are constructed.")]
        private static object Argument(Type t, JsonNode node)
        {
            if (t == typeof(string)) return node.GetValue<string>();
            if (t == typeof(bool)) return node.GetValue<bool>();
            if (t == typeof(sbyte)) return node.GetValue<sbyte>();
            if (t == typeof(byte)) return node.GetValue<byte>();
            if (t == typeof(short)) return node.GetValue<short>();
            if (t == typeof(ushort)) return node.GetValue<ushort>();
            if (t == typeof(decimal)) return node.GetValue<decimal>();
            if (t == typeof(int)) return node.GetValue<int>();
            if (t == typeof(uint)) return node.GetValue<uint>();
            if (t == typeof(long)) return node.GetValue<long>();
            if (t == typeof(ulong)) return node.GetValue<ulong>();
            if (t == typeof(double) && double.IsFinite(node.GetValue<double>())) return node.GetValue<double>();
            if (t == typeof(float) && float.IsFinite(node.GetValue<float>())) return node.GetValue<float>();
            if (t.IsEnum && Enum.IsDefined(t, node.GetValue<string>())) return Enum.Parse(t, node.GetValue<string>());
            if (t == typeof(Entity) && ulong.TryParse(node.GetValue<string>(), out ulong id) && id != 0) return new Entity(id);
            if (AssetParameter(t) && AssetHandle.TryParse(node.GetValue<string>(), out var asset))
                return t == typeof(AssetHandle) ? asset : Activator.CreateInstance(t, asset)!;
            if (Dimensions(t) > 0 && node is JsonArray a && a.Count == Dimensions(t))
            {
                float F(int i) => (float)Argument(typeof(float), a[i]!);
                if (a.Count == 2) return new Vector2(F(0), F(1));
                if (a.Count == 3) return new Vector3(F(0), F(1), F(2));
                return new Vector4(F(0), F(1), F(2), F(3));
            }
            throw new ArgumentException("Expected " + t.Name);
        }

        private static JsonObject DescribeTool(MethodInfo method, AgentToolAttribute tool)
        {
            var parameters = method.GetParameters();
            if (!method.IsPublic || !method.IsStatic || method.IsAbstract || method.ContainsGenericParameters ||
                method.IsDefined(typeof(AsyncStateMachineAttribute)) || parameters.Length == 0 ||
                parameters[0].ParameterType != typeof(AgentContext) ||
                (method.ReturnType != typeof(void) && method.ReturnType != typeof(JsonObject) && method.ReturnType != typeof(JsonArray)))
                throw new ArgumentException("Use a public static synchronous method with AgentContext first and void, JsonObject or JsonArray result");
            if (string.IsNullOrWhiteSpace(tool.Description) || string.IsNullOrEmpty(tool.Name) ||
                tool.Name.Split('.').Any(part => part.Length == 0 || part.Any(c => !char.IsAsciiLetterOrDigit(c) && c != '_')))
                throw new ArgumentException("Give a description and a dotted name using letters, digits and underscores");
            var properties = new JsonObject();
            var required = new JsonArray();
            foreach (var p in parameters.Skip(1))
            {
                properties.Add(p.Name!, ParameterSchema(p));
                if (!p.HasDefaultValue) required.Add((JsonNode)p.Name!);
            }
            return new JsonObject {
                ["name"] = "project." + tool.Name, ["description"] = tool.Description, ["access"] = "all",
                ["schema"] = new JsonObject { ["type"] = "object", ["properties"] = properties,
                    ["required"] = required, ["additionalProperties"] = false }
            };
        }

        [UnconditionalSuppressMessage("Trimming", "IL2026", Justification = "Hosted project assemblies only.")]
        [UnconditionalSuppressMessage("Trimming", "IL2075", Justification = "Hosted project assemblies only.")]
        [UnconditionalSuppressMessage("Trimming", "IL2070", Justification = "Hosted project assemblies only.")]
        private static JsonObject AgentCommand(string key)
        {
            int split = key.IndexOf(':', 6);
            ulong id = ulong.Parse(key.AsSpan(6, split - 6), CultureInfo.InvariantCulture);
            if (InternalCalls.Api.AgentCall(id, null, null, 0) != 0) throw new InvalidOperationException("No editor context");
            var request = JsonNode.Parse(key.Substring(split + 1))!.AsObject();
            if (request.ContainsKey("identity"))
                return new JsonObject { ["generation"] = agentGeneration };
            if (request.ContainsKey("liveContexts"))
            {
                GC.Collect();
                GC.WaitForPendingFinalizers();
                GC.Collect();
                return new JsonObject { ["liveContexts"] = snippetContexts.Count(item => item.IsAlive) };
            }
            var tools = new JsonArray();
            var errors = new JsonArray();
            var context = new AgentContext(id);
            try
            {
                using var console = request.ContainsKey("name") ? new AgentConsole(context) : null;
                if (request["name"]?.GetValue<string>() == "cs_run")
                {
                    var report = RunSnippet(context, request["args"]!.AsObject(), request["sdk"]!.GetValue<string>());
                    context.Close();
                    report["log"] = context.Messages;
                    return report;
                }
                var methods = new Dictionary<string, MethodInfo>();
                const BindingFlags flags = BindingFlags.Static | BindingFlags.Instance | BindingFlags.Public |
                                           BindingFlags.NonPublic | BindingFlags.DeclaredOnly;
                Type[] types;
                try { types = s_Assembly?.GetTypes() ?? []; }
                catch (ReflectionTypeLoadException ex)
                {
                    types = ex.Types.OfType<Type>().ToArray();
                    foreach (var e in ex.LoaderExceptions) errors.Add((JsonNode?)e?.Message);
                }
                var candidates = types.SelectMany(t => t.GetMethods(flags))
                    .Select(m => (Method: m, Tool: m.GetCustomAttribute<AgentToolAttribute>()))
                    .Where(pair => pair.Tool != null).ToArray();
                foreach (var (method, tool) in candidates)
                {
                    try
                    {
                        var schema = DescribeTool(method, tool!);
                        if (candidates.Count(pair => pair.Tool!.Name == tool!.Name) != 1 ||
                            method.DeclaringType!.GetMethods(flags).Count(m => m.Name == method.Name) != 1)
                            throw new ArgumentException("Duplicate tool name or overloaded method");
                        methods.Add("project." + tool!.Name, method);
                        tools.Add((JsonNode)schema);
                    }
                    catch (Exception ex) { errors.Add((JsonNode)$"{method.DeclaringType}.{method.Name}: {ex.Message}"); }
                }
                if (request["name"] == null)
                    return new JsonObject { ["operations"] = tools, ["errors"] = errors };
                if (!methods.TryGetValue(request["name"]!.GetValue<string>(), out var target))
                    throw new ArgumentException("Unknown project tool. Build scripts and call search");
                var args = request["args"]!.AsObject();
                var parameters = target.GetParameters();
                object?[] values = new object?[parameters.Length];
                values[0] = context;
                foreach (var p in parameters.Skip(1))
                {
                    if (!args.Remove(p.Name!, out var value))
                    {
                        if (!p.HasDefaultValue) throw new ArgumentException("Missing " + p.Name);
                        values[p.Position] = p.DefaultValue;
                    }
                    else
                    {
                        try { values[p.Position] = Argument(p.ParameterType, value ?? throw new ArgumentException("Missing value")); }
                        catch (Exception ex) { throw new ArgumentException(p.Name + ": " + ex.Message); }
                    }
                }
                if (args.Count != 0) throw new ArgumentException("Unknown argument " + args.First().Key);
                return new JsonObject { ["result"] = (JsonNode?)target.Invoke(null, values), ["log"] = context.Messages };
            }
            catch (Exception ex)
            {
                return new JsonObject { ["error"] = (ex.InnerException ?? ex).ToString(), ["log"] = context.Messages };
            }
            finally { context.Close(); }
        }
    }
}
