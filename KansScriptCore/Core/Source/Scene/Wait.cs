using System;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;
using Kans.Interop;

namespace Kans;

/// <summary>
/// Call on the play thread. Frame, time, condition and event waits resume after Update
/// before LateUpdate. FixedUpdate resumes after the next fixed step, even in the same frame,
/// EndOfFrame after LateUpdate before deferred script removal. Within each phase work
/// runs by ExecutionOrder then registration order. No other wait resumes in its starting frame.
/// Disabling a script leaves its waits active, including waits for signals. They can
/// resume while the script is disabled. Ordinary event subscriptions are removed.
/// Paused frames do not count. Seconds uses scaled scene time, SecondsUnscaled real
/// scene time. Consecutive delays on one clock retain at most one current frame of overshoot.
/// Use async Task or Task&lt;T&gt; for composable methods. Captured Task posts drain
/// after Update. Posts from script callbacks wait until a later frame.
/// At destruction, scene exit, Stop or reload engine waits
/// unwind synchronously by throwing OperationCanceledException from GetResult.
/// Finally and using run unless user code prevents unwinding. After eight nested waits on a closed owner, further continuations are dropped. Plain Task posts are
/// discarded on teardown. Use Join for guaranteed unwinding around external tasks,
/// and pass DestroyToken to stop cooperative producers. ConfigureAwait(false) and
/// worker code run outside the engine's control.
/// </summary>
public static class Wait
{
    internal enum Phase { Update, Fixed, End }
    public static Awaitable NextFrame(CancellationToken token = default) => Frames(1, token);
    public static Awaitable Frames(int count, CancellationToken token = default) => new(token, frames: count);
    public static Awaitable Seconds(double seconds, CancellationToken token = default) => new(token, delay: seconds);
    public static Awaitable SecondsUnscaled(double seconds, CancellationToken token = default) => new(token, delay: seconds, real: true);
    public static Awaitable FixedUpdate(CancellationToken token = default) => new(token, Phase.Fixed);
    public static Awaitable EndOfFrame(CancellationToken token = default) => new(token, Phase.End);
    public static Awaitable Until(Func<bool> condition, CancellationToken token = default) => new(token, test: condition);
    public static Awaitable While(Func<bool> condition, CancellationToken token = default) => new(token, test: condition, invert: true);
    public static async Task Join(Task task, CancellationToken token = default)
    {
        await Until(() => task.IsCompleted, token);
        task.GetAwaiter().GetResult();
    }
    public static async Task<T> Join<T>(Task<T> task, CancellationToken token = default)
    {
        await Join((Task)task, token);
        return task.GetAwaiter().GetResult();
    }

    public readonly struct Awaitable : ICriticalNotifyCompletion
    {
        internal readonly Phase Point;
        internal readonly CancellationToken Token;
        internal readonly Func<bool>? Test;
        internal readonly bool Invert, Real;
        internal readonly double? Delay;
        internal readonly int Frames;
        internal Awaitable(CancellationToken token, Phase point = Phase.Update, int frames = 1,
            double? delay = null, bool real = false, Func<bool>? test = null, bool invert = false)
        {
            Point = point;
            Token = token;
            Frames = frames;
            Delay = delay;
            Real = real;
            Test = test;
            Invert = invert;
        }
        public Awaitable GetAwaiter()
        {
            Scheduler.RequireMainThread();
            return this;
        }
        public bool IsCompleted => false;
        public void OnCompleted(Action continuation) => UnsafeOnCompleted(continuation);
        public void UnsafeOnCompleted(Action continuation) => Scheduler.Schedule(this, continuation, Scheduler.Current);
        public void GetResult()
        {
            Token.ThrowIfCancellationRequested();
            if (Scheduler.Current.Closed) throw new OperationCanceledException();
            if (Scheduler.PredicateError is Exception error) System.Runtime.ExceptionServices.ExceptionDispatchInfo.Throw(error);
        }
    }
}

