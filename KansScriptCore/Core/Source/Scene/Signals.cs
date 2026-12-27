using System;
using System.Collections.Generic;
using System.Threading;
using System.Threading.Tasks;
using Kans.Interop;

namespace Kans;

internal static class NextEvent
{
    private static void Register<T>(Action<T> add, T receiver)
    {
        var owner = Scheduler.Current;
        bool previous = owner.RegisteringWait;
        owner.RegisteringWait = true;
        try { add(receiver); }
        finally { owner.RegisteringWait = previous; }
    }

    internal static async Task Listen(Action<Action> add, Action<Action> remove, CancellationToken token)
    {
        bool done = false;
        void Receive() => done = true;
        Register(add, Receive);
        try { await Wait.Until(() => done, token); }
        finally { remove(Receive); }
    }

    internal static async Task<T> Listen<T>(Action<Action<T>> add, Action<Action<T>> remove,
        CancellationToken token, Func<T, bool>? filter = null)
    {
        T result = default!;
        bool done = false;
        void Receive(T value)
        {
            if (done || filter?.Invoke(value) == false) return;
            result = value;
            done = true;
        }
        Register(add, Receive);
        try { await Wait.Until(() => done, token); return result; }
        finally { remove(Receive); }
    }

    internal static Task<(string, string)> Pair(Action<Action<string, string>> add,
        Action<Action<string, string>> remove, CancellationToken token) => Pair<string, string>(add, remove, token);

    internal static async Task<(T, U)> Pair<T, U>(Action<Action<T, U>> add,
        Action<Action<T, U>> remove, CancellationToken token)
    {
        (T, U)? result = null;
        void Receive(T a, U b) => result ??= (a, b);
        Register(add, Receive);
        try { await Wait.Until(() => result.HasValue, token); return result!.Value; }
        finally { remove(Receive); }
    }
}

// A registration has one position in delivery order and one removal action on its owner.
internal sealed class Subscriptions<T>
{
    private readonly LinkedList<T> items = new();
    private readonly Dictionary<LinkedListNode<T>, Action> removals = new();
    private LinkedListNode<T>[]? snapshot;
    internal int Count => items.Count;
    internal void Add(T value, Action? changed = null)
    {
        var owner = Scheduler.Current;
        if (owner.Closed) return;
        bool wait = owner.RegisteringWait;
        var node = items.AddLast(value);
        snapshot = null;
        void Remove()
        {
            if (node.List == null) return;
            items.Remove(node);
            snapshot = null;
            removals.Remove(node);
            (wait ? owner.WaitSubscriptions : owner.Subscriptions)?.Remove(Remove);
            changed?.Invoke();
        }
        removals.Add(node, Remove);
        if (wait) (owner.WaitSubscriptions ??= new()).Add(Remove);
        else (owner.Subscriptions ??= new()).Add(Remove);
    }
    internal void RemoveWhere(Predicate<T> matches)
    {
        foreach (var node in Snapshot())
            if (node.List != null && matches(node.Value)) removals[node]();
    }
    internal void Clear()
    {
        while (items.First is { } node) removals[node]();
    }
    internal LinkedListNode<T>[] Snapshot()
    {
        if (snapshot != null) return snapshot;
        var result = new LinkedListNode<T>[Count];
        int index = 0;
        for (var node = items.First; node != null; node = node.Next)
            result[index++] = node;
        return snapshot = result;
    }
    internal void Remove(Delegate handler, Predicate<T> matches, Func<T, Delegate> callback)
    {
        // Match the last contiguous set of callbacks on this event, ignoring other targets.
        var parts = handler.GetInvocationList();
        for (var end = items.Last; end != null; end = end.Previous)
        {
            var node = end;
            int i = parts.Length;
            while (node != null && i > 0)
            {
                if (matches(node.Value) && callback(node.Value) != parts[--i]) { i = -1; break; }
                node = node.Previous;
            }
            if (i != 0) continue;
            for (var current = end; current != node;)
            {
                var previous = current!.Previous;
                if (matches(current.Value)) removals[current]();
                current = previous;
            }
            return;
        }
    }
}

