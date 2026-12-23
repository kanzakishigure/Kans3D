using System;
using System.Collections.Generic;
using System.Text;

namespace Kans;

internal enum SceneOp : uint
{
    Valid,
    Name,
    Rename,
    Active,
    Activate,
    Hierarchy,
    Parent,
    Reparent,
    Count,
    Child,
    Find,
    Path,
    FindChild,
    Create,
    Instantiate,
    World,
    Scale,
    SetScale,
    Clock,
    Speed,
    Draw,
    Pending,
    Orientation,
    Clone,
    BindScripts,
    Prefab,
    AppendScript,
    EnableScript,
    RemoveScript,
    RemoveNative,
    AnimatorEnabled,
    PhysicsMask,
    RecordRebuild,
    ScriptOrder, Render, MainCamera, LoadAsync, LoadControl, Persistent
}

public static unsafe partial class Scene
{
    private static readonly Dictionary<ulong, Entity> cache = new();
    internal static void Register(Entity entity) => cache[entity.ID] = entity;
    internal sealed class Identity(ulong id)
    {
        internal ulong Value = id;
        internal readonly int Hash = id.GetHashCode();
        internal bool Unloaded;
    }
    internal static bool Unloading, LostReferences;
    private static readonly Dictionary<ulong, Identity> identities = new();
    internal static Identity IdentityFor(ulong id)
    {
        if (!identities.TryGetValue(id, out var key)) identities[id] = key = new(id);
        return key;
    }
    internal static void Clear()
    {
        foreach (var key in identities.Values) key.Value = 0;
        identities.Clear();
        Unloading = LostReferences = false;
        cache.Clear();
        SettingText.Clear();
        InputAction.ResetState();
    }
    internal static void Forget(ulong id)
    {
        cache.Remove(id);
        SettingText.Forget(id);
        if (identities.Remove(id, out var key))
        {
            key.Value = 0;
            key.Unloaded = Unloading;
            LostReferences = true;
        }
    }
    internal static Entity? Resolve(ulong id)
    {
        if (id == 0)
            return null;
        if (!cache.TryGetValue(id, out var entity))
            cache[id] = entity = new Entity(id);
        return entity;
    }

    internal static ulong Call(SceneOp op, ulong id = 0, ulong arg = 0, void* data = null,
                               int size = 0) => InternalCalls.Api.SceneCall((uint)op, id, arg, null, data, size);

    internal static ulong Text(SceneOp op, string text, ulong id = 0, ulong arg = 0, ulong* ids = null,
                               int capacity = 0)
    {
        ArgumentNullException.ThrowIfNull(text);
        int count = Encoding.UTF8.GetByteCount(text);
        if (count > 16383 || text.Contains('\0'))
            throw new ArgumentException(nameof(text));
        byte* bytes = stackalloc byte[count + 1];
        Encoding.UTF8.GetBytes(text, new Span<byte>(bytes, count));
        bytes[count] = 0;
        return InternalCalls.Api.SceneCall((uint)op, id, arg, bytes, ids, capacity);
    }

    public static Entity? Find(string name) => Resolve(Text(SceneOp.Find, name));
    public static Entity? FindByPath(string path) => Resolve(Text(SceneOp.Path, path));
    public static int FindAll(string name, List<Entity> results)
    {
        results.Clear();
        const int capacity = 128;
        ulong* ids = stackalloc ulong[capacity];
        int count;
        do
        {
            count = (int)Text(SceneOp.Find, name, 0, (ulong)results.Count, ids, capacity);
            for (int i = 0; i < count; i++)
                results.Add(Resolve(ids[i])!);
        } while (count == capacity);
        return results.Count;
    }
    public static Entity CreateEntity(string name, Entity? parent = null) =>
        Resolve(Text(SceneOp.Create, name, parent?.ID ?? 0)) ??
        throw new InvalidOperationException("Cannot create entity.");
    public static Entity? Instantiate(Entity source, Entity? parent = null, Vector3? position = null,
                                      Quaternion? rotation = null) =>
        Pose(Call(SceneOp.Clone, source.ID, parent?.ID ?? 0), position, rotation);
    public static Entity? Instantiate(AssetHandle prefabAsset, Entity? parent = null, Vector3? position = null,
                                      Quaternion? rotation = null)
    {
        byte* id = stackalloc byte[34];
        if (!prefabAsset.IsValid)
            return null;
        prefabAsset.Source.TryFormat(new Span<byte>(id, 16), out _, "x16");
        id[16] = (byte)':';
        prefabAsset.Local.TryFormat(new Span<byte>(id + 17, 16), out _, "x16");
        id[33] = 0;
        return Pose(InternalCalls.Api.SceneCall((uint)SceneOp.Instantiate, parent?.ID ?? 0, 0, id, null, 0), position,
                    rotation);
    }
    public static Entity? Instantiate(string prefabAsset, Entity? parent = null, Vector3? position = null,
                                      Quaternion? rotation = null) => Pose(Text(SceneOp.Instantiate, prefabAsset,
                                                                                parent?.ID ?? 0),
                                                                           position, rotation);
    private static Entity? Pose(ulong id, Vector3? position, Quaternion? rotation)
    {
        var root = Resolve(id);
        if (root == null)
            return null;
        if (position.HasValue)
            root.Transform.WorldPosition = position.Value;
        if (rotation.HasValue)
            root.Transform.WorldRotation = rotation.Value;
        Call(SceneOp.BindScripts, id);
        Interop.Host.ActivateTree(id);
        return Resolve(id);
    }
}