public sealed class TimerHandle : IDisposable
{
    internal bool Cancelled;
    public void Cancel() => Cancelled = true;
    public void Dispose() => Cancel();
}

public static class Timer
{
    public static TimerHandle After(double seconds, Action action, bool unscaled = false, Script? owner = null)
        => Start(seconds, action, unscaled, owner, false);
    /// <summary>Missed ticks coalesce into one invocation. The next deadline stays on the original grid.</summary>
    public static TimerHandle Every(double seconds, Action action, bool unscaled = false, Script? owner = null)
        => Start(seconds, action, unscaled, owner, true);
    private static TimerHandle Start(double seconds, Action action, bool real, Script? owner, bool repeat)
        => Start(seconds, action, real, owner?.Lifetime ?? Scheduler.Current, repeat);
    internal static TimerHandle Start(double seconds, Action action, bool real, PlayContext context, bool repeat)
    {
        if (!double.IsFinite(seconds) || seconds < 0 || (repeat && seconds == 0))
            throw new ArgumentOutOfRangeException(nameof(seconds), "Use a finite, nonnegative delay and a positive repeat interval.");
        var handle = new TimerHandle();
        Scheduler.Schedule(new(default, delay: seconds, real: real), action, context,
            handle, repeat ? seconds : 0);
        return handle;
    }
}

internal sealed class PlayContext(ulong handle, int order) : SynchronizationContext
{
    internal readonly ulong Handle = handle;
    internal readonly int Order = order;
    internal volatile bool Closed;
    internal string? Label;
    internal int Depth;
    internal bool Warned;
    internal LinkedList<Scheduler.Job>? Jobs;
    internal HashSet<Action>? Subscriptions;
    internal HashSet<Action>? WaitSubscriptions;
    internal bool RegisteringWait;
    private CancellationTokenSource? source;
    internal CancellationToken Token => Closed ? new(true) : (source ??= new()).Token;
    internal void Close()
    {
        if (Closed) return;
        Closed = true;
        using var scope = new UI.ScriptScope(this);
        try { source?.Cancel(); }
        catch (Exception ex) { Host.Report(Handle, ex); }
        source = null;
        Scheduler.Cancel(this);
        Cleanup(ref WaitSubscriptions);
        Unsubscribe();
    }
    internal void Unsubscribe() => Cleanup(ref Subscriptions);
    private static void Cleanup(ref HashSet<Action>? subscriptions)
    {
        if (subscriptions != null)
        {
            var cleanup = subscriptions;
            subscriptions = null;
            foreach (var remove in cleanup) remove();
        }
    }
    public override void Post(SendOrPostCallback d, object? state) => Scheduler.Post(this, d, state);
}

