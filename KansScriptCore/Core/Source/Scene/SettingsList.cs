using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;

namespace Kans;

/// <summary>Views follow slots. Reacquire them after inserting, moving or removing entries.</summary>
public readonly struct SettingsList<T> where T : struct
{
    private readonly Component owner;
    private readonly uint baseField;
    private readonly int prefix;
    private readonly int fixedCount;
    private readonly Func<Component, int, T> create;

    internal SettingsList(Component owner, uint baseField, Func<Component, int, T> create, int prefix = 0, int fixedCount = 0)
        => (this.owner, this.baseField, this.create, this.prefix, this.fixedCount) = (owner, baseField, create, prefix, fixedCount);
    internal Component Owner => owner;
    public int Count => fixedCount != 0 ? fixedCount : RenderAccess.Read<int>(owner, baseField, 0, prefix);

    // C# requires a variable for list[i].Property = value. Keep stable references
    // on the component so a second index on the right hand side cannot alias the first.
    public ref readonly T this[int index]
    {
        get
        {
            Check(index);
            return ref View(owner, prefix | index, create);
        }
    }

    internal static ref readonly T View(Component owner, int slot, Func<Component, int, T> create)
    {
        var tables = owner.Views ??= new();
        if (!tables.TryGetValue(typeof(T), out var table))
            tables[typeof(T)] = table = new Dictionary<int, T>();
        ref T entry = ref CollectionsMarshal.GetValueRefOrAddDefault((Dictionary<int, T>)table, slot, out bool found);
        if (!found) entry = create(owner, slot);
        return ref entry;
    }

    private void Check(int index)
    {
        if ((uint)index >= Count) throw new ArgumentOutOfRangeException(nameof(index));
    }

    public T Add()
    {
        if (baseField < 100) throw new NotSupportedException("This collection requires a name or is fixed.");
        int index = RenderAccess.Read<int>(owner, baseField + 1, 0, prefix);
        return create(owner, prefix | index);
    }

    public void RemoveAt(int index)
    {
        Check(index);
        if (fixedCount != 0 || baseField == 61) throw new NotSupportedException("This collection has a fixed size.");
        RenderAccess.Write(owner, owner is ShapeKeys ? 85u : baseField == 80 ? 83u : baseField + 2, 0, prefix | index);
    }

    public void Move(int index, int destination)
    {
        Check(index);
        Check(destination);
        if (baseField < 100) throw new NotSupportedException("This collection has no editable order.");
        RenderAccess.Write(owner, baseField + 3, destination, prefix | index);
    }

    public Enumerator GetEnumerator() => new(this);
    public struct Enumerator
    {
        private readonly SettingsList<T> list;
        private readonly int count;
        private int index;
        internal Enumerator(SettingsList<T> list) => (this.list, count, index) = (list, list.Count, -1);
        public bool MoveNext() => ++index < count;
        public readonly T Current => list.create(list.owner, list.prefix | index);
    }
}

public interface INamedSetting { string Name { get; } }

/// <summary>Names are unique keys. Entries follow native key order.</summary>
public interface IKeyedSetting : INamedSetting { }

public static class SettingsLists
{
    /// <summary>Inserts a new key with a zero value or an unbound entity.</summary>
    public static T Add<T>(this SettingsList<T> list, string name) where T : struct, IKeyedSetting
    {
        ArgumentException.ThrowIfNullOrEmpty(name);
        SettingText.Send(list.Owner, 80, name);
        return list.Find(name);
    }

    public static ref readonly T Find<T>(this SettingsList<T> list, string name) where T : struct, INamedSetting
    {
        int index = 0;
        foreach (var entry in list)
        {
            if (entry.Name == name) return ref list[index];
            ++index;
        }
        throw new KeyNotFoundException($"No entry named '{name}'. Check the key or add the entry before looking it up.");
    }

    /// <summary>Captures the current offset if MaintainOffset is enabled.</summary>
    public static MultiParentConstraintSourceView Add(this SettingsList<MultiParentConstraintSourceView> list, Entity parent)
    {
        RenderAccess.Write(list.Owner, 62, parent.ID);
        return list[list.Count - 1];
    }

    public static IKConstraintView Add(this SettingsList<IKConstraintView> list, IKKind kind)
    {
        if ((uint)kind > (uint)IKKind.TwistDistribution) throw new ArgumentOutOfRangeException(nameof(kind));
        var entry = list.Add();
        entry.Kind = kind;
        return entry;
    }
}

public readonly struct IKConstraintView : INamedSetting
{
    private readonly Component owner;
    private readonly int slot;
    internal IKConstraintView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }

    private ref readonly T Require<T>(IKKind expected, Func<Component, int, T> create) where T : struct
    {
        var actual = Kind;
        if (actual != expected) throw new InvalidOperationException($"Expected {expected} constraint, found {actual}.");
        return ref SettingsList<T>.View(owner, slot, create);
    }

    public ref readonly IKTwoBoneView TwoBone => ref Require<IKTwoBoneView>(IKKind.TwoBone, static (o, i) => new(o, i));
    public ref readonly IKLookAtView LookAt => ref Require<IKLookAtView>(IKKind.LookAt, static (o, i) => new(o, i));
    public ref readonly IKCopyTransformView CopyTransform => ref Require<IKCopyTransformView>(IKKind.CopyTransform, static (o, i) => new(o, i));
    public ref readonly IKFootPlacementView FootPlacement => ref Require<IKFootPlacementView>(IKKind.FootPlacement, static (o, i) => new(o, i));
    public ref readonly IKFullBodyView FullBody => ref Require<IKFullBodyView>(IKKind.FullBody, static (o, i) => new(o, i));
    public ref readonly IKTwistDistributionView TwistDistribution => ref Require<IKTwistDistributionView>(IKKind.TwistDistribution, static (o, i) => new(o, i));
    /// <summary>Changing kind replaces solver settings with the defaults for the new kind.</summary>
    public IKKind Kind { get => RenderAccess.Read<IKKind>(owner, 118, default, slot); set => RenderAccess.Write(owner, 118, value, slot); }
    public string Name { get => SettingText.Read(owner, 104, slot); set => SettingText.Send(owner, 104, value, slot); }
    public bool Enabled { get => RenderAccess.Read<bool>(owner, 105, default, slot); set => RenderAccess.Write(owner, 105, value, slot); }
    public float Weight { get => RenderAccess.Read<float>(owner, 106, default, slot); set => RenderAccess.Write(owner, 106, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot); }
}

