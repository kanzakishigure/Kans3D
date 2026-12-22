using System;
using System.Text;

namespace Kans;

internal static unsafe class SettingText
{
    private struct Buffer
    {
        public byte* Bytes;
        public int Length;
        public float Weight;
        public double Number;
    }

    private static readonly System.Collections.Generic.Dictionary<ulong,
        System.Collections.Generic.Dictionary<(uint, uint, int), string>> entities = new();
    internal static void Forget(ulong id) => entities.Remove(id);
    internal static void Clear() => entities.Clear();

    internal static string Read(Component owner, uint field, int index = 0)
    {
        var text = RenderAccess.Read<Buffer>(owner, field, default, index);
        if (!entities.TryGetValue(owner.Entity.ID, out var cache))
            entities[owner.Entity.ID] = cache = new();
        var key = (owner.NativeID, field, index);
        if (cache.TryGetValue(key, out var previous))
        {
            int length = Encoding.UTF8.GetByteCount(previous);
            if (length == text.Length)
            {
                byte[]? rented = null;
                Span<byte> bytes = length <= 1024 ? stackalloc byte[length] : (rented = System.Buffers.ArrayPool<byte>.Shared.Rent(length));
                Encoding.UTF8.GetBytes(previous, bytes);
                bool same = bytes[..length].SequenceEqual(new ReadOnlySpan<byte>(text.Bytes, length));
                if (rented != null) System.Buffers.ArrayPool<byte>.Shared.Return(rented);
                if (same) return previous;
            }
        }
        return cache[key] = Encoding.UTF8.GetString(text.Bytes, text.Length);
    }

    internal static float Send(Component owner, uint field, string value, int index = 0, float weight = 0, bool write = true,
        [System.Runtime.CompilerServices.CallerMemberName] string property = "") =>
        Transfer(owner, field, value, index, RenderAccess.Finite(weight, property), write, 0).Weight;

    internal static double Number(Component owner, uint field, string name, int? value = null) =>
        Transfer(owner, field, name, 0, 0, value.HasValue, value ?? 0).Number;

    private static Buffer Transfer(Component owner, uint field, string value, int index, float weight, bool write, double number)
    {
        int length = Encoding.UTF8.GetByteCount(value);
        byte[]? rented = null;
        Span<byte> bytes = length < 1024 ? stackalloc byte[length + 1] : (rented = System.Buffers.ArrayPool<byte>.Shared.Rent(length + 1));
        Encoding.UTF8.GetBytes(value, bytes);
        fixed (byte* p = bytes)
        {
            var text = new Buffer { Bytes = p, Length = length, Weight = weight, Number = number };
            try
            {
                if (write) RenderAccess.Write(owner, field, text, index);
                else text = RenderAccess.Read(owner, field, text, index);
                return text;
            }
            finally
            {
                if (rented != null) System.Buffers.ArrayPool<byte>.Shared.Return(rented);
            }
        }
    }
}

public enum FogVolumeShape { Box, Sphere }
public enum ConstraintAxis : uint { PositiveX, PositiveY, PositiveZ, NegativeX, NegativeY, NegativeZ }
public enum AudioReverbZoneShape { Sphere, Box }
public enum AnimatorClockSource : byte { Game, Timeline, AudioSource }
public enum TimelineWrapMode : byte { Hold, Reset }
public enum TimelineClockSource : byte { Timeline, Audio, MusicSet }
public enum ContinuousDetectionMode : byte { Off, CCD, Speculative }
public enum PhysicsInterpolation : byte { None, Interpolate }
public enum PhysicsCombineMode : byte { Average, Minimum, Multiply, Maximum }
public enum VehicleDriveModel : uint { Direct, Engine }
public enum VehicleDifferential : uint { OpenFourWheel, OpenFront, OpenRear, LimitedSlip, MultiWheel }
public enum VehicleRoadQuery : uint { Raycast, SphereSweep }
public enum AudioSourceShape { Point, Sphere, Box, Line }
public enum AudioAttenuationModel { None, Inverse, Linear, Exponential }
public enum PoseSolver { Gaussian, Polyharmonic, Curve }
public enum MaterialParameterQuantity : uint { WorldPosition, WorldForward, WorldUp, WorldRight }
public enum SpringRotationAxis : byte { All, X, Y, Z }
public enum IKLimitMode { SwingTwist, PerAxis }
public enum AudioSourceKind { Clip, Event, Generator }
public enum PoseSource { Swing, Twist, Rotation, Distance, Translation, Parameter, Channel }
public enum PoseTarget { Shape, Material, Parameter, Rotation, Translation }