public unsafe partial class Entity : IEquatable<Entity>
{
    /// <summary>Preserves this root and its descendants across loads. Setting this on a child applies to its root.</summary>
    public bool Persistent
    {
        get => Scene.Call(SceneOp.Persistent, ID) != 0;
        set => Scene.Call(SceneOp.Persistent, ID, value ? 1UL : 0, size: 1);
    }
    public Transform Transform => m_Transform;
    public bool IsPrefabInstance => SourcePrefab.IsValid;
    public AssetHandle SourcePrefab
    {
        get
        {
            ulong local = 0;
            ulong source = Scene.Call(SceneOp.Prefab, ID, data: &local);
            return new AssetHandle(source, local);
        }
    }
    public bool IsValid => ID != 0 && Scene.Call(SceneOp.Valid, ID) != 0;
    public bool Active
    {
        get => Scene.Call(SceneOp.Active, ID) != 0;
        set => Scene.Call(SceneOp.Activate, ID, value ? 1UL : 0);
    }
    public bool ActiveInHierarchy => Scene.Call(SceneOp.Hierarchy, ID) != 0;
    public string Name
    {
        get
        {
            byte* buffer = stackalloc byte[512];
            int count = checked((int)Scene.Call(SceneOp.Name, ID, data: buffer, size: 512));
            if (count <= 512)
                return Encoding.UTF8.GetString(buffer, count);
            var bytes = System.Buffers.ArrayPool<byte>.Shared.Rent(count);
            try
            {
                fixed(byte* ptr = bytes) Scene.Call(SceneOp.Name, ID, data: ptr, size: count);
                return Encoding.UTF8.GetString(bytes, 0, count);
            }
            finally
            {
                System.Buffers.ArrayPool<byte>.Shared.Return(bytes);
            }
        }
        set => Scene.Text(SceneOp.Rename, value, ID);
    }
    public Entity? FindChild(string name) => Scene.Resolve(Scene.Text(SceneOp.FindChild, name, ID));
    public bool Equals(Entity? other) => other is not null && ReferenceEquals(identity, other.identity);
    public override bool Equals(object? other) => other is Entity e && Equals(e);
    public override int GetHashCode() => identity?.Hash ?? 0;
    public static bool operator ==(Entity? a, Entity? b) =>
        a is null ? b is null || b.identity?.Unloaded == true :
        b is null ? a.identity?.Unloaded == true : a.Equals(b);
    public static bool operator !=(Entity? a, Entity? b) => !(a == b);
}

// C# forbids declaring a member with the enclosing type's name.
public abstract class GameClock
{
    private protected GameClock() {}
    public static double Time => Kans.Time.Read().Seconds;
}
public sealed unsafe class Time : GameClock
{
    private Time() {}
    internal struct Snapshot
    {
        public double Seconds, Unscaled;
        public ulong Frame;
        public float Delta, RealDelta, Fixed, Scale;
    }
    internal static Snapshot Read()
    {
        Snapshot snapshot = default;
        Scene.Call(SceneOp.Clock, data: &snapshot);
        return snapshot;
    }
    internal static float? Step;
    public static float DeltaTime => Step ?? Read().Delta;
    public static float UnscaledDeltaTime => Read().RealDelta;
    public static float FixedDeltaTime => Read().Fixed;
    public static float TimeScale
    {
        get => Read().Scale;
        set => Scene.Call(SceneOp.Speed, data: &value);
    }
    public static double UnscaledTime => Read().Unscaled;
    public static ulong FrameCount => Read().Frame;
}

public static unsafe class Debug
{
    private struct Line
    {
        public Vector3 Start, End;
        public Color Color;
        public float Duration;
    }
    public static void DrawLine(Vector3 start, Vector3 end, Color color, float duration = 0)
    {
        Line line = new() { Start = start, End = end, Color = color, Duration = duration };
        Scene.Call(SceneOp.Draw, data: &line);
    }
    public static void DrawRay(Vector3 origin, Vector3 direction, Color color,
                               float duration = 0) => DrawLine(origin, origin + direction, color, duration);
    public static void DrawWireSphere(Vector3 center, float radius, Color color, float duration = 0)
    {
        Circle(center, Vector3.UnitX * radius, Vector3.UnitY * radius, color, duration);
        Circle(center, Vector3.UnitY * radius, Vector3.UnitZ * radius, color, duration);
        Circle(center, Vector3.UnitZ * radius, Vector3.UnitX * radius, color, duration);
    }
    private static void Circle(Vector3 center, Vector3 x, Vector3 y, Color color, float duration)
    {
        var last = center + x;
        for (int i = 1; i <= 32; i++)
        {
            var (sin, cos) = MathF.SinCos(i * MathF.Tau / 32);
            var next = center + x * cos + y * sin;
            DrawLine(last, next, color, duration);
            last = next;
        }
    }
}