public readonly struct IKJointLimitView
{
    private readonly Component owner;
    private readonly int slot;
    internal IKJointLimitView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }

    public Vector3? TwistAxis
    {
        get => RenderAccess.Read<bool>(owner, 53, false, RenderAccess.Slot(slot))
            ? RenderAccess.Read<Vector3>(owner, 54, default, RenderAccess.Slot(slot)) : null;
        set
        {
            if (value.HasValue) RenderAccess.Write(owner, 54, value.Value, RenderAccess.Slot(slot));
            else RenderAccess.Write(owner, 53, false, RenderAccess.Slot(slot));
        }
    }
    public SettingsList<IKAxisView> Axes => new(owner, 0, static (o, i) => new(o, i), RenderAccess.Slot(slot), 3);
    public string Joint { get => SettingText.Read(owner, 204, slot); set => SettingText.Send(owner, 204, value, slot); }
    public bool Enabled { get => RenderAccess.Read<bool>(owner, 205, default, slot); set => RenderAccess.Write(owner, 205, value, slot); }
    public Quaternion ReferenceRotation { get => RenderAccess.Read<Quaternion>(owner, 206, default, slot); set => RenderAccess.Write(owner, 206, value, slot); }
    public IKLimitMode Mode { get => RenderAccess.Read<IKLimitMode>(owner, 207, default, slot); set => RenderAccess.Write(owner, 207, value, slot); }
    /// <summary>Radians.</summary>
    public Vector2 Swing { get => RenderAccess.Read<Vector2>(owner, 208, default, slot); set => RenderAccess.Write(owner, 208, value, slot); }
    /// <summary>Radians.</summary>
    public float TwistMinimum { get => RenderAccess.Read<float>(owner, 209, default, slot); set => RenderAccess.Write(owner, 209, value, slot); }
    /// <summary>Radians.</summary>
    public float TwistMaximum { get => RenderAccess.Read<float>(owner, 210, default, slot); set => RenderAccess.Write(owner, 210, value, slot); }
}

public readonly struct IKLookAtView
{
    private readonly Component owner;
    private readonly int slot;
    internal IKLookAtView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
        target = new(owner, slot);
    }
    public SettingsList<IKLookAtBoneView> Bones => new(owner, 300, static (o, i) => new(o, i), RenderAccess.Slot(slot));
    private readonly IKLookAtTargetView target;
    [System.Diagnostics.CodeAnalysis.UnscopedRef]
    public ref readonly IKLookAtTargetView Target => ref target;
    public Vector3 WorldUp { get => RenderAccess.Read<Vector3>(owner, 120, default, slot); set => RenderAccess.Write(owner, 120, value, slot); }
    public float Weight { get => RenderAccess.Read<float>(owner, 121, default, slot); set => RenderAccess.Write(owner, 121, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot); }
    /// <summary>Radians.</summary>
    public float AngleLimit { get => RenderAccess.Read<float>(owner, 122, default, slot); set => RenderAccess.Write(owner, 122, System.Math.Clamp(RenderAccess.Finite(value), 0f, System.MathF.PI), slot); }
}

public readonly struct IKLookAtBoneView
{
    private readonly Component owner;
    private readonly int slot;
    internal IKLookAtBoneView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }

    public string Joint { get => SettingText.Read(owner, 304, slot); set => SettingText.Send(owner, 304, value, slot); }
    public float Weight { get => RenderAccess.Read<float>(owner, 305, default, slot); set => RenderAccess.Write(owner, 305, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot); }
    public Vector3 Forward { get => RenderAccess.Read<Vector3>(owner, 306, default, slot); set => RenderAccess.Write(owner, 306, value, slot); }
    public Vector3 Up { get => RenderAccess.Read<Vector3>(owner, 307, default, slot); set => RenderAccess.Write(owner, 307, value, slot); }
    public string AimChild { get => SettingText.Read(owner, 308, slot); set => SettingText.Send(owner, 308, value, slot); }
}

public readonly struct IKFullBodyView
{
    private readonly Component owner;
    private readonly int slot;
    internal IKFullBodyView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public SettingsList<IKEffectorView> Effectors => new(owner, 400, static (o, i) => new(o, i), RenderAccess.Slot(slot));
    public SettingsList<IKStiffnessView> JointStiffness => new(owner, 500, static (o, i) => new(o, i), RenderAccess.Slot(slot));
    public SettingsList<IKBendHintView> BendHints => new(owner, 600, static (o, i) => new(o, i), RenderAccess.Slot(slot));
    public string Root { get => SettingText.Read(owner, 151, slot); set => SettingText.Send(owner, 151, value, slot); }
    public int Iterations { get => RenderAccess.Read<int>(owner, 152, default, slot); set => RenderAccess.Write(owner, 152, value, slot); }
    public float Tolerance { get => RenderAccess.Read<float>(owner, 153, default, slot); set => RenderAccess.Write(owner, 153, value, slot); }
    public IKRootMode RootMode { get => RenderAccess.Read<IKRootMode>(owner, 154, default, slot); set => RenderAccess.Write(owner, 154, value, slot); }
    public float RootStiffness { get => RenderAccess.Read<float>(owner, 155, default, slot); set => RenderAccess.Write(owner, 155, value, slot); }
}

public readonly struct IKEffectorView
{
    private readonly Component owner;
    private readonly int slot;
    internal IKEffectorView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
        target = new(owner, slot);
    }

    private readonly IKEffectorTargetView target;
    [System.Diagnostics.CodeAnalysis.UnscopedRef]
    public ref readonly IKEffectorTargetView Target => ref target;
    public string Joint { get => SettingText.Read(owner, 404, slot); set => SettingText.Send(owner, 404, value, slot); }
    public float PositionWeight { get => RenderAccess.Read<float>(owner, 405, default, slot); set => RenderAccess.Write(owner, 405, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot); }
    public float RotationWeight { get => RenderAccess.Read<float>(owner, 406, default, slot); set => RenderAccess.Write(owner, 406, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot); }
    public int Priority { get => RenderAccess.Read<int>(owner, 407, default, slot); set => RenderAccess.Write(owner, 407, value, slot); }
    public float PullChain { get => RenderAccess.Read<float>(owner, 408, default, slot); set => RenderAccess.Write(owner, 408, value, slot); }
}

public readonly struct IKStiffnessView
{
    private readonly Component owner;
    private readonly int slot;
    internal IKStiffnessView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }

    public string Joint { get => SettingText.Read(owner, 504, slot); set => SettingText.Send(owner, 504, value, slot); }
    public float Rotation { get => RenderAccess.Read<float>(owner, 505, default, slot); set => RenderAccess.Write(owner, 505, value, slot); }
}

public readonly struct IKBendHintView
{
    private readonly Component owner;
    private readonly int slot;
    internal IKBendHintView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }

    public string Joint { get => SettingText.Read(owner, 604, slot); set => SettingText.Send(owner, 604, value, slot); }
    public Vector3 Axis { get => RenderAccess.Read<Vector3>(owner, 605, default, slot); set => RenderAccess.Write(owner, 605, value, slot); }
    public float Angle { get => RenderAccess.Read<float>(owner, 606, default, slot); set => RenderAccess.Write(owner, 606, value, slot); }
}