public sealed class FogVolume : Component
{
    public FogVolumeShape Shape { get => RenderAccess.Read<FogVolumeShape>(this, 1); set => RenderAccess.Write(this, 1, value); }
    /// <summary>Inverse metres.</summary>
    public float Density { get => RenderAccess.Read<float>(this, 2); set => RenderAccess.Write(this, 2, System.Math.Clamp(RenderAccess.Finite(value), 0f, 100f)); }
    public Vector3 Albedo { get => RenderAccess.Read<Vector3>(this, 3); set => RenderAccess.Write(this, 3, value); }
    public bool Noise { get => RenderAccess.Read<bool>(this, 4); set => RenderAccess.Write(this, 4, value); }
    public bool FollowWind { get => RenderAccess.Read<bool>(this, 5); set => RenderAccess.Write(this, 5, value); }
    public float NoiseScale { get => RenderAccess.Read<float>(this, 6); set => RenderAccess.Write(this, 6, System.Math.Clamp(RenderAccess.Finite(value), 0.0001f, 100f)); }
    public float NoiseAmount { get => RenderAccess.Read<float>(this, 7); set => RenderAccess.Write(this, 7, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f)); }
    public Vector3 NoiseScroll { get => RenderAccess.Read<Vector3>(this, 8); set => RenderAccess.Write(this, 8, value); }
    public float EdgeFalloff { get => RenderAccess.Read<float>(this, 9); set => RenderAccess.Write(this, 9, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f)); }
}

public enum IKAxisMode { Free, Limited, Locked }
public enum ChainCurve { Stiffness, Drag, GravityPower, GravityDirection, HitRadius, RotationAxis, AngleLimit }
public enum TrackInterpolation : byte { Step, Linear, Spherical }
public enum IKKind { TwoBone, LookAt, CopyTransform, FootPlacement, FullBody, TwistDistribution }
public enum IKRootMode { Pinned, Free }
public enum FootContactSource : byte { Velocity, Tracks }
public enum TimelineInterpolation : byte { Constant, Linear, Bezier }

public sealed class IK : Component
{
    public SettingsList<IKConstraintView> Constraints => new(this, 100, static (o, i) => new(o, i));
    public SettingsList<IKJointLimitView> JointLimits => new(this, 200, static (o, i) => new(o, i));

    /// <summary>Changing the skeleton discards solvers and foot locks.</summary>
    public SkeletonAsset Skeleton { get => RenderAccess.Read<SkeletonAsset>(this, 1); set => RenderAccess.Write(this, 1, value); }
}

public sealed class ShapeKeys : Component
{
    public SettingsList<ShapeWeightView> Weights => new(this, 80, static (o, i) => new(o, i));
    public float GetWeight(string name) => SettingText.Send(this, 81, name, write: false);
    public void SetWeight(string name, float weight) => SettingText.Send(this, 81, name, weight: weight);
    public void ApplyPreset(string name, float weight = 1) => SettingText.Send(this, 82, name, weight: weight);
    public ExpressionAsset Expression { get => RenderAccess.Read<ExpressionAsset>(this, 1); set => RenderAccess.Write(this, 1, value); }
    public SkeletonAsset Skeleton { get => RenderAccess.Read<SkeletonAsset>(this, 2); set => RenderAccess.Write(this, 2, value); }
}

