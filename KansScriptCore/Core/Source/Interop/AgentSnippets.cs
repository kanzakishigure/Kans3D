using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Diagnostics;
using System.Diagnostics.CodeAnalysis;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.Loader;
using System.Text;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using Kans.Editor;

namespace Kans.Interop;

public static unsafe partial class Host
{
    // Route output by execution context. A late write from timed-out code must never reach MCP stdout.
    private sealed class AgentConsole : TextWriter
    {
        private static readonly AsyncLocal<AgentContext?> current = new();
        private static bool installed;
        private readonly TextWriter original;
        private readonly AgentContext? previous;
        public override Encoding Encoding => original.Encoding;
        private AgentConsole(TextWriter writer) => original = writer;
        internal AgentConsole(AgentContext context) : this(Console.Out)
        {
            if (!installed)
            {
                Console.SetOut(new AgentConsole(Console.Out));
                Console.SetError(new AgentConsole(Console.Error));
                installed = true;
            }
            previous = current.Value;
            current.Value = context;
        }
        public override void Write(char value) => Write(value.ToString());
        public override void Write(string? value)
        {
            if (current.Value is { } receiver) receiver.ConsoleText(value);
            else original.Write(value);
        }
        public override void WriteLine(string? value) => Write(value + NewLine);
        public override void Flush() => original.Flush();
        protected override void Dispose(bool disposing)
        {
            current.Value = previous;
            base.Dispose(disposing);
        }
    }

    private sealed class SnippetContext(Assembly? project, ScriptContext? scripts) : AssemblyLoadContext(isCollectible: true)
    {
        protected override Assembly? Load(AssemblyName name)
        {
            if (name.Name == typeof(Host).Assembly.GetName().Name) return typeof(Host).Assembly;
            if (name.Name == project?.GetName().Name) return project;
            return scripts?.LoadFromAssemblyName(name);
        }
    }

    private static readonly List<WeakReference> snippetContexts = new();