public readonly struct IKFootPlacementView
{
    private readonly Component owner;
    private readonly int slot;
    internal IKFootPlacementView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public SettingsList<IKLegView> Legs => new(owner, 700, static (o, i) => new(o, i), RenderAccess.Slot(slot));
    public string Pelvis { get => SettingText.Read(owner, 133, slot); set => SettingText.Send(owner, 133, value, slot); }
    public uint GroundLayerMask { get => RenderAccess.Read<uint>(owner, 134, default, slot); set => RenderAccess.Write(owner, 134, value, slot); }
    /// <summary>Metres.</summary>
    public float RayStartHeight { get => RenderAccess.Read<float>(owner, 135, default, slot); set => RenderAccess.Write(owner, 135, value, slot); }
    /// <summary>Metres.</summary>
    public float MaxStepDown { get => RenderAccess.Read<float>(owner, 136, default, slot); set => RenderAccess.Write(owner, 136, value, slot); }
    public float ContactBand { get => RenderAccess.Read<float>(owner, 137, default, slot); set => RenderAccess.Write(owner, 137, value, slot); }
    public float PelvisAdjustSpeed { get => RenderAccess.Read<float>(owner, 138, default, slot); set => RenderAccess.Write(owner, 138, value, slot); }
    public float PelvisMaxLower { get => RenderAccess.Read<float>(owner, 139, default, slot); set => RenderAccess.Write(owner, 139, value, slot); }
    public float PelvisMaxRaise { get => RenderAccess.Read<float>(owner, 140, default, slot); set => RenderAccess.Write(owner, 140, value, slot); }
    public float RotationWeight { get => RenderAccess.Read<float>(owner, 141, default, slot); set => RenderAccess.Write(owner, 141, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot); }
    /// <summary>Radians.</summary>
    public float RotationLimit { get => RenderAccess.Read<float>(owner, 142, default, slot); set => RenderAccess.Write(owner, 142, value, slot); }
    public FootContactSource ContactSource { get => RenderAccess.Read<FootContactSource>(owner, 143, default, slot); set => RenderAccess.Write(owner, 143, value, slot); }
    public float TrackMaxReach { get => RenderAccess.Read<float>(owner, 144, default, slot); set => RenderAccess.Write(owner, 144, value, slot); }
    public bool Locking { get => RenderAccess.Read<bool>(owner, 145, default, slot); set => RenderAccess.Write(owner, 145, value, slot); }
    public bool LockYaw { get => RenderAccess.Read<bool>(owner, 146, default, slot); set => RenderAccess.Write(owner, 146, value, slot); }
    public float LockSpeed { get => RenderAccess.Read<float>(owner, 147, default, slot); set => RenderAccess.Write(owner, 147, value, slot); }
    /// <summary>Metres.</summary>
    public float LockMaxDistance { get => RenderAccess.Read<float>(owner, 148, default, slot); set => RenderAccess.Write(owner, 148, value, slot); }
    /// <summary>Seconds.</summary>
    public float ReleaseTime { get => RenderAccess.Read<float>(owner, 149, default, slot); set => RenderAccess.Write(owner, 149, value, slot); }
    public float Weight { get => RenderAccess.Read<float>(owner, 150, default, slot); set => RenderAccess.Write(owner, 150, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot); }
}

public readonly struct IKLegView
{
    private readonly Component owner;
    private readonly int slot;
    internal IKLegView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }

    public string Hip { get => SettingText.Read(owner, 704, slot); set => SettingText.Send(owner, 704, value, slot); }
    public string Knee { get => SettingText.Read(owner, 705, slot); set => SettingText.Send(owner, 705, value, slot); }
    public string Ankle { get => SettingText.Read(owner, 706, slot); set => SettingText.Send(owner, 706, value, slot); }
    public string Toe { get => SettingText.Read(owner, 707, slot); set => SettingText.Send(owner, 707, value, slot); }
    public string DrivenConstraint { get => SettingText.Read(owner, 708, slot); set => SettingText.Send(owner, 708, value, slot); }
    /// <summary>Metres.</summary>
    public float FootHeight { get => RenderAccess.Read<float>(owner, 709, default, slot); set => RenderAccess.Write(owner, 709, value, slot); }
    /// <summary>Metres.</summary>
    public float FootLength { get => RenderAccess.Read<float>(owner, 710, default, slot); set => RenderAccess.Write(owner, 710, value, slot); }
    public Entity? PoleEntity { get => Scene.Resolve(RenderAccess.Read<ulong>(owner, 711, default, slot)); set => RenderAccess.Write(owner, 711, value?.ID ?? 0, slot); }
    public Vector3 PoleDirection { get => RenderAccess.Read<Vector3>(owner, 712, default, slot); set => RenderAccess.Write(owner, 712, value, slot); }
    public float LockWeight { get => RenderAccess.Read<float>(owner, 713, default, slot); set => RenderAccess.Write(owner, 713, value, slot); }
}

public readonly struct IKTwistDistributionView
{
    private readonly Component owner;
    private readonly int slot;
    internal IKTwistDistributionView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public SettingsList<IKTwistTargetView> Targets => new(owner, 800, static (o, i) => new(o, i), RenderAccess.Slot(slot));
    public string Source { get => SettingText.Read(owner, 156, slot); set => SettingText.Send(owner, 156, value, slot); }
    public string Driver { get => SettingText.Read(owner, 157, slot); set => SettingText.Send(owner, 157, value, slot); }
    public Vector3 Axis { get => RenderAccess.Read<Vector3>(owner, 158, default, slot); set => RenderAccess.Write(owner, 158, value, slot); }
    public bool Remove { get => RenderAccess.Read<bool>(owner, 159, default, slot); set => RenderAccess.Write(owner, 159, value, slot); }
}

public readonly struct IKTwistTargetView
{
    private readonly Component owner;
    private readonly int slot;
    internal IKTwistTargetView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }

    public string Joint { get => SettingText.Read(owner, 804, slot); set => SettingText.Send(owner, 804, value, slot); }
    public float Weight { get => RenderAccess.Read<float>(owner, 805, default, slot); set => RenderAccess.Write(owner, 805, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot); }
}

public readonly struct IKTwoBoneView
{
    private readonly Component owner;
    private readonly int slot;
    internal IKTwoBoneView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
        target = new(owner, slot);
    }

    private readonly IKTwoBoneTargetView target;
    [System.Diagnostics.CodeAnalysis.UnscopedRef]
    public ref readonly IKTwoBoneTargetView Target => ref target;
    public float Weight { get => RenderAccess.Read<float>(owner, 119, default, slot); set => RenderAccess.Write(owner, 119, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot); }
    public string Root { get => SettingText.Read(owner, 111, slot); set => SettingText.Send(owner, 111, value, slot); }
    public string Middle { get => SettingText.Read(owner, 112, slot); set => SettingText.Send(owner, 112, value, slot); }
    public string End { get => SettingText.Read(owner, 113, slot); set => SettingText.Send(owner, 113, value, slot); }
    public Entity? PoleEntity { get => Scene.Resolve(RenderAccess.Read<ulong>(owner, 114, default, slot)); set => RenderAccess.Write(owner, 114, value?.ID ?? 0, slot); }
    public Vector3 PoleDirection { get => RenderAccess.Read<Vector3>(owner, 115, default, slot); set => RenderAccess.Write(owner, 115, value, slot); }
    public float RotationWeight { get => RenderAccess.Read<float>(owner, 116, default, slot); set => RenderAccess.Write(owner, 116, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot); }
    public bool Planar { get => RenderAccess.Read<bool>(owner, 160, default, slot); set => RenderAccess.Write(owner, 160, value, slot); }
    public bool FlipBend { get => RenderAccess.Read<bool>(owner, 161, default, slot); set => RenderAccess.Write(owner, 161, value, slot); }
    public bool Stretch { get => RenderAccess.Read<bool>(owner, 117, default, slot); set => RenderAccess.Write(owner, 117, value, slot); }
}