internal sealed class Signal<T>
{
    private sealed record Entry(PlayContext Owner, Action<T> Callback);
    private Subscriptions<Entry>? entries;
    internal bool Any => entries?.Count > 0;
    internal void Add(Action<T> action, Action? changed = null)
    {
        Scheduler.RequireMainThread();
        foreach (Action<T> part in action.GetInvocationList()) (entries ??= new()).Add(new(Scheduler.Current, part), changed);
    }
    internal void Remove(Action<T> action)
    {
        Scheduler.RequireMainThread();
        entries?.Remove(action, static _ => true, static e => e.Callback);
    }
    internal void Clear() => entries?.Clear();
    internal void Invoke(T value)
    {
        if (entries == null || entries.Count == 0) return;
        foreach (var node in entries.Snapshot())
        {
            var entry = node.Value;
            if (entry.Owner.Closed || node.List == null) continue;
            using var scope = new UI.ScriptScope(entry.Owner);
            try { entry.Callback(value); }
            catch (Exception ex) { Host.Report(entry.Owner.Handle, ex, disable: false); }
        }
    }
}

/// <summary>Owned copy of collision data that remains usable across an await.</summary>
public readonly record struct CollisionEvent(Entity OtherEntity, Entity Collider, Entity OtherCollider,
    ContactPoint[] Contacts, Vector3 Impulse, Vector3 RelativeVelocity, bool Removed);

internal sealed class EntitySignals(ulong id)
{
    internal static readonly Dictionary<ulong, EntitySignals> All = new();
    internal readonly Signal<CollisionEvent>[] Collision = [new(), new(), new()];
    internal readonly Signal<Entity>[] Trigger = [new(), new(), new()];
    internal readonly Signal<ControllerColliderHit> Hit = new();
    internal readonly Signal<Joint> Break = new();
    internal readonly Signal<Entity> Destroy = new();

    internal void Clear()
    {
        foreach (var signal in Collision) signal.Clear();
        foreach (var signal in Trigger) signal.Clear();
        Hit.Clear();
        Break.Clear();
        Destroy.Clear();
    }

    private uint published;
    internal unsafe void Publish()
    {
        uint mask = 0;
        for (int n = 0; n < 3; ++n)
        {
            if (Collision[n].Any) mask |= 2u << n;
            if (Trigger[n].Any) mask |= 16u << n;
        }
        if (Hit.Any) mask |= 128;
        if (Break.Any) mask |= 256;
        if (published == mask || !All.TryGetValue(id, out var active) || active != this) return;
        published = mask;
        Scene.Call(SceneOp.PhysicsMask, id, mask | 0x80000000u);
    }
}

public partial class Entity
{
    private EntitySignals Signals
    {
        get
        {
            Scheduler.RequireMainThread();
            if (!EntitySignals.All.TryGetValue(ID, out var result))
                EntitySignals.All.Add(ID, result = new(ID));
            return result;
        }
    }

    /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
    public System.Threading.Tasks.Task<CollisionEvent> CollisionEnterAsync(System.Threading.CancellationToken token = default)
        => NextEvent.Listen<CollisionEvent>(h => CollisionEnter += h, h => CollisionEnter -= h, token);
    public event Action<CollisionEvent> CollisionEnter
    {
        add { Signals.Collision[0].Add(value, Signals.Publish); Signals.Publish(); }
        remove
        {
            Scheduler.RequireMainThread();
            if (!EntitySignals.All.TryGetValue(ID, out var signals)) return;
            signals.Collision[0].Remove(value);
        }
    }

    /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
    public System.Threading.Tasks.Task<CollisionEvent> CollisionStayAsync(System.Threading.CancellationToken token = default)
        => NextEvent.Listen<CollisionEvent>(h => CollisionStay += h, h => CollisionStay -= h, token);
    public event Action<CollisionEvent> CollisionStay
    {
        add { Signals.Collision[1].Add(value, Signals.Publish); Signals.Publish(); }
        remove
        {
            Scheduler.RequireMainThread();
            if (!EntitySignals.All.TryGetValue(ID, out var signals)) return;
            signals.Collision[1].Remove(value);
        }
    }