internal static class Scheduler
{
    internal static PlayContext Session = new(0, 0);
    internal static PlayContext Current => SynchronizationContext.Current as PlayContext ?? Session;
    internal static Exception? PredicateError;
    // The runtime raises this on the finalizer thread. Only strings cross into Play.
    private static readonly ConditionalWeakTable<Task, string> taskOwners = new();
    private static readonly System.Collections.Concurrent.ConcurrentQueue<string> errors = new();
    static Scheduler() => TaskScheduler.UnobservedTaskException += Unobserved;
    private static void Unobserved(object? sender, UnobservedTaskExceptionEventArgs args)
    {
        if (sender is not Task task) return;
        taskOwners.TryGetValue(task, out var label);
        try
        {
            foreach (var error in args.Exception.Flatten().InnerExceptions)
            {
                if (error is OperationCanceledException) continue;
                errors.Enqueue($"Unobserved script task {label}: {error}");
            }
        }
        catch { errors.Enqueue($"Unobserved script task {label} (exception formatting failed)"); }
    }
    private static int mainThread;
    internal static ulong FixedStep;
    internal static void Initialize() => mainThread = Environment.CurrentManagedThreadId;
    internal static void RequireMainThread()
    {
        if (Environment.CurrentManagedThreadId != mainThread)
            throw new InvalidOperationException("Use the play main thread. Await Task.Run from a script without ConfigureAwait(false) before using waits, timers or events.");
    }
    internal struct Job
    {
        internal PlayContext Owner;
        internal Wait.Awaitable Waiter;
        internal Action? Run;
        internal TimerHandle? Timer;
        internal double Due, Period;
        internal ulong Frame;
        internal long Sequence;
        internal bool Posted;
    }
    private static readonly Stack<LinkedListNode<Job>> pool = new();
    private static readonly List<LinkedListNode<Job>>[] queues = [new(), new(), new()];
    private static readonly List<LinkedListNode<Job>> ready = new();
    private static ulong pumpedFrame;
    private static volatile bool hasPosts;
    internal static void Reset()
    {
        foreach (var queue in queues) queue.Clear();
        pumpedFrame = FixedStep = 0;
        Session = new(0, 0);
    }
    private static readonly Dictionary<PlayContext, List<Job>> posts = new();
    private static long sequence;
    private static Job running;
    private static Time.Snapshot phaseClock;
    private static double Now(Time.Snapshot clock, bool real) => real ? clock.Unscaled : clock.Seconds;

    internal static void Schedule(Wait.Awaitable wait, Action action, PlayContext owner,
        TimerHandle? timer = null, double period = 0)
    {
        RequireMainThread();
        if (owner.Closed)
        {
            if (timer != null) return;
            if (owner.Depth >= 8)
            {
                if (!owner.Warned)
                    Host.Report(owner.Handle, new InvalidOperationException("Script ignoring cancellation"), disable: false);
                owner.Warned = true;
                return;
            }
            ++owner.Depth;
            try { action(); }
            finally { --owner.Depth; }
            return;
        }
        if (timer == null && owner.Label != null && action.Target is Task task)
            taskOwners.TryAdd(task, owner.Label);
        var clock = running.Run != null && !wait.Delay.HasValue ? phaseClock : Time.Read();
        double start = Now(clock, wait.Real);
        if (timer == null && running.Timer == null && running.Owner == owner &&
            running.Waiter.Delay > 0 && running.Waiter.Real == wait.Real)
            start = Math.Max(running.Due, start - (wait.Real ? clock.RealDelta : clock.Delta));
        Enqueue(queues[(int)wait.Point], new Job { Owner = owner, Waiter = wait, Timer = timer, Run = action,
            Frame = wait.Point == Wait.Phase.Fixed ? FixedStep + 1 : clock.Frame + (ulong)Math.Max(1, wait.Frames), Due = start + (wait.Delay ?? 0),
            Period = period, Sequence = Interlocked.Increment(ref sequence) });
    }

    internal static void Post(PlayContext owner, SendOrPostCallback callback, object? state)
    {
        lock (posts)
            if (!owner.Closed)
            {
                hasPosts = true;
                // A worker must never query the native scene clock.
                ulong frame = Environment.CurrentManagedThreadId == mainThread && SynchronizationContext.Current == owner ? Time.FrameCount + 1 : 0;
                if (!posts.TryGetValue(owner, out var list)) posts.Add(owner, list = new());
                list.Add(new Job { Owner = owner, Run = () => callback(state), Posted = true, Frame = frame,
                    Sequence = Interlocked.Increment(ref sequence) });
            }
    }