public readonly struct IKAxisView
{
    private readonly Component owner;
    private readonly int slot;
    internal IKAxisView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public IKAxisMode Mode { get => RenderAccess.Read<IKAxisMode>(owner, 50, default, slot); set => RenderAccess.Write(owner, 50, value, slot); }
    /// <summary>Radians.</summary>
    public float Minimum { get => RenderAccess.Read<float>(owner, 51, default, slot); set => RenderAccess.Write(owner, 51, value, slot); }
    /// <summary>Radians.</summary>
    public float Maximum { get => RenderAccess.Read<float>(owner, 52, default, slot); set => RenderAccess.Write(owner, 52, value, slot); }
}

public readonly struct IKEffectorTargetView
{
    private readonly Component owner;
    private readonly int slot;
    internal IKEffectorTargetView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public Entity? Entity { get => Scene.Resolve(RenderAccess.Read<ulong>(owner, 409, default, slot)); set => RenderAccess.Write(owner, 409, value?.ID ?? 0, slot); }
    public Vector3 Position { get => RenderAccess.Read<Vector3>(owner, 410, default, slot); set => RenderAccess.Write(owner, 410, value, slot); }
    public Quaternion Rotation { get => RenderAccess.Read<Quaternion>(owner, 411, default, slot); set => RenderAccess.Write(owner, 411, value, slot); }
    public string Joint { get => SettingText.Read(owner, 412, slot); set => SettingText.Send(owner, 412, value, slot); }
}

public readonly struct IKLookAtTargetView
{
    private readonly Component owner;
    private readonly int slot;
    internal IKLookAtTargetView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public Entity? Entity { get => Scene.Resolve(RenderAccess.Read<ulong>(owner, 123, default, slot)); set => RenderAccess.Write(owner, 123, value?.ID ?? 0, slot); }
    public Vector3 Position { get => RenderAccess.Read<Vector3>(owner, 124, default, slot); set => RenderAccess.Write(owner, 124, value, slot); }
    public Quaternion Rotation { get => RenderAccess.Read<Quaternion>(owner, 125, default, slot); set => RenderAccess.Write(owner, 125, value, slot); }
    public string Joint { get => SettingText.Read(owner, 126, slot); set => SettingText.Send(owner, 126, value, slot); }
}

public readonly struct IKCopyTransformView
{
    private readonly Component owner;
    private readonly int slot;
    internal IKCopyTransformView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }

    public string Source { get => SettingText.Read(owner, 127, slot); set => SettingText.Send(owner, 127, value, slot); }
    public string Joint { get => SettingText.Read(owner, 128, slot); set => SettingText.Send(owner, 128, value, slot); }
    public bool CopyRotation { get => RenderAccess.Read<bool>(owner, 129, default, slot); set => RenderAccess.Write(owner, 129, value, slot); }
    public bool CopyLocation { get => RenderAccess.Read<bool>(owner, 130, default, slot); set => RenderAccess.Write(owner, 130, value, slot); }
    public bool WorldSpace { get => RenderAccess.Read<bool>(owner, 131, default, slot); set => RenderAccess.Write(owner, 131, value, slot); }
    public float Weight { get => RenderAccess.Read<float>(owner, 132, default, slot); set => RenderAccess.Write(owner, 132, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot); }
}

public readonly struct IKTwoBoneTargetView
{
    private readonly Component owner;
    private readonly int slot;
    internal IKTwoBoneTargetView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public Entity? Entity { get => Scene.Resolve(RenderAccess.Read<ulong>(owner, 107, default, slot)); set => RenderAccess.Write(owner, 107, value?.ID ?? 0, slot); }
    public Vector3 Position { get => RenderAccess.Read<Vector3>(owner, 108, default, slot); set => RenderAccess.Write(owner, 108, value, slot); }
    public Quaternion Rotation { get => RenderAccess.Read<Quaternion>(owner, 109, default, slot); set => RenderAccess.Write(owner, 109, value, slot); }
    public string Joint { get => SettingText.Read(owner, 110, slot); set => SettingText.Send(owner, 110, value, slot); }
}

public readonly struct AimConstraintSourceView
{
    private readonly Component owner;
    private readonly int slot;
    internal AimConstraintSourceView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public Entity? Entity { get => Scene.Resolve(RenderAccess.Read<ulong>(owner, 104, default, slot)); set => RenderAccess.Write(owner, 104, value?.ID ?? 0, slot); }
    public float Weight { get => RenderAccess.Read<float>(owner, 105, default, slot); set => RenderAccess.Write(owner, 105, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot); }
    public string Joint { get => SettingText.Read(owner, 106, slot); set => SettingText.Send(owner, 106, value, slot); }
    public Vector3 Offset { get => RenderAccess.Read<Vector3>(owner, 107, default, slot); set => RenderAccess.Write(owner, 107, value, slot); }
}

public readonly struct MultiParentConstraintSourceView
{
    public void SetOffset() => RenderAccess.Write(owner, 60, 0, slot);
    public void SwitchSpace() => RenderAccess.Write(owner, 61, 0, slot);
    private readonly Component owner;
    private readonly int slot;
    internal MultiParentConstraintSourceView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public Entity? Entity { get => Scene.Resolve(RenderAccess.Read<ulong>(owner, 104, default, slot)); set => RenderAccess.Write(owner, 104, value?.ID ?? 0, slot); }
    public float Weight { get => RenderAccess.Read<float>(owner, 105, default, slot); set => RenderAccess.Write(owner, 105, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot); }
    public string Joint { get => SettingText.Read(owner, 106, slot); set => SettingText.Send(owner, 106, value, slot); }
    public Vector3 Offset { get => RenderAccess.Read<Vector3>(owner, 107, default, slot); set => RenderAccess.Write(owner, 107, value, slot); }
    public Quaternion Rotation { get => RenderAccess.Read<Quaternion>(owner, 108, default, slot); set => RenderAccess.Write(owner, 108, value, slot); }
}