    /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
    public System.Threading.Tasks.Task<CollisionEvent> CollisionExitAsync(System.Threading.CancellationToken token = default)
        => NextEvent.Listen<CollisionEvent>(h => CollisionExit += h, h => CollisionExit -= h, token);
    public event Action<CollisionEvent> CollisionExit
    {
        add { Signals.Collision[2].Add(value, Signals.Publish); Signals.Publish(); }
        remove
        {
            Scheduler.RequireMainThread();
            if (!EntitySignals.All.TryGetValue(ID, out var signals)) return;
            signals.Collision[2].Remove(value);
        }
    }

    /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
    public System.Threading.Tasks.Task<Entity> TriggerEnterAsync(System.Threading.CancellationToken token = default)
        => NextEvent.Listen<Entity>(h => TriggerEnter += h, h => TriggerEnter -= h, token);
    public event Action<Entity> TriggerEnter
    {
        add { Signals.Trigger[0].Add(value, Signals.Publish); Signals.Publish(); }
        remove
        {
            Scheduler.RequireMainThread();
            if (!EntitySignals.All.TryGetValue(ID, out var signals)) return;
            signals.Trigger[0].Remove(value);
        }
    }

    /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
    public System.Threading.Tasks.Task<Entity> TriggerStayAsync(System.Threading.CancellationToken token = default)
        => NextEvent.Listen<Entity>(h => TriggerStay += h, h => TriggerStay -= h, token);
    public event Action<Entity> TriggerStay
    {
        add { Signals.Trigger[1].Add(value, Signals.Publish); Signals.Publish(); }
        remove
        {
            Scheduler.RequireMainThread();
            if (!EntitySignals.All.TryGetValue(ID, out var signals)) return;
            signals.Trigger[1].Remove(value);
        }
    }

    /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
    public System.Threading.Tasks.Task<Entity> TriggerExitAsync(System.Threading.CancellationToken token = default)
        => NextEvent.Listen<Entity>(h => TriggerExit += h, h => TriggerExit -= h, token);
    public event Action<Entity> TriggerExit
    {
        add { Signals.Trigger[2].Add(value, Signals.Publish); Signals.Publish(); }
        remove
        {
            Scheduler.RequireMainThread();
            if (!EntitySignals.All.TryGetValue(ID, out var signals)) return;
            signals.Trigger[2].Remove(value);
        }
    }

    /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
    public System.Threading.Tasks.Task<ControllerColliderHit> ControllerColliderHitAsync(System.Threading.CancellationToken token = default)
        => NextEvent.Listen<ControllerColliderHit>(h => ControllerColliderHit += h, h => ControllerColliderHit -= h, token);
    public event Action<ControllerColliderHit> ControllerColliderHit
    {
        add { Signals.Hit.Add(value, Signals.Publish); Signals.Publish(); }
        remove
        {
            Scheduler.RequireMainThread();
            if (!EntitySignals.All.TryGetValue(ID, out var signals)) return;
            signals.Hit.Remove(value);
        }
    }

    /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
    public System.Threading.Tasks.Task<Joint> JointBreakAsync(System.Threading.CancellationToken token = default)
        => NextEvent.Listen<Joint>(h => JointBreak += h, h => JointBreak -= h, token);
    public event Action<Joint> JointBreak
    {
        add { Signals.Break.Add(value, Signals.Publish); Signals.Publish(); }
        remove
        {
            Scheduler.RequireMainThread();
            if (!EntitySignals.All.TryGetValue(ID, out var signals)) return;
            signals.Break.Remove(value);
        }
    }

    /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
    public System.Threading.Tasks.Task<Entity> DestroyedAsync(System.Threading.CancellationToken token = default)
        => NextEvent.Listen<Entity>(h => Destroyed += h, h => Destroyed -= h, token);
    public event Action<Entity> Destroyed
    {
        add { Signals.Destroy.Add(value, Signals.Publish); Signals.Publish(); }
        remove
        {
            Scheduler.RequireMainThread();
            if (!EntitySignals.All.TryGetValue(ID, out var signals)) return;
            signals.Destroy.Remove(value);
        }
    }
}