public sealed class AimConstraint : Component
{
    public SettingsList<AimConstraintSourceView> Sources => new(this, 100, static (o, i) => new(o, i));
    /// <summary>Resolved target in world space.</summary>
    public Vector3 GetTarget() => RenderAccess.Read<Vector3>(this, 60);
    public bool Active { get => RenderAccess.Read<bool>(this, 1); set => RenderAccess.Write(this, 1, value); }
    public float Weight { get => RenderAccess.Read<float>(this, 2); set => RenderAccess.Write(this, 2, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f)); }
    public ConstraintAxis AimAxis { get => RenderAccess.Read<ConstraintAxis>(this, 3); set => RenderAccess.Write(this, 3, value); }
    public ConstraintAxis UpAxis { get => RenderAccess.Read<ConstraintAxis>(this, 4); set => RenderAccess.Write(this, 4, value); }
    public Vector3 WorldUp { get => RenderAccess.Read<Vector3>(this, 5); set => RenderAccess.Write(this, 5, value); }
    public Entity? UpObject { get => Scene.Resolve(RenderAccess.Read<ulong>(this, 6)); set => RenderAccess.Write(this, 6, value?.ID ?? 0); }
    public bool LimitsEnabled { get => RenderAccess.Read<bool>(this, 7); set => RenderAccess.Write(this, 7, value); }
    /// <summary>Degrees.</summary>
    public Vector3 MinRotation { get => RenderAccess.Read<Vector3>(this, 8); set => RenderAccess.Write(this, 8, value); }
    /// <summary>Degrees.</summary>
    public Vector3 MaxRotation { get => RenderAccess.Read<Vector3>(this, 9); set => RenderAccess.Write(this, 9, value); }
    /// <summary>Degrees per second.</summary>
    public float MaxAngularSpeed { get => RenderAccess.Read<float>(this, 10); set => RenderAccess.Write(this, 10, System.Math.Max(0, RenderAccess.Finite(value))); }
}

public sealed class MultiParentConstraint : Component
{
    public SettingsList<MultiParentConstraintSourceView> Sources => new(this, 100, static (o, i) => new(o, i));
    public bool Active { get => RenderAccess.Read<bool>(this, 1); set => RenderAccess.Write(this, 1, value); }
    public bool MaintainOffset { get => RenderAccess.Read<bool>(this, 2); set => RenderAccess.Write(this, 2, value); }
    public float Weight { get => RenderAccess.Read<float>(this, 3); set => RenderAccess.Write(this, 3, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f)); }
    public bool PositionAxesX { get => RenderAccess.Read<bool>(this, 4); set => RenderAccess.Write(this, 4, value); }
    public bool PositionAxesY { get => RenderAccess.Read<bool>(this, 5); set => RenderAccess.Write(this, 5, value); }
    public bool PositionAxesZ { get => RenderAccess.Read<bool>(this, 6); set => RenderAccess.Write(this, 6, value); }
    public bool RotationAxesX { get => RenderAccess.Read<bool>(this, 7); set => RenderAccess.Write(this, 7, value); }
    public bool RotationAxesY { get => RenderAccess.Read<bool>(this, 8); set => RenderAccess.Write(this, 8, value); }
    public bool RotationAxesZ { get => RenderAccess.Read<bool>(this, 9); set => RenderAccess.Write(this, 9, value); }
}

public sealed class PoseDriver : Component
{
    public SettingsList<PoseDriverView> Drivers => new(this, 100, static (o, i) => new(o, i));

}