public readonly struct PoseDriverView : INamedSetting
{
    private readonly Component owner;
    private readonly int slot;
    internal PoseDriverView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public SettingsList<PoseDriverInputView> Inputs => new(owner, 400, static (o, i) => new(o, i), RenderAccess.Slot(slot));
    public SettingsList<PoseDriverOutputView> Outputs => new(owner, 500, static (o, i) => new(o, i), RenderAccess.Slot(slot));
    public SettingsList<PoseDriverSampleView> Samples => new(owner, 600, static (o, i) => new(o, i), RenderAccess.Slot(slot));
    public string Name { get => SettingText.Read(owner, 104, slot); set => SettingText.Send(owner, 104, value, slot); }
    public PoseSolver Solver { get => RenderAccess.Read<PoseSolver>(owner, 105, default, slot); set => RenderAccess.Write(owner, 105, value, slot); }
    public float Radius { get => RenderAccess.Read<float>(owner, 106, default, slot); set => RenderAccess.Write(owner, 106, System.Math.Max(0, RenderAccess.Finite(value)), slot); }
}

public readonly struct PoseDriverInputView
{
    private readonly Component owner;
    private readonly int slot;
    internal PoseDriverInputView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public PoseSource Kind { get => RenderAccess.Read<PoseSource>(owner, 404, default, slot); set => RenderAccess.Write(owner, 404, value, slot); }
    public string Joint { get => SettingText.Read(owner, 405, slot); set => SettingText.Send(owner, 405, value, slot); }
    public string Other { get => SettingText.Read(owner, 406, slot); set => SettingText.Send(owner, 406, value, slot); }
    public string Driver { get => SettingText.Read(owner, 407, slot); set => SettingText.Send(owner, 407, value, slot); }
    public Entity? EntityA { get => Scene.Resolve(RenderAccess.Read<ulong>(owner, 408, default, slot)); set => RenderAccess.Write(owner, 408, value?.ID ?? 0, slot); }
    public Entity? EntityB { get => Scene.Resolve(RenderAccess.Read<ulong>(owner, 409, default, slot)); set => RenderAccess.Write(owner, 409, value?.ID ?? 0, slot); }
    public Vector3 Axis { get => RenderAccess.Read<Vector3>(owner, 410, default, slot); set => RenderAccess.Write(owner, 410, value, slot); }
    public Quaternion Reference { get => RenderAccess.Read<Quaternion>(owner, 411, default, slot); set => RenderAccess.Write(owner, 411, value, slot); }
    public float Scale { get => RenderAccess.Read<float>(owner, 412, default, slot); set => RenderAccess.Write(owner, 412, value, slot); }
    public float Weight { get => RenderAccess.Read<float>(owner, 413, default, slot); set => RenderAccess.Write(owner, 413, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot); }
}

public readonly struct PoseDriverOutputView : INamedSetting
{
    private readonly Component owner;
    private readonly int slot;
    internal PoseDriverOutputView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public SettingsList<PoseDriverOutputKeyView> Keys => new(owner, 900, static (o, i) => new(o, i), RenderAccess.PathIndex(slot >> 16, slot & 65535));
    public TrackInterpolation Interpolation { get => RenderAccess.Read<TrackInterpolation>(owner, 950, default, RenderAccess.PathIndex(slot >> 16, slot & 65535)); set => RenderAccess.Write(owner, 950, value, RenderAccess.PathIndex(slot >> 16, slot & 65535)); }
    public string Name { get => SettingText.Read(owner, 504, slot); set => SettingText.Send(owner, 504, value, slot); }
    public string Target { get => SettingText.Read(owner, 505, slot); set => SettingText.Send(owner, 505, value, slot); }
    public PoseTarget Kind { get => RenderAccess.Read<PoseTarget>(owner, 506, default, slot); set => RenderAccess.Write(owner, 506, value, slot); }
    public Vector3 Axis { get => RenderAccess.Read<Vector3>(owner, 507, default, slot); set => RenderAccess.Write(owner, 507, value, slot); }
    public bool Replace { get => RenderAccess.Read<bool>(owner, 508, default, slot); set => RenderAccess.Write(owner, 508, value, slot); }
    public bool Clamp { get => RenderAccess.Read<bool>(owner, 509, default, slot); set => RenderAccess.Write(owner, 509, value, slot); }
    public float Lower { get => RenderAccess.Read<float>(owner, 510, default, slot); set => RenderAccess.Write(owner, 510, value, slot); }
    public float Upper { get => RenderAccess.Read<float>(owner, 511, default, slot); set => RenderAccess.Write(owner, 511, value, slot); }
}

public readonly struct PoseDriverSampleView
{
    private readonly Component owner;
    private readonly int slot;
    internal PoseDriverSampleView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public SettingsList<PoseDriverSampleInputView> Inputs => new(owner, 700, static (o, i) => new(o, i), RenderAccess.PathIndex(slot >> 16, slot & 65535));
    public SettingsList<PoseDriverSampleOutputView> Outputs => new(owner, 800, static (o, i) => new(o, i), RenderAccess.PathIndex(slot >> 16, slot & 65535));
}

public readonly struct PoseDriverSampleInputView
{
    private readonly Component owner;
    private readonly int slot;
    internal PoseDriverSampleInputView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public Vector4 Value { get => RenderAccess.Read<Vector4>(owner, 704, default, slot); set => RenderAccess.Write(owner, 704, value, slot); }
}

public readonly struct PoseDriverSampleOutputView
{
    private readonly Component owner;
    private readonly int slot;
    internal PoseDriverSampleOutputView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public float Value { get => RenderAccess.Read<float>(owner, 804, default, slot); set => RenderAccess.Write(owner, 804, value, slot); }
}

public readonly struct PoseDriverOutputKeyView
{
    private readonly Component owner;
    private readonly int slot;
    internal PoseDriverOutputKeyView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    /// <summary>Input coordinate from the pose driver's first input.</summary>
    public double Time { get => RenderAccess.Read<double>(owner, 904, default, slot); set => RenderAccess.Write(owner, 904, value, slot); }
    public float Value { get => RenderAccess.Read<float>(owner, 905, default, slot); set => RenderAccess.Write(owner, 905, value, slot); }
}

public readonly struct MaterialBindingView
{
    private readonly Component owner;
    private readonly int slot;
    internal MaterialBindingView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }

    public string Parameter { get => SettingText.Read(owner, 104, slot); set => SettingText.Send(owner, 104, value, slot); }
    public Entity? SourceEntity { get => Scene.Resolve(RenderAccess.Read<ulong>(owner, 105, default, slot)); set => RenderAccess.Write(owner, 105, value?.ID ?? 0, slot); }
    public MaterialParameterQuantity Quantity { get => RenderAccess.Read<MaterialParameterQuantity>(owner, 106, default, slot); set => RenderAccess.Write(owner, 106, value, slot); }
}

