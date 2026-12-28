using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Diagnostics.CodeAnalysis;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Text.Json.Nodes;
using System.Threading.Tasks;

namespace Kans
{
    /// <summary>Tests run on the game thread. Yield with Frames or Until. Cancellation and timeouts cannot interrupt code that never returns or yields.</summary>
#if KANS_GAME
    [Conditional("KANS_INCLUDE_PROJECT_TESTS")]
#endif
    [AttributeUsage(AttributeTargets.Method)]
    public sealed class GameTestAttribute(string scene = "") : Attribute
    {
        public string Scene { get; } = scene;
    }

    public sealed class GameTest
    {
        private TaskCompletionSource? pending;
        internal JsonArray Events = new();
        public void Input(JsonObject item) => Events.Add((JsonNode)item);
        public void Key(string key, double seconds) => Input(new() { ["key"] = key, ["hold"] = seconds });
        internal string File = "";
        internal int Line;
        public async Task Frames(int count = 1, [CallerFilePath] string file = "", [CallerLineNumber] int line = 0)
        {
            File = file;
            Line = line;
            for (int index = 0; index < count; ++index)
            {
                if (pending != null) throw new InvalidOperationException("Already waiting for a frame");
                pending = new();
                await pending.Task;
            }
        }
        public async Task Until(Func<bool> condition, [CallerFilePath] string file = "", [CallerLineNumber] int line = 0)
        {
            while (!condition()) await Frames(1, file, line);
        }
        internal void Tick()
        {
            var wake = pending;
            pending = null;
            wake?.SetResult();
        }
        private sealed class Assertion(string message, string file, int line) : Exception(message)
        {
            internal string File { get; } = file;
            internal int Line { get; } = line;
        }

        internal static (string, int)? Location(Exception error) =>
            error is Assertion assertion ? (assertion.File, assertion.Line) : null;

        public static void Equal<T>(T expected, T actual, [CallerFilePath] string file = "", [CallerLineNumber] int line = 0)
        {
            if (!EqualityComparer<T>.Default.Equals(expected, actual))
                throw new Assertion($"Expected {expected}, got {actual}", file, line);
        }
        public static void True(bool value, [CallerFilePath] string file = "", [CallerLineNumber] int line = 0) => Equal(true, value, file, line);
        public static void Close(double expected, double actual, double tolerance = 0.001, [CallerFilePath] string file = "", [CallerLineNumber] int line = 0)
        {
            if (!(Math.Abs(expected - actual) <= tolerance))
                throw new Assertion($"Expected {expected} within {tolerance}, got {actual}", file, line);
        }
        public static void Throws<T>(Action action, [CallerFilePath] string file = "", [CallerLineNumber] int line = 0) where T : Exception
        {
            try { action(); }
            catch (T) { return; }
            catch (Exception ex) { throw new Assertion($"Expected {typeof(T).Name}, got {ex.GetType().Name}", file, line); }
            throw new Assertion($"Expected {typeof(T).Name}, got no exception", file, line);
        }
    }
}

namespace Kans.Interop
{
    public static unsafe partial class Host
    {
#if KANS_GAME
        private static void ClearTests() { }
#else
        private static GameTest? runningTest;
        private static Task? testTask;
        private static MethodInfo[]? testMethods;
        private static void ClearTests()
        {
            testMethods = null;
            runningTest = null;
            testTask = null;
        }

        // Only the editor loads project assemblies and their debug symbols.
        [UnconditionalSuppressMessage("Trimming", "IL2026")]
        [UnconditionalSuppressMessage("Trimming", "IL2070", Justification = "Project assemblies are loaded untrimmed by the editor.")]
        private static JsonObject TestCommand(string command)
        {
            try
            {
                if (command == "clear") { ClearTests(); return new(); }
                if (s_Assembly == null) throw new Exception("Build scripts first");
                testMethods ??= s_Assembly.GetTypes()
                    .SelectMany(t => t.GetMethods(BindingFlags.Static | BindingFlags.Public |
                                                   BindingFlags.NonPublic | BindingFlags.DeclaredOnly))
                    .Where(m => m.IsDefined(typeof(GameTestAttribute)))
                    .OrderBy(m => m.DeclaringType!.FullName + "." + m.Name, StringComparer.Ordinal).ToArray();
                if (command == "list")
                {
                    var rows = new JsonArray();
                    foreach (var method in testMethods)
                        rows.Add((JsonNode)new JsonObject { ["name"] = method.DeclaringType!.FullName + "." + method.Name,
                                                  ["scene"] = method.GetCustomAttribute<GameTestAttribute>()!.Scene });
                    return new() { ["tests"] = rows };
                }
                if (command == "tick") runningTest!.Tick();
                else
                {
                    var method = testMethods[int.Parse(command)];
                    runningTest = new();
                    if (method.ReturnType != typeof(Task))
                        throw new Exception("Use a static Task method with a GameTest argument");
                    testTask = (Task)method.Invoke(null, new object[] { runningTest })!;
                }
                if (testTask!.IsCompleted)
                {
                    testTask.GetAwaiter().GetResult();
                    return new() { ["result"] = "passed" };
                }
                var events = runningTest!.Events;
                runningTest.Events = new();
                return new() { ["events"] = events, ["file"] = runningTest.File, ["line"] = runningTest.Line };
            }
            catch (Exception e)
            {
                var failure = e.GetBaseException();
                var location = GameTest.Location(failure);
                var frame = new StackTrace(failure, true).GetFrames().FirstOrDefault(f =>
                    f.GetMethod()?.DeclaringType?.Assembly == s_Assembly && f.GetFileLineNumber() > 0);
                return new() { ["result"] = "failed", ["file"] = location?.Item1 ?? frame?.GetFileName() ?? "",
                               ["line"] = location?.Item2 ?? frame?.GetFileLineNumber() ?? 0, ["message"] = failure.Message };
            }
        }
#endif
    }
}