public sealed class SurfaceAnchor : Component
{
    /// <summary>Finds the closest triangle to the saved rest position.</summary>
    public void Rebind() => RenderAccess.Write(this, 60, 0);
    /// <summary>Binds the anchor at a world-space point in metres.</summary>
    public void Bind(Vector3 point) => RenderAccess.Write(this, 61, point);
    public Entity? Mesh { get => Scene.Resolve(RenderAccess.Read<ulong>(this, 1)); set => RenderAccess.Write(this, 1, value?.ID ?? 0); }
    public uint Section { get => RenderAccess.Read<uint>(this, 2); set => RenderAccess.Write(this, 2, value); }
    public uint Triangle { get => RenderAccess.Read<uint>(this, 3); set => RenderAccess.Write(this, 3, value); }
    public ulong Topology { get => RenderAccess.Read<ulong>(this, 4); set => RenderAccess.Write(this, 4, value); }
    public Vector3 Barycentric { get => RenderAccess.Read<Vector3>(this, 5); set => RenderAccess.Write(this, 5, value); }
    public Vector3 Rest { get => RenderAccess.Read<Vector3>(this, 6); set => RenderAccess.Write(this, 6, value); }
    public Vector3 Offset { get => RenderAccess.Read<Vector3>(this, 7); set => RenderAccess.Write(this, 7, value); }
    public float PositionWeight { get => RenderAccess.Read<float>(this, 8); set => RenderAccess.Write(this, 8, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f)); }
    public float RotationWeight { get => RenderAccess.Read<float>(this, 9); set => RenderAccess.Write(this, 9, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f)); }
    public float OffsetWeight { get => RenderAccess.Read<float>(this, 10); set => RenderAccess.Write(this, 10, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f)); }
    public bool Smooth { get => RenderAccess.Read<bool>(this, 11); set => RenderAccess.Write(this, 11, value); }
}

public sealed class AudioListener : Component
{
    public bool Active { get => RenderAccess.Read<bool>(this, 1); set => RenderAccess.Write(this, 1, value); }
}

public sealed class AudioReverbZone : Component
{
    public AudioReverbZoneShape Shape { get => RenderAccess.Read<AudioReverbZoneShape>(this, 1); set => RenderAccess.Write(this, 1, value); }
    /// <summary>Metres.</summary>
    public float Radius { get => RenderAccess.Read<float>(this, 2); set => RenderAccess.Write(this, 2, System.Math.Max(0, RenderAccess.Finite(value))); }
    /// <summary>Metres.</summary>
    public float FadeDistance { get => RenderAccess.Read<float>(this, 3); set => RenderAccess.Write(this, 3, System.Math.Max(0, RenderAccess.Finite(value))); }
    /// <summary>Metres.</summary>
    public Vector3 HalfExtents { get => RenderAccess.Read<Vector3>(this, 4); set => RenderAccess.Write(this, 4, value); }
    public string Bus { get => SettingText.Read(this, 5); set => SettingText.Send(this, 5, value); }
    /// <summary>Decibels.</summary>
    public float SendDb { get => RenderAccess.Read<float>(this, 6); set => RenderAccess.Write(this, 6, System.Math.Clamp(RenderAccess.Finite(value), -80f, 12f)); }
    public int Priority { get => RenderAccess.Read<int>(this, 7); set => RenderAccess.Write(this, 7, value); }
}

public sealed class GeometryCache : Component
{
    /// <summary>Changing the asset discards sampled frames and resets playback time.</summary>
    public GeometryCacheAsset Asset { get => RenderAccess.Read<GeometryCacheAsset>(this, 1); set => RenderAccess.Write(this, 1, value); }
    /// <summary>Seconds.</summary>
    public double Start { get => RenderAccess.Read<double>(this, 2); set => RenderAccess.Write(this, 2, value); }
    /// <summary>Seconds.</summary>
    public double End { get => RenderAccess.Read<double>(this, 3); set => RenderAccess.Write(this, 3, value); }
    /// <summary>Seconds.</summary>
    public double Offset { get => RenderAccess.Read<double>(this, 4); set => RenderAccess.Write(this, 4, value); }
    /// <summary>Playback multiplier.</summary>
    public double Rate { get => RenderAccess.Read<double>(this, 5); set => RenderAccess.Write(this, 5, value); }
    public bool Timeline { get => RenderAccess.Read<bool>(this, 6); set => RenderAccess.Write(this, 6, value); }
    public bool Loop { get => RenderAccess.Read<bool>(this, 7); set => RenderAccess.Write(this, 7, value); }
    public bool Nearest { get => RenderAccess.Read<bool>(this, 8); set => RenderAccess.Write(this, 8, value); }
}

public sealed class MaterialParameterDrivers : Component
{
    public SettingsList<MaterialBindingView> Bindings => new(this, 100, static (o, i) => new(o, i));

}