public readonly struct AnimatorLayerView
{
    private readonly record struct StateRequest(double Time, double Fade, uint State);
    /// <summary>Starts the state at the specified time in seconds.</summary>
    public void Play(uint state, double time = 0) =>
        RenderAccess.Write(owner, 64, new StateRequest(RenderAccess.Finite(time), 0, state), slot);
    /// <summary>Fade duration and start time are in seconds.</summary>
    public void CrossFade(uint state, double seconds, double time = 0) =>
        RenderAccess.Write(owner, 65, new StateRequest(RenderAccess.Finite(time), RenderAccess.Finite(seconds), state), slot);
    private readonly Component owner;
    private readonly int slot;
    internal AnimatorLayerView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public uint State { get => RenderAccess.Read<uint>(owner, 62, default, slot); }
    /// <summary>Seconds.</summary>
    public double Time { get => RenderAccess.Read<double>(owner, 63, default, slot); }
    public float Weight { set => RenderAccess.Write(owner, 60, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot); }
}

public readonly struct AnimatorInitialParameterView : IKeyedSetting
{
    private readonly Component owner;
    private readonly int slot;
    internal AnimatorInitialParameterView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }

    public string Name { get => SettingText.Read(owner, 81, slot); }
    public double Value { get => RenderAccess.Read<double>(owner, 82, default, slot); set => RenderAccess.Write(owner, 82, value, slot); }
}

public readonly struct AnimatorRetargetView
{
    private readonly Component owner;
    private readonly int slot;
    internal AnimatorRetargetView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public SettingsList<AnimatorFootTrackView> FootTracks => new(owner, 700, static (o, i) => new(o, i), RenderAccess.PathIndex(slot, 0));
    /// <summary>Metres.</summary>
    public float HeightBand { get => RenderAccess.Read<float>(owner, 108, default, slot); set => RenderAccess.Write(owner, 108, value, slot); }
    public float VerticalSpeed { get => RenderAccess.Read<float>(owner, 109, default, slot); set => RenderAccess.Write(owner, 109, value, slot); }
    /// <summary>Seconds.</summary>
    public double MinimumDuration { get => RenderAccess.Read<double>(owner, 110, default, slot); set => RenderAccess.Write(owner, 110, value, slot); }
    /// <summary>Seconds.</summary>
    public double MergeGap { get => RenderAccess.Read<double>(owner, 111, default, slot); set => RenderAccess.Write(owner, 111, value, slot); }
    public double SampleRate { get => RenderAccess.Read<double>(owner, 112, default, slot); set => RenderAccess.Write(owner, 112, value, slot); }
    public string Clip { get => SettingText.Read(owner, 104, slot); set => SettingText.Send(owner, 104, value, slot); }
    public string RootJoint { get => SettingText.Read(owner, 105, slot); set => SettingText.Send(owner, 105, value, slot); }
    public Vector3 RootTranslationScale { get => RenderAccess.Read<Vector3>(owner, 106, default, slot); set => RenderAccess.Write(owner, 106, value, slot); }
    public bool Edited { get => RenderAccess.Read<bool>(owner, 107, default, slot); set => RenderAccess.Write(owner, 107, value, slot); }
}

public readonly struct AnimatorFootTrackView
{
    private readonly Component owner;
    private readonly int slot;
    internal AnimatorFootTrackView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public SettingsList<AnimatorContactWindowView> ContactWindows => new(owner, 800, static (o, i) => new(o, i), RenderAccess.PathIndex(slot >> 21, slot & 2047));
    public string Foot { get => SettingText.Read(owner, 704, slot); set => SettingText.Send(owner, 704, value, slot); }
    public string Heel { get => SettingText.Read(owner, 705, slot); set => SettingText.Send(owner, 705, value, slot); }
    public string Toe { get => SettingText.Read(owner, 706, slot); set => SettingText.Send(owner, 706, value, slot); }
}

public readonly struct AnimatorContactWindowView
{
    private readonly Component owner;
    private readonly int slot;
    internal AnimatorContactWindowView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    /// <summary>Seconds.</summary>
    public double Start { get => RenderAccess.Read<double>(owner, 804, default, slot); set => RenderAccess.Write(owner, 804, value, slot); }
    /// <summary>Seconds.</summary>
    public double End { get => RenderAccess.Read<double>(owner, 805, default, slot); set => RenderAccess.Write(owner, 805, value, slot); }
    public bool ToePivot { get => RenderAccess.Read<bool>(owner, 806, default, slot); set => RenderAccess.Write(owner, 806, value, slot); }
}

public readonly struct MusicSetPlayerInitialParameterView : IKeyedSetting
{
    private readonly Component owner;
    private readonly int slot;
    internal MusicSetPlayerInitialParameterView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }

    public string Name { get => SettingText.Read(owner, 81, slot); }
    public float Value { get => RenderAccess.Read<float>(owner, 82, default, slot); set => RenderAccess.Write(owner, 82, value, slot); }
}

public readonly struct TimelinePlayerBindingView : IKeyedSetting
{
    private readonly Component owner;
    private readonly int slot;
    internal TimelinePlayerBindingView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }

    public string Name { get => SettingText.Read(owner, 81, slot); }
    public Entity? Entity { get => Scene.Resolve(RenderAccess.Read<ulong>(owner, 82, default, slot)); set => RenderAccess.Write(owner, 82, value?.ID ?? 0, slot); }
}

public readonly struct MeshColliderPointView
{
    private readonly Component owner;
    private readonly int slot;
    internal MeshColliderPointView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public Vector3 Value { get => RenderAccess.Read<Vector3>(owner, 104, default, slot); set => RenderAccess.Write(owner, 104, value, slot); }
}

public readonly struct RagdollBodyView
{
    private readonly Component owner;
    private readonly int slot;
    internal RagdollBodyView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }

    public string Bone { get => SettingText.Read(owner, 104, slot); set => SettingText.Send(owner, 104, value, slot); }
    public float BlendWeight { get => RenderAccess.Read<float>(owner, 105, default, slot); set => RenderAccess.Write(owner, 105, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot); }
    public float DriveStrength { get => RenderAccess.Read<float>(owner, 107, default, slot); set => RenderAccess.Write(owner, 107, System.Math.Max(-1f, RenderAccess.Finite(value)), slot); }
    public float DriveDamping { get => RenderAccess.Read<float>(owner, 106, default, slot); set => RenderAccess.Write(owner, 106, Math.Max(-1f, RenderAccess.Finite(value)), slot); }
}