    [UnconditionalSuppressMessage("SingleFile", "IL3000", Justification = "Hosted ScriptCore and CoreCLR load from separate files.")]
    [UnconditionalSuppressMessage("Trimming", "IL2026", Justification = "Untrimmed project assemblies in the editor only.")]
    private static JsonObject CompileSnippet(string code, string sdk, string directory)
    {
        string compiler = Directory.EnumerateDirectories(Path.Combine(Path.GetDirectoryName(sdk)!, "sdk"))
            .OrderByDescending(p => Version.TryParse(Path.GetFileName(p).Split('-')[0], out var version) ? version : null)
            .Select(p => Path.Combine(p, "Roslyn", "bincore", "csc.dll")).First(File.Exists);
        string source = "using System;\nusing Kans;\nusing Kans.Editor;\nusing System.Text.Json.Nodes;\n" +
            "public static class EditorSnippet {\npublic static object Run(AgentContext context) {\n" +
            "#line 1 \"snippet.cs\"\n" + code + "\n#line hidden\nreturn null;\n}\n}";
        File.WriteAllText(Path.Combine(directory, "run.cs"), source, Encoding.UTF8);
        var platform = (string?)AppContext.GetData("TRUSTED_PLATFORM_ASSEMBLIES") ??
            throw new InvalidOperationException("Cannot find the .NET runtime references");
        var references = new HashSet<string>(platform.Split(Path.PathSeparator, StringSplitOptions.RemoveEmptyEntries));
        references.Add(typeof(Host).Assembly.Location);
        if (s_Path != null)
        {
            references.Add(s_Path);
            foreach (var name in s_Assembly!.GetReferencedAssemblies())
            {
                string candidate = Path.Combine(Path.GetDirectoryName(s_Path)!, name.Name + ".dll");
                if (name.Name != typeof(Host).Assembly.GetName().Name && File.Exists(candidate)) references.Add(candidate);
            }
        }
        File.WriteAllLines(Path.Combine(directory, "refs.rsp"), references.Select(path => "-r:\"" + path + "\""), Encoding.UTF8);
        var info = new ProcessStartInfo(sdk) {
            WorkingDirectory = directory, UseShellExecute = false, RedirectStandardOutput = true,
            RedirectStandardError = true, CreateNoWindow = true, StandardOutputEncoding = Encoding.UTF8
        };
        foreach (string arg in new[] { compiler, "-noconfig", "-nostdlib", "-nologo", "-utf8output",
                     "-target:library", "-debug:portable", "@refs.rsp", "run.cs" })
            info.ArgumentList.Add(arg);
        info.Environment["DOTNET_CLI_UI_LANGUAGE"] = "en";
        info.Environment["VSLANG"] = "1033";
        using var process = Process.Start(info) ?? throw new InvalidOperationException("Cannot start the C# compiler");
        var output = process.StandardOutput.ReadToEndAsync();
        var errors = process.StandardError.ReadToEndAsync();
        if (!process.WaitForExit(60000))
        {
            process.Kill(true);
            process.WaitForExit();
            throw new TimeoutException("C# compiler did not finish in 60 seconds");
        }
        var report = new JsonObject();
        if (process.ExitCode != 0)
        {
            var diagnostics = new JsonArray();
            string text = output.Result + errors.Result;
            foreach (Match match in Regex.Matches(text, @"\((\d+),(\d+)\): (.+)"))
                diagnostics.Add((JsonNode)new JsonObject { ["line"] = int.Parse(match.Groups[1].Value),
                    ["column"] = int.Parse(match.Groups[2].Value), ["message"] = match.Groups[3].Value.Trim() });
            report["error"] = text;
            report["errors"] = diagnostics;
        }
        return report;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    [UnconditionalSuppressMessage("Trimming", "IL2026", Justification = "JIT-only editor code with portable symbols.")]
    [UnconditionalSuppressMessage("Trimming", "IL2075", Justification = "The editor wrapper is compiled at runtime.")]
    private static JsonObject RunSnippet(AgentContext context, JsonObject args, string sdk)
    {
        foreach (var key in args.Select(pair => pair.Key))
            if (key != "code" && key != "timeoutMs") throw new ArgumentException("Unknown cs_run argument " + key);
        if (args["code"] == null) throw new ArgumentException("Pass a C# method body in code");
        int timeout = args["timeoutMs"]?.GetValue<int>() ?? 10000;
        if (timeout <= 0) throw new ArgumentException("timeoutMs must be positive");
        string directory = Directory.CreateTempSubdirectory("Kans snippet ").FullName;
        byte[] binary, symbols;
        try
        {
            var report = CompileSnippet(args["code"]!.GetValue<string>(), sdk, directory);
            if (report.ContainsKey("error")) return report;
            binary = File.ReadAllBytes(Path.Combine(directory, "run.dll"));
            symbols = File.ReadAllBytes(Path.Combine(directory, "run.pdb"));
        }
        finally
        {
            try { Directory.Delete(directory, true); }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            {
                Trace.TraceWarning($"Cannot remove {directory}: {ex.Message}");
            }
        }

        var loader = new SnippetContext(s_Assembly, s_Context);
        snippetContexts.RemoveAll(item => !item.IsAlive);
        snippetContexts.Add(new WeakReference(loader));
        var queue = new BlockingCollection<Action>();
        var stopped = new CancellationTokenSource();
        context.Dispatch = (name, input) => {
            var pending = new TaskCompletionSource<JsonObject>(TaskCreationOptions.RunContinuationsAsynchronously);
            queue.Add(() => {
                try { pending.SetResult(context.Invoke(name, input)); }
                catch (Exception error) { pending.SetException(error); }
            }, stopped.Token);
            return pending.Task.WaitAsync(stopped.Token).GetAwaiter().GetResult();
        };
        // User code may never return. Only the editor thread services native operations.
        var task = Task.Factory.StartNew(() => {
            try
            {
                var assembly = loader.LoadFromStream(new MemoryStream(binary), new MemoryStream(symbols));
                var method = assembly.GetType("EditorSnippet", true)!.GetMethod("Run")!;
                object? value = method.Invoke(null, [context]);
                JsonNode? result = value switch
                {
                    null => null, JsonNode node => JsonNode.Parse(node.ToJsonString()),
                    string s => s, bool b => b, int i => i, uint i => i, long i => i, ulong i => i,
                    float f => f, double d => d, decimal d => d,
                    Task => throw new ArgumentException("Return a value, not an unfinished task"),
                    _ => value.ToString()
                };
                return new JsonObject { ["result"] = result, ["errors"] = new JsonArray() };
            }
            catch (Exception error)
            {
                var cause = error.InnerException ?? error;
                var frame = new StackTrace(cause, true).GetFrames().FirstOrDefault(f => f.GetFileLineNumber() > 0);
                return new JsonObject { ["error"] = cause.ToString(), ["errors"] = new JsonArray(new JsonObject {
                    ["line"] = frame?.GetFileLineNumber(), ["column"] = frame?.GetFileColumnNumber(), ["message"] = cause.Message }) };
            }
            finally { loader.Unload(); }
        }, CancellationToken.None, TaskCreationOptions.LongRunning, TaskScheduler.Default);
        var timer = Stopwatch.StartNew();
        try
        {
            while (!task.IsCompleted)
            {
                if (timer.ElapsedMilliseconds >= timeout)
                    return new JsonObject { ["timeout"] = true, ["error"] =
                        "The request timed out. Code may still be running and cannot be stopped safely in this process." };
                if (queue.TryTake(out var action, 2)) action();
            }
            return task.GetAwaiter().GetResult();
        }
        finally { stopped.Cancel(); }
    }
}