    internal static void Cancel(PlayContext owner)
    {
        lock (posts) posts.Remove(owner);
        // Leave empty nodes in the phase buffers until their next compaction.
        while (owner.Jobs?.First is { } node)
        {
            var job = node.Value;
            owner.Jobs.RemoveFirst();
            node.Value = default;
            if (job.Timer == null && !job.Posted) Invoke(job);
        }
    }
    private static void Enqueue(List<LinkedListNode<Job>> queue, Job job)
    {
        if (!pool.TryPop(out var node)) node = new(default(Job));
        node.Value = job;
        (job.Owner.Jobs ??= new()).AddLast(node);
        queue.Add(node);
    }
    private static void Recycle(LinkedListNode<Job> node)
    {
        node.List?.Remove(node);
        node.Value = default;
        pool.Push(node);
    }
    private static void Invoke(Job job)
    {
        var previous = running;
        running = job;
        try { job.Run!(); }
        catch (Exception e) { Host.Report(job.Owner.Handle, e); }
        finally { running = previous; }
    }
    private static int Compare(LinkedListNode<Job> left, LinkedListNode<Job> right)
    {
        ref readonly var a = ref left.ValueRef;
        ref readonly var b = ref right.ValueRef;
        int order = a.Owner.Order.CompareTo(b.Owner.Order);
        return order != 0 ? order : a.Sequence.CompareTo(b.Sequence);
    }
    internal static void Pump(Wait.Phase phase)
    {
        if (phase == Wait.Phase.Update)
            while (errors.TryDequeue(out string? message)) Log.Error(message);
        var pending = queues[(int)phase];
        if (pending.Count == 0 && !(phase == Wait.Phase.Update && hasPosts)) return;
        var clock = Time.Read();
        if (phase == Wait.Phase.Update)
        {
            if (pumpedFrame == clock.Frame) return;
            pumpedFrame = clock.Frame;
            if (hasPosts)
                lock (posts)
                {
                    foreach (var batch in posts.Values)
                        foreach (var post in batch) Enqueue(pending, post);
                    posts.Clear();
                    hasPosts = false;
                }
        }
        // No user code runs during compaction. Only copy entries after the first gap.
        var span = CollectionsMarshal.AsSpan(pending);
        int keep = 0;
        for (int n = 0; n < pending.Count; ++n)
        {
            var node = span[n];
            ref readonly var job = ref node.ValueRef;
            if (job.Run == null || job.Timer?.Cancelled == true) { Recycle(node); continue; }
            var w = job.Waiter;
            bool elapsed = !w.Delay.HasValue || ((w.Real || clock.Delta > 0 || w.Delay <= 0) &&
                Now(clock, w.Real) >= job.Due);
            if (((phase == Wait.Phase.Fixed ? FixedStep : clock.Frame) >= job.Frame && elapsed) || w.Token.IsCancellationRequested)
                ready.Add(node);
            else
            {
                if (keep != n) span[keep] = node;
                ++keep;
            }
        }
        pending.RemoveRange(keep, pending.Count - keep);
        phaseClock = clock;
        for (int n = 1; n < ready.Count; ++n)
            if (Compare(ready[n - 1], ready[n]) > 0)
            {
                ready.Sort(Compare);
                break;
            }
        for (int n = 0; n < ready.Count; ++n)
        {
            var job = ready[n].Value;
            Recycle(ready[n]);
            if (job.Run == null || job.Timer?.Cancelled == true) continue;
            if (Host.Ending(job.Owner.Handle)) job.Owner.Close();
            if (job.Owner.Closed && (job.Timer != null || job.Posted)) continue;
            using var scope = new UI.ScriptScope(job.Owner);
            var w = job.Waiter;
            if (!job.Owner.Closed && w.Test != null && !w.Token.IsCancellationRequested)
            {
                try
                {
                    if (w.Test() == w.Invert && !job.Owner.Closed)
                    {
                        Enqueue(pending, job);
                        continue;
                    }
                }
                catch (Exception e) { PredicateError = e; }
            }
            Invoke(job);
            PredicateError = null;
            if (job.Period > 0 && !job.Owner.Closed && !job.Timer!.Cancelled)
            {
                double elapsed = Now(clock, w.Real) - job.Due;
                job.Due += (1 + Math.Floor(elapsed / job.Period)) * job.Period;
                job.Frame = clock.Frame + 1;
                Enqueue(pending, job);
            }
        }
        ready.Clear();
    }
}