public readonly struct VehicleWheelView
{
    private readonly Component owner;
    private readonly int slot;
    internal VehicleWheelView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public SettingsList<VehicleWheelFrictionView> MaterialFriction => new(owner, 400, static (o, i) => new(o, i), RenderAccess.Slot(slot));
    /// <summary>Six alternating slip and friction values.</summary>
    public SettingsList<WheelFrictionSampleView> FrictionSamples => new(owner, 0, static (o, i) => new(o, i), RenderAccess.Slot(slot), 6);
    public Entity? Visual { get => Scene.Resolve(RenderAccess.Read<ulong>(owner, 104, default, slot)); set => RenderAccess.Write(owner, 104, value?.ID ?? 0, slot); }
    public uint Axle { get => RenderAccess.Read<uint>(owner, 105, default, slot); set => RenderAccess.Write(owner, 105, value, slot); }
    public Vector3 AttachPosition { get => RenderAccess.Read<Vector3>(owner, 106, default, slot); set => RenderAccess.Write(owner, 106, value, slot); }
    public Vector3 SuspensionDirection
    {
        get => RenderAccess.Read<Vector3>(owner, 107, default, slot);
        set
        {
            if (value.X * value.X + value.Y * value.Y + value.Z * value.Z <= 1e-12f)
                throw new ArgumentOutOfRangeException(nameof(SuspensionDirection));
            RenderAccess.Write(owner, 107, value, slot);
        }
    }
    public float Radius { get => RenderAccess.Read<float>(owner, 108, default, slot); set => RenderAccess.Write(owner, 108, System.Math.Max(.001f, RenderAccess.Finite(value)), slot); }
    /// <summary>Metres.</summary>
    public float Width { get => RenderAccess.Read<float>(owner, 109, default, slot); set => RenderAccess.Write(owner, 109, System.Math.Max(.001f, RenderAccess.Finite(value)), slot); }
    /// <summary>Kilograms.</summary>
    public float Mass { get => RenderAccess.Read<float>(owner, 110, default, slot); set => RenderAccess.Write(owner, 110, System.Math.Max(.001f, RenderAccess.Finite(value)), slot); }
    public float MomentOfInertia { get => RenderAccess.Read<float>(owner, 111, default, slot); set => RenderAccess.Write(owner, 111, System.Math.Max(.001f, RenderAccess.Finite(value)), slot); }
    /// <summary>Metres.</summary>
    public float SuspensionTravel { get => RenderAccess.Read<float>(owner, 112, default, slot); set => RenderAccess.Write(owner, 112, System.Math.Max(.001f, RenderAccess.Finite(value)), slot); }
    public float SpringStiffness { get => RenderAccess.Read<float>(owner, 113, default, slot); set => RenderAccess.Write(owner, 113, System.Math.Max(.001f, RenderAccess.Finite(value)), slot); }
    public float SpringDamping { get => RenderAccess.Read<float>(owner, 114, default, slot); set => RenderAccess.Write(owner, 114, System.Math.Max(0f, RenderAccess.Finite(value)), slot); }
    public float LongitudinalStiffness { get => RenderAccess.Read<float>(owner, 115, default, slot); set => RenderAccess.Write(owner, 115, System.Math.Max(.001f, RenderAccess.Finite(value)), slot); }
    public float LateralStiffness { get => RenderAccess.Read<float>(owner, 116, default, slot); set => RenderAccess.Write(owner, 116, System.Math.Max(.001f, RenderAccess.Finite(value)), slot); }
    /// <summary>Newton metres.</summary>
    public float BrakeTorque { get => RenderAccess.Read<float>(owner, 117, default, slot); set => RenderAccess.Write(owner, 117, System.Math.Max(0f, RenderAccess.Finite(value)), slot); }
    /// <summary>Newton metres.</summary>
    public float HandbrakeTorque { get => RenderAccess.Read<float>(owner, 118, default, slot); set => RenderAccess.Write(owner, 118, System.Math.Max(0f, RenderAccess.Finite(value)), slot); }
    /// <summary>Degrees.</summary>
    public float MaxSteerAngle { get => RenderAccess.Read<float>(owner, 119, default, slot); set => RenderAccess.Write(owner, 119, System.Math.Max(0f, RenderAccess.Finite(value)), slot); }
    public bool Driven { get => RenderAccess.Read<bool>(owner, 120, default, slot); set => RenderAccess.Write(owner, 120, value, slot); }
    public float TorqueSplit { get => RenderAccess.Read<float>(owner, 121, default, slot); set => RenderAccess.Write(owner, 121, System.Math.Max(0f, RenderAccess.Finite(value)), slot); }
}

public readonly struct VehicleAntiRollBarView
{
    private readonly Component owner;
    private readonly int slot;
    internal VehicleAntiRollBarView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public uint WheelA { get => RenderAccess.Read<uint>(owner, 204, default, slot); set => RenderAccess.Write(owner, 204, value, slot); }
    public uint WheelB { get => RenderAccess.Read<uint>(owner, 205, default, slot); set => RenderAccess.Write(owner, 205, value, slot); }
    public float Stiffness { get => RenderAccess.Read<float>(owner, 206, default, slot); set => RenderAccess.Write(owner, 206, System.Math.Max(0, RenderAccess.Finite(value)), slot); }
}

public readonly struct VehicleGearRatioView
{
    private readonly Component owner;
    private readonly int slot;
    internal VehicleGearRatioView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public float Value { get => RenderAccess.Read<float>(owner, 304, default, slot); set => RenderAccess.Write(owner, 304, System.Math.Max(.001f, RenderAccess.Finite(value)), slot); }
}

public readonly struct VehicleWheelFrictionView
{
    private readonly Component owner;
    private readonly int slot;
    internal VehicleWheelFrictionView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public PhysicsMaterialAsset Material { get => RenderAccess.Read<PhysicsMaterialAsset>(owner, 404, default, slot); set => RenderAccess.Write(owner, 404, value, slot); }
    public float Multiplier { get => RenderAccess.Read<float>(owner, 405, default, slot); set => RenderAccess.Write(owner, 405, value, slot); }
}

public readonly struct VehicleTorqueKeyView
{
    private readonly Component owner;
    private readonly int slot;
    internal VehicleTorqueKeyView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    /// <summary>Engine speed as a fraction of maximum RPM, from 0 to 1.</summary>
    public double Time { get => RenderAccess.Read<double>(owner, 904, default, slot); set => RenderAccess.Write(owner, 904, value, slot); }
    public Vector4 Value { get => RenderAccess.Read<Vector4>(owner, 905, default, slot); set => RenderAccess.Write(owner, 905, value, slot); }
    public Vector4 InTangent { get => RenderAccess.Read<Vector4>(owner, 906, default, slot); set => RenderAccess.Write(owner, 906, value, slot); }
    public Vector4 OutTangent { get => RenderAccess.Read<Vector4>(owner, 907, default, slot); set => RenderAccess.Write(owner, 907, value, slot); }
    public TimelineInterpolation Interpolation { get => RenderAccess.Read<TimelineInterpolation>(owner, 908, default, slot); set => RenderAccess.Write(owner, 908, value, slot); }
    public SpriteAsset Sprite { get => RenderAccess.Read<SpriteAsset>(owner, 909, default, slot); set => RenderAccess.Write(owner, 909, value, slot); }
}

public readonly struct SpringBoneChainView
{
    private readonly Component owner;
    private readonly int slot;
    internal SpringBoneChainView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    /// <summary>Editing exclusions resets simulated bone poses and velocities.</summary>
    public SettingsList<SpringBoneExcludedBoneView> ExcludedBones => new(owner, 400, static (o, i) => new(o, i), RenderAccess.Slot(slot));
    public SettingsList<SpringBoneCurveKeyView> Keys(ChainCurve curve) => new(owner, 700, static (o, i) => new(o, i), RenderAccess.PathIndex(slot, (int)curve));
    /// <summary>Changing the root resets simulated bone poses and velocities.</summary>
    public Entity? RootBone { get => Scene.Resolve(RenderAccess.Read<ulong>(owner, 104, default, slot)); set => RenderAccess.Write(owner, 104, value?.ID ?? 0, slot); }
    /// <summary>Changing the end resets simulated bone poses and velocities.</summary>
    public Entity? EndBone { get => Scene.Resolve(RenderAccess.Read<ulong>(owner, 105, default, slot)); set => RenderAccess.Write(owner, 105, value?.ID ?? 0, slot); }
    /// <summary>Extension in metres. Changing it resets simulated bone poses and velocities.</summary>
    public float EndExtension { get => RenderAccess.Read<float>(owner, 106, default, slot); set => RenderAccess.Write(owner, 106, value, slot); }
    public float Stiffness { get => RenderAccess.Read<float>(owner, 107, default, slot); set => RenderAccess.Write(owner, 107, System.Math.Max(0, RenderAccess.Finite(value)), slot); }
    public float Drag { get => RenderAccess.Read<float>(owner, 108, default, slot); set => RenderAccess.Write(owner, 108, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot); }
    public float GravityPower { get => RenderAccess.Read<float>(owner, 109, default, slot); set => RenderAccess.Write(owner, 109, value, slot); }
    public float HitRadius { get => RenderAccess.Read<float>(owner, 110, default, slot); set => RenderAccess.Write(owner, 110, System.Math.Max(0, RenderAccess.Finite(value)), slot); }
    public Vector3 GravityDirection { get => RenderAccess.Read<Vector3>(owner, 111, default, slot); set => RenderAccess.Write(owner, 111, value, slot); }
    public SpringRotationAxis RotationAxis { get => RenderAccess.Read<SpringRotationAxis>(owner, 112, default, slot); set => RenderAccess.Write(owner, 112, value, slot); }
    /// <summary>Maximum bend in degrees.</summary>
    public float AngleLimit { get => RenderAccess.Read<float>(owner, 113, default, slot); set => RenderAccess.Write(owner, 113, System.Math.Clamp(RenderAccess.Finite(value), 0f, 180f), slot); }
    public float StiffnessMultiplier { get => RenderAccess.Read<float>(owner, 114, default, slot); set => RenderAccess.Write(owner, 114, value, slot); }
    public float DragMultiplier { get => RenderAccess.Read<float>(owner, 115, default, slot); set => RenderAccess.Write(owner, 115, value, slot); }
    public float GravityMultiplier { get => RenderAccess.Read<float>(owner, 116, default, slot); set => RenderAccess.Write(owner, 116, value, slot); }
}

public readonly struct SpringBoneColliderGroupView
{
    private readonly Component owner;
    private readonly int slot;
    internal SpringBoneColliderGroupView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public Entity? Value { get => Scene.Resolve(RenderAccess.Read<ulong>(owner, 204, default, slot)); set => RenderAccess.Write(owner, 204, value?.ID ?? 0, slot); }
}

public readonly struct SpringBoneExcludedBoneView
{
    private readonly Component owner;
    private readonly int slot;
    internal SpringBoneExcludedBoneView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public Entity? Value { get => Scene.Resolve(RenderAccess.Read<ulong>(owner, 404, default, slot)); set => RenderAccess.Write(owner, 404, value?.ID ?? 0, slot); }
}

public readonly struct SpringBoneCurveKeyView
{
    private readonly Component owner;
    private readonly int slot;
    internal SpringBoneCurveKeyView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    /// <summary>Normalised joint position along the chain, from 0 at the root to 1 at the tip.</summary>
    public double Time { get => RenderAccess.Read<double>(owner, 704, default, slot); set => RenderAccess.Write(owner, 704, value, slot); }
    public Vector4 Value { get => RenderAccess.Read<Vector4>(owner, 705, default, slot); set => RenderAccess.Write(owner, 705, value, slot); }
    public Vector4 InTangent { get => RenderAccess.Read<Vector4>(owner, 706, default, slot); set => RenderAccess.Write(owner, 706, value, slot); }
    public Vector4 OutTangent { get => RenderAccess.Read<Vector4>(owner, 707, default, slot); set => RenderAccess.Write(owner, 707, value, slot); }
    public TimelineInterpolation Interpolation { get => RenderAccess.Read<TimelineInterpolation>(owner, 708, default, slot); set => RenderAccess.Write(owner, 708, value, slot); }
    public SpriteAsset Sprite { get => RenderAccess.Read<SpriteAsset>(owner, 709, default, slot); set => RenderAccess.Write(owner, 709, value, slot); }
}

public readonly struct ClothColliderGroupView
{
    private readonly Component owner;
    private readonly int slot;
    internal ClothColliderGroupView(Component owner, int slot)
    {
        this.owner = owner;
        this.slot = slot;
    }
    public Entity? Value { get => Scene.Resolve(RenderAccess.Read<ulong>(owner, 104, default, slot)); set => RenderAccess.Write(owner, 104, value?.ID ?? 0, slot); }
}

public readonly struct ShapeWeightView : IKeyedSetting
{
    private readonly Component owner;
    private readonly int slot;
    internal ShapeWeightView(Component owner, int slot) => (this.owner, this.slot) = (owner, slot);
    public string Name => SettingText.Read(owner, 84, slot);
    public float Weight { get => RenderAccess.Read<float>(owner, 83, default, slot); set => RenderAccess.Write(owner, 83, value, slot); }
}

public readonly struct WheelFrictionSampleView
{
    private readonly Component owner;
    private readonly int slot;
    internal WheelFrictionSampleView(Component owner, int slot) => (this.owner, this.slot) = (owner, slot);
    public float Value { get => RenderAccess.Read<float>(owner, 51, default, slot); set => RenderAccess.Write(owner, 51, value, slot); }
}

public readonly struct FalloffSampleView
{
    private readonly Component owner;
    private readonly int slot;
    internal FalloffSampleView(Component owner, int slot) => (this.owner, this.slot) = (owner, slot);
    public float Value { get => RenderAccess.Read<float>(owner, 1, default, slot); set => RenderAccess.Write(owner, 1, value, slot); }
}

public readonly struct AcousticBandView
{
    private readonly Component owner;
    private readonly int slot;
    internal AcousticBandView(Component owner, int slot) => (this.owner, this.slot) = (owner, slot);
    public float Absorption
    {
        get => RenderAccess.Read<float>(owner, 51, default, slot);
        set => RenderAccess.Write(owner, 51, Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot);
    }
    public float Transmission
    {
        get => RenderAccess.Read<float>(owner, 52, default, slot);
        set => RenderAccess.Write(owner, 52, Math.Clamp(RenderAccess.Finite(value), 0f, 1f), slot);
    }
}
