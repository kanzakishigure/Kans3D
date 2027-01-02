using System;
namespace Kans;

public enum CameraProjection { Perspective, Orthographic }
public enum LightUnit { Candela, Lumens, Lux, Nits }
internal enum AreaLightUnit { Nits, Lumens }
public enum AreaLightShape { Rectangle, Disc }
public enum ShadowFilter { PCF3x3, PCF5x5Tent, PCSS }
public enum ShadowMethod { ShadowMap, RayTraced }
public enum VolumeShape { Global, Box, Sphere }
public enum ReflectionProbeMode { Baked, Realtime, Custom }
public enum ReflectionProbeShape { Box, Sphere }
public enum ProbeRefreshMode { OnEnable, EveryFrame, ViaScripting }
public enum IrradianceVolumeMode { Baked, Realtime }
public enum IrradianceOrder { L1 = 1, L2 }
public enum VideoClockSource : byte { Game, Timeline, AudioSource }
public enum VideoEndBehavior : byte { Hold, Clear }
public enum TextOverflow { Overflow, Wrap, Ellipsis, ShrinkToFit }
public enum ExposureMode : uint { Manual, PhysicalCamera, Automatic }
public readonly record struct Ray(Vector3 Origin, Vector3 Direction);
public readonly record struct Bounds(Vector3 Min, Vector3 Max);

internal static unsafe class RenderAccess
{
    internal static int PathIndex(int parent, int child, int index = 0)
    {
        if ((uint)parent >= 1024 || (uint)child >= 1024 || (uint)index >= 2048)
            throw new ArgumentOutOfRangeException();
        return (parent << 21) | (child << 11) | index;
    }
    // Nested collections use two checked indices within the non-negative slot argument.
    internal static int Slot(int parent, int index = 0)
    {
        if ((uint)parent > 32767 || (uint)index > 65535) throw new ArgumentOutOfRangeException();
        return (parent << 16) | index;
    }
    // High word selects the component. Low word selects its property.
    internal static T Read<T>(Component? owner, uint field, T value = default, int index = 0) where T : unmanaged
    {
        if (index < 0) throw new ArgumentOutOfRangeException(nameof(index));
        Transfer(owner, field, &value, index);
        return value;
    }
    internal static T Finite<T>(T value, [System.Runtime.CompilerServices.CallerMemberName] string property = "") where T : unmanaged
    {
        if (typeof(T) == typeof(double) && !double.IsFinite(*(double*)&value))
            throw new ArgumentOutOfRangeException(property, "Expected a finite number.");
        int count = typeof(T) == typeof(float) ? 1 : typeof(T) == typeof(Vector2) ? 2 :
                    typeof(T) == typeof(Vector3) ? 3 : typeof(T) == typeof(Vector4) || typeof(T) == typeof(Quaternion) ||
                    typeof(T) == typeof(Interop.PropertyValue) ? 4 : 0;
        for (int i = 0; i < count; ++i)
            if (!float.IsFinite(((float*)&value)[i]))
                throw new ArgumentOutOfRangeException(property, "Expected finite components.");
        return value;
    }

    internal static void Write<T>(Component? owner, uint field, T value, int index = 0,
        [System.Runtime.CompilerServices.CallerMemberName] string property = "") where T : unmanaged
    {
        if (index < 0) throw new ArgumentOutOfRangeException(nameof(index));
        Finite(value, property);
        Transfer(owner, field, &value, ~index);
    }
    private static void Transfer(Component? owner, uint field, void* data, int index)
    {
        ulong key = ((ulong)(owner?.NativeID ?? 0) << 32) | field;
        if (Scene.Call(SceneOp.Render, owner?.Entity.ID ?? 0, key, data, index) == 0)
            throw new InvalidOperationException("Unavailable rendering component, property or slot.");
    }
}

/// <summary>Linear RGB emission. Temperature is in kelvin, shadow distances in metres and angular radius in degrees.</summary>
public abstract class Light : Component
{
    public uint RenderLayers { get => RenderAccess.Read<uint>(this, 22); set => RenderAccess.Write(this, 22, value); }
    /// <summary>Directional lights use lux. Point and spot lights use candela or lumens.
    /// Area lights use nits or lumens. Changing units converts intensity to preserve emitted light.</summary>
    public virtual LightUnit Unit
    {
        get => LightUnit.Lux;
        set
        {
            if (value != LightUnit.Lux) throw new ArgumentOutOfRangeException(nameof(value));
        }
    }

    private protected void SetPunctualUnit(uint field, LightUnit value)
    {
        if (value is not (LightUnit.Candela or LightUnit.Lumens)) throw new ArgumentOutOfRangeException(nameof(value));
        RenderAccess.Write(this, field, value);
    }
    public Vector3 Color { get => RenderAccess.Read<Vector3>(this, 1); set => RenderAccess.Write(this, 1, value); }
    public float Intensity { get => RenderAccess.Read<float>(this, 2); set => RenderAccess.Write(this, 2, value); }
    public bool UseTemperature { get => RenderAccess.Read<bool>(this, 3); set => RenderAccess.Write(this, 3, value); }
    public float Temperature { get => RenderAccess.Read<float>(this, 4); set => RenderAccess.Write(this, 4, value); }
    public float DiffuseScale { get => RenderAccess.Read<float>(this, 5); set => RenderAccess.Write(this, 5, value); }
    public float SpecularScale { get => RenderAccess.Read<float>(this, 6); set => RenderAccess.Write(this, 6, value); }
    public float VolumetricScattering { get => RenderAccess.Read<float>(this, 7); set => RenderAccess.Write(this, 7, value); }
    public bool CastShadows { get => RenderAccess.Read<bool>(this, 8); set => RenderAccess.Write(this, 8, value); }
    public uint ShadowResolution { get => RenderAccess.Read<uint>(this, 9); set => RenderAccess.Write(this, 9, value); }
    /// <summary>Constant rasterizer depth bias, in depth buffer units.</summary>
    public float ShadowBias { get => RenderAccess.Read<float>(this, 10); set => RenderAccess.Write(this, 10, value); }
    /// <summary>Multiplier for the depth slope.</summary>
    public float ShadowSlopeBias { get => RenderAccess.Read<float>(this, 11); set => RenderAccess.Write(this, 11, value); }
    public float ShadowNormalOffset { get => RenderAccess.Read<float>(this, 12); set => RenderAccess.Write(this, 12, value); }
    public ShadowFilter ShadowFilter { get => RenderAccess.Read<ShadowFilter>(this, 13); set => RenderAccess.Write(this, 13, value); }
    public float ShadowAngularRadius { get => RenderAccess.Read<float>(this, 14); set => RenderAccess.Write(this, 14, value); }
    public float ShadowSourceRadius { get => RenderAccess.Read<float>(this, 15); set => RenderAccess.Write(this, 15, value); }
    public uint ShadowCascades { get => RenderAccess.Read<uint>(this, 16); set => RenderAccess.Write(this, 16, value); }
    public float ShadowLambda { get => RenderAccess.Read<float>(this, 17); set => RenderAccess.Write(this, 17, value); }
    public float ShadowMaxDistance { get => RenderAccess.Read<float>(this, 18); set => RenderAccess.Write(this, 18, value); }
    public float ShadowBlend { get => RenderAccess.Read<float>(this, 19); set => RenderAccess.Write(this, 19, value); }
    public ShadowMethod ShadowMethod { get => RenderAccess.Read<ShadowMethod>(this, 20); set => RenderAccess.Write(this, 20, value); }
}

/// <summary>Direction is in world space. Intensity is in lux.</summary>
public sealed class DirectionalLight : Light
{
    public bool VolumetricShadow { get => RenderAccess.Read<bool>(this, 21); set => RenderAccess.Write(this, 21, value); }
    public Vector3 Direction { get => RenderAccess.Read<Vector3>(this, 40); set => RenderAccess.Write(this, 40, value); }
    public bool CastContactShadows { get => RenderAccess.Read<bool>(this, 41); set => RenderAccess.Write(this, 41, value); }
    public float ContactShadowLength { get => RenderAccess.Read<float>(this, 42); set => RenderAccess.Write(this, 42, value); }
    public float ContactShadowThickness { get => RenderAccess.Read<float>(this, 43); set => RenderAccess.Write(this, 43, value); }
}

/// <summary>Range and contact shadow distances are in metres.</summary>
public sealed class PointLight : Light
{
    public bool VolumetricShadow { get => RenderAccess.Read<bool>(this, 21); set => RenderAccess.Write(this, 21, value); }
    public float Range { get => RenderAccess.Read<float>(this, 40); set => RenderAccess.Write(this, 40, value); }
    public override LightUnit Unit { get => RenderAccess.Read<LightUnit>(this, 41); set => SetPunctualUnit(41, value); }
    public bool CastContactShadows { get => RenderAccess.Read<bool>(this, 42); set => RenderAccess.Write(this, 42, value); }
    public float ContactShadowLength { get => RenderAccess.Read<float>(this, 43); set => RenderAccess.Write(this, 43, value); }
    public float ContactShadowThickness { get => RenderAccess.Read<float>(this, 44); set => RenderAccess.Write(this, 44, value); }
}

/// <summary>Cone half angles and cookie rotation are in degrees. Range and beam distances are in metres.</summary>
public sealed class SpotLight : Light
{
    public bool VolumetricShadow { get => RenderAccess.Read<bool>(this, 21); set => RenderAccess.Write(this, 21, value); }
    public float InnerConeAngle { get => RenderAccess.Read<float>(this, 40); set => RenderAccess.Write(this, 40, value); }
    public float OuterConeAngle { get => RenderAccess.Read<float>(this, 41); set => RenderAccess.Write(this, 41, Math.Clamp(RenderAccess.Finite(value), 0.01f, 89f)); }
    public TextureAsset Cookie { get => RenderAccess.Read<TextureAsset>(this, 42); set => RenderAccess.Write(this, 42, value); }
    public float CookieRotation { get => RenderAccess.Read<float>(this, 43); set => RenderAccess.Write(this, 43, value); }
    public Vector2 CookieScale { get => RenderAccess.Read<Vector2>(this, 44); set => RenderAccess.Write(this, 44, value); }
    public bool BeamEnabled { get => RenderAccess.Read<bool>(this, 45); set => RenderAccess.Write(this, 45, value); }
    public float BeamIntensity { get => RenderAccess.Read<float>(this, 46); set => RenderAccess.Write(this, 46, value); }
    public float BeamLength { get => RenderAccess.Read<float>(this, 47); set => RenderAccess.Write(this, 47, value); }
    public float BeamStartFade { get => RenderAccess.Read<float>(this, 48); set => RenderAccess.Write(this, 48, value); }
    public float BeamEndFade { get => RenderAccess.Read<float>(this, 49); set => RenderAccess.Write(this, 49, value); }
    public bool BeamUseShadow { get => RenderAccess.Read<bool>(this, 50); set => RenderAccess.Write(this, 50, value); }
    public bool BeamUseCookie { get => RenderAccess.Read<bool>(this, 51); set => RenderAccess.Write(this, 51, value); }
    public uint BeamSamples { get => RenderAccess.Read<uint>(this, 52); set => RenderAccess.Write(this, 52, value); }
    public float Range { get => RenderAccess.Read<float>(this, 53); set => RenderAccess.Write(this, 53, value); }
    public override LightUnit Unit { get => RenderAccess.Read<LightUnit>(this, 54); set => SetPunctualUnit(54, value); }
    public bool CastContactShadows { get => RenderAccess.Read<bool>(this, 55); set => RenderAccess.Write(this, 55, value); }
    public float ContactShadowLength { get => RenderAccess.Read<float>(this, 56); set => RenderAccess.Write(this, 56, value); }
    public float ContactShadowThickness { get => RenderAccess.Read<float>(this, 57); set => RenderAccess.Write(this, 57, value); }
}

public enum SpriteLighting { Material, Plane, Both }
public enum LightShape2D { Point, Global, Polygon, Sprite }
public enum ShadowShape2D { Outline, Polygon, Colliders }

public sealed class Light2D : Component
{
    public LightShape2D Shape { get => RenderAccess.Read<LightShape2D>(this, 1); set => RenderAccess.Write(this, 1, value); }
    public Vector3 Color { get => RenderAccess.Read<Vector3>(this, 2); set => RenderAccess.Write(this, 2, value); }
    public float Strength { get => RenderAccess.Read<float>(this, 3); set => RenderAccess.Write(this, 3, value); }
    public float Height { get => RenderAccess.Read<float>(this, 4); set => RenderAccess.Write(this, 4, value); }
    public float InnerRadius { get => RenderAccess.Read<float>(this, 5); set => RenderAccess.Write(this, 5, value); }
    public float Radius { get => RenderAccess.Read<float>(this, 6); set => RenderAccess.Write(this, 6, value); }
    public float InnerAngle { get => RenderAccess.Read<float>(this, 7); set => RenderAccess.Write(this, 7, value); }
    public float Angle { get => RenderAccess.Read<float>(this, 8); set => RenderAccess.Write(this, 8, value); }
    public float Falloff { get => RenderAccess.Read<float>(this, 9); set => RenderAccess.Write(this, 9, value); }
    public bool Multiply { get => RenderAccess.Read<bool>(this, 10); set => RenderAccess.Write(this, 10, value); }
    public SpriteAsset Sprite { get => RenderAccess.Read<SpriteAsset>(this, 11); set => RenderAccess.Write(this, 11, value); }
    public float ShadowStrength { get => RenderAccess.Read<float>(this, 12); set => RenderAccess.Write(this, 12, value); }
    public float Softness { get => RenderAccess.Read<float>(this, 13); set => RenderAccess.Write(this, 13, value); }
    public float Glow { get => RenderAccess.Read<float>(this, 14); set => RenderAccess.Write(this, 14, value); }
    public uint GlowLayer { get => RenderAccess.Read<uint>(this, 15); set => RenderAccess.Write(this, 15, value); }
    public Vector2[] Points
    {
        get
        {
            var values = new Vector2[RenderAccess.Read<int>(this, 20)];
            for (int i = 0; i < values.Length; ++i) values[i] = RenderAccess.Read<Vector2>(this, 21, index: i);
            return values;
        }
        set
        {
            foreach (var item in value) RenderAccess.Finite(item);
            RenderAccess.Write(this, 20, value.Length);
            for (int i = 0; i < value.Length; ++i) RenderAccess.Write(this, 21, value[i], i);
        }
    }
    public uint[] Layers
    {
        get
        {
            var values = new uint[RenderAccess.Read<int>(this, 22)];
            for (int i = 0; i < values.Length; ++i) values[i] = RenderAccess.Read<uint>(this, 23, index: i);
            return values;
        }
        set
        {
            foreach (var item in value) RenderAccess.Finite(item);
            RenderAccess.Write(this, 22, value.Length);
            for (int i = 0; i < value.Length; ++i) RenderAccess.Write(this, 23, value[i], i);
        }
    }
    public uint[] ShadowLayers
    {
        get
        {
            var values = new uint[RenderAccess.Read<int>(this, 24)];
            for (int i = 0; i < values.Length; ++i) values[i] = RenderAccess.Read<uint>(this, 25, index: i);
            return values;
        }
        set
        {
            foreach (var item in value) RenderAccess.Finite(item);
            RenderAccess.Write(this, 24, value.Length);
            for (int i = 0; i < value.Length; ++i) RenderAccess.Write(this, 25, value[i], i);
        }
    }
}

public sealed class ShadowCaster2D : Component
{
    public ShadowShape2D Shape { get => RenderAccess.Read<ShadowShape2D>(this, 1); set => RenderAccess.Write(this, 1, value); }
    public bool SelfShadow { get => RenderAccess.Read<bool>(this, 2); set => RenderAccess.Write(this, 2, value); }
    public Vector2[] Points
    {
        get
        {
            var values = new Vector2[RenderAccess.Read<int>(this, 20)];
            for (int i = 0; i < values.Length; ++i) values[i] = RenderAccess.Read<Vector2>(this, 21, index: i);
            return values;
        }
        set
        {
            foreach (var item in value) RenderAccess.Finite(item);
            RenderAccess.Write(this, 20, value.Length);
            for (int i = 0; i < value.Length; ++i) RenderAccess.Write(this, 21, value[i], i);
        }
    }
}

/// <summary>Dimensions and range are in metres.</summary>
public sealed class AreaLight : Light
{
    public AreaLightShape Shape { get => RenderAccess.Read<AreaLightShape>(this, 40); set => RenderAccess.Write(this, 40, value); }
    public override LightUnit Unit
    {
        get => RenderAccess.Read<AreaLightUnit>(this, 41) == AreaLightUnit.Nits ? LightUnit.Nits : LightUnit.Lumens;
        set => RenderAccess.Write(this, 41, value switch
        {
            LightUnit.Lumens => AreaLightUnit.Lumens,
            LightUnit.Nits => AreaLightUnit.Nits,
            _ => throw new ArgumentOutOfRangeException(nameof(value))
        });
    }
    public float Width { get => RenderAccess.Read<float>(this, 42); set => RenderAccess.Write(this, 42, value); }
    public float Height { get => RenderAccess.Read<float>(this, 43); set => RenderAccess.Write(this, 43, value); }
    public float Radius { get => RenderAccess.Read<float>(this, 44); set => RenderAccess.Write(this, 44, value); }
    public float Range { get => RenderAccess.Read<float>(this, 45); set => RenderAccess.Write(this, 45, value); }
    public bool TwoSided { get => RenderAccess.Read<bool>(this, 46); set => RenderAccess.Write(this, 46, value); }
    public TextureAsset SourceTexture { get => RenderAccess.Read<TextureAsset>(this, 47); set => RenderAccess.Write(this, 47, value); }
}

/// <summary>Clip distances and orthographic height are in metres. Screen coordinates use game pixels with Y increasing downwards.</summary>
public unsafe class Camera : Component
{
    public uint RenderLayers { get => RenderAccess.Read<uint>(this, 11); set => RenderAccess.Write(this, 11, value); }
    public int Order { get => RenderAccess.Read<int>(this, 12); set => RenderAccess.Write(this, 12, value); }
    public CameraClear Clear { get => RenderAccess.Read<CameraClear>(this, 13); set => RenderAccess.Write(this, 13, value); }
    public Vector4 ClearColour { get => RenderAccess.Read<Vector4>(this, 14); set => RenderAccess.Write(this, 14, value); }
    public Vector4 Rectangle { get => RenderAccess.Read<Vector4>(this, 15); set => RenderAccess.Write(this, 15, value); }
    public TextureAsset Output { get => RenderAccess.Read<TextureAsset>(this, 16); set => RenderAccess.Write(this, 16, value); }
    public bool PostEffects { get => RenderAccess.Read<bool>(this, 17); set => RenderAccess.Write(this, 17, value); }
    public bool FullQuality { get => RenderAccess.Read<bool>(this, 18); set => RenderAccess.Write(this, 18, value); }
    public bool Draw { get => RenderAccess.Read<bool>(this, 19); set => RenderAccess.Write(this, 19, value); }

    public void Render() => Capture(new ulong[2]);
    public void Render(uint layers) => Capture(new ulong[] { 1, layers });
    public void Render(params Entity[] objects)
    {
        var args = new ulong[objects.Length + 2];
        args[0] = 2;
        for (int i = 0; i < objects.Length; ++i) args[i + 2] = objects[i].ID;
        Capture(args);
    }
    private void Capture(ulong[] args)
    {
        fixed (ulong* data = args)
            if (Scene.Call(SceneOp.Render, Entity.ID, 60004, data, args.Length) == 0)
                throw new InvalidOperationException("Camera capture failed. Check the output texture and scene resources.");
    }

    public bool Primary { get => RenderAccess.Read<bool>(this, 1); set => RenderAccess.Write(this, 1, value); }
    public bool FixedAspectRatio { get => RenderAccess.Read<bool>(this, 2); set => RenderAccess.Write(this, 2, value); }
    public CameraProjection ProjectionType { get => RenderAccess.Read<CameraProjection>(this, 3); set => RenderAccess.Write(this, 3, value); }
    /// <summary>Vertical perspective field of view in degrees.</summary>
    public float PerspectiveVerticalFOV { get => RenderAccess.Read<float>(this, 4); set => RenderAccess.Write(this, 4, Math.Clamp(RenderAccess.Finite(value), 1f, 179f)); }
    public float OrthographicSize { get => RenderAccess.Read<float>(this, 5); set => RenderAccess.Write(this, 5, Math.Clamp(RenderAccess.Finite(value), 0.01f, 10000f)); }
    public float PerspectiveNearClip { get => RenderAccess.Read<float>(this, 6); set => RenderAccess.Write(this, 6, Math.Clamp(RenderAccess.Finite(value), 0.001f, 1000f)); }
    public float PerspectiveFarClip { get => RenderAccess.Read<float>(this, 7); set => RenderAccess.Write(this, 7, Math.Clamp(RenderAccess.Finite(value), 0.01f, 100000f)); }
    public float OrthographicNearClip { get => RenderAccess.Read<float>(this, 8); set => RenderAccess.Write(this, 8, value); }
    public float OrthographicFarClip { get => RenderAccess.Read<float>(this, 9); set => RenderAccess.Write(this, 9, value); }
    public float AspectRatio { get => RenderAccess.Read<float>(this, 10); set => RenderAccess.Write(this, 10, value); }
    public static Camera? Main => Scene.Resolve(Scene.Call(SceneOp.MainCamera))?.GetComponent<Camera>();
    /// <summary>Game pixels from top left. Z is distance along the view direction in metres, negative behind the camera.</summary>
    public Vector3 WorldToScreenPoint(Vector3 world) => RenderAccess.Read(this, 90, world);
    /// <summary>Z is signed view distance in metres.</summary>
    public Vector3 WorldToViewportPoint(Vector3 world) => RenderAccess.Read(this, 91, world);
    /// <summary>Supply signed view distance in metres as Z.</summary>
    public Vector3 ScreenToWorldPoint(Vector3 screen) => RenderAccess.Read(this, 92, screen);
    public Ray ScreenPointToRay(Vector2 pixel)
    {
        var start = RenderAccess.Read(this, 93, new Vector3(pixel.X, pixel.Y, -1));
        var end = RenderAccess.Read(this, 93, new Vector3(pixel.X, pixel.Y, 1));
        return new Ray(start, Vector3.Normalize((end - start)));
    }
}

/// <summary>Material slots are zero-based. Bounds are in world space. Visibility affects only this mesh.</summary>
public sealed class MeshRenderer : Component
{
    public bool Visible { get => RenderAccess.Read<bool>(this, 1); set => RenderAccess.Write(this, 1, value); }
    public bool CastShadows { get => RenderAccess.Read<bool>(this, 2); set => RenderAccess.Write(this, 2, value); }
    public bool ReceiveShadows { get => RenderAccess.Read<bool>(this, 3); set => RenderAccess.Write(this, 3, value); }
    public bool RenderCustomDepth { get => RenderAccess.Read<bool>(this, 4); set => RenderAccess.Write(this, 4, value); }
    public byte CustomStencil { get => RenderAccess.Read<byte>(this, 5); set => RenderAccess.Write(this, 5, value); }
    /// <summary>Imported or runtime mesh. Editable meshes own their geometry.</summary>
    public MeshAsset Mesh { get => RenderAccess.Read<MeshAsset>(this, 6); set => RenderAccess.Write(this, 6, value); }
    public float CullScreenSize { get => RenderAccess.Read<float>(this, 7); set => RenderAccess.Write(this, 7, value); }
    public int MaterialCount => RenderAccess.Read<int>(this, 90);
    public MaterialAsset GetMaterial(int slot) => slot < 0 ? throw new ArgumentOutOfRangeException(nameof(slot)) : RenderAccess.Read<MaterialAsset>(this, 91, default, slot);
    public void SetMaterial(int slot, MaterialAsset material)
    {
        if (slot < 0) throw new ArgumentOutOfRangeException(nameof(slot));
        RenderAccess.Write(this, 91, material, slot);
    }
    public Bounds WorldBounds => RenderAccess.Read<Bounds>(this, 92);
}

/// <summary>The texture reference belongs to this instance. UV coordinates are normalized.</summary>
public sealed partial class SpriteRenderer
{
    public SpriteLighting Lighting { get => RenderAccess.Read<SpriteLighting>(this, 5); set => RenderAccess.Write(this, 5, value); }
    public MaterialAsset Material { get => RenderAccess.Read<MaterialAsset>(this, 4); set => RenderAccess.Write(this, 4, value); }
    public SpriteAsset Sprite { get => RenderAccess.Read<SpriteAsset>(this, 3); set => RenderAccess.Write(this, 3, value); }
    public TextureAsset Texture { get => RenderAccess.Read<TextureAsset>(this, 1); set => RenderAccess.Write(this, 1, value); }
    public float TilingFactor { get => RenderAccess.Read<float>(this, 2); set => RenderAccess.Write(this, 2, value); }
}

/// <summary>Text size and layout dimensions are in world units.</summary>
public sealed partial class TextRenderer
{
    public FontAsset Font { get => RenderAccess.Read<FontAsset>(this, 1); set => RenderAccess.Write(this, 1, value); }
    public float Size { get => RenderAccess.Read<float>(this, 2); set => RenderAccess.Write(this, 2, value); }
    public float BoxHeight { get => RenderAccess.Read<float>(this, 3); set => RenderAccess.Write(this, 3, value); }
    public float LineSpacing { get => RenderAccess.Read<float>(this, 4); set => RenderAccess.Write(this, 4, value); }
    public float LetterSpacing { get => RenderAccess.Read<float>(this, 5); set => RenderAccess.Write(this, 5, value); }
    public TextOverflow Overflow { get => RenderAccess.Read<TextOverflow>(this, 6); set => RenderAccess.Write(this, 6, value); }
    public SpriteLighting Lighting { get => RenderAccess.Read<SpriteLighting>(this, 10); set => RenderAccess.Write(this, 10, value); }
    public bool AlwaysOnTop { get => RenderAccess.Read<bool>(this, 7); set => RenderAccess.Write(this, 7, value); }
    public bool DoubleSided { get => RenderAccess.Read<bool>(this, 8); set => RenderAccess.Write(this, 8, value); }
    public bool CastShadows { get => RenderAccess.Read<bool>(this, 9); set => RenderAccess.Write(this, 9, value); }
    public string Language { get => ReadText("Language"); set => WriteText("Language", value); }
}

/// <summary>Playback offset is in seconds. Speed is a multiplier.</summary>
public sealed class VideoPlayer : Component
{
    public bool Play() => RenderAccess.Read<bool>(this, 90);
    public void Pause() => RenderAccess.Write(this, 91, true);
    public void Stop() => RenderAccess.Write(this, 92, true);
    /// <summary>Set the game clock in seconds. External clocks control their own position.</summary>
    public void Seek(double seconds) => RenderAccess.Write(this, 93, seconds);
    public bool IsPlaying => RenderAccess.Read<bool>(this, 94);
    /// <summary>Playback position in seconds, or the game clock while awaiting a sample.</summary>
    public double Time => RenderAccess.Read<double>(this, 95);
    /// <summary>Duration in seconds, or zero until the clip is available.</summary>
    public double Duration => RenderAccess.Read<double>(this, 96);
    public VideoClipAsset Clip { get => RenderAccess.Read<VideoClipAsset>(this, 1); set => RenderAccess.Write(this, 1, value); }
    public TextureAsset Target { get => RenderAccess.Read<TextureAsset>(this, 2); set => RenderAccess.Write(this, 2, value); }
    public bool Loop { get => RenderAccess.Read<bool>(this, 3); set => RenderAccess.Write(this, 3, value); }
    public double Speed { get => RenderAccess.Read<double>(this, 4); set => RenderAccess.Write(this, 4, value); }
    public bool PlayOnStart { get => RenderAccess.Read<bool>(this, 5); set => RenderAccess.Write(this, 5, value); }
    public VideoEndBehavior EndBehavior { get => RenderAccess.Read<VideoEndBehavior>(this, 6); set => RenderAccess.Write(this, 6, value); }
    public VideoClockSource ClockSource { get => RenderAccess.Read<VideoClockSource>(this, 7); set => RenderAccess.Write(this, 7, value); }
    public ulong ClockEntity { get => RenderAccess.Read<ulong>(this, 8); set => RenderAccess.Write(this, 8, value); }
    public double Offset { get => RenderAccess.Read<double>(this, 9); set => RenderAccess.Write(this, 9, value); }
}

/// <summary>Extents, radius and blend distance are in metres. Weight runs from zero to one.</summary>
public sealed class Volume : Component
{
    public VolumeProfileAsset Profile { get => RenderAccess.Read<VolumeProfileAsset>(this, 1); set => RenderAccess.Write(this, 1, value); }
    public VolumeShape Shape { get => RenderAccess.Read<VolumeShape>(this, 2); set => RenderAccess.Write(this, 2, value); }
    public Vector3 HalfExtents { get => RenderAccess.Read<Vector3>(this, 3); set => RenderAccess.Write(this, 3, value); }
    public float Radius { get => RenderAccess.Read<float>(this, 4); set => RenderAccess.Write(this, 4, value); }
    public float BlendDistance { get => RenderAccess.Read<float>(this, 5); set => RenderAccess.Write(this, 5, value); }
    public float Priority { get => RenderAccess.Read<float>(this, 6); set => RenderAccess.Write(this, 6, value); }
    public float Weight { get => RenderAccess.Read<float>(this, 7); set => RenderAccess.Write(this, 7, Math.Clamp(RenderAccess.Finite(value), 0f, 1f)); }
    public bool Enabled { get => RenderAccess.Read<bool>(this, 8); set => RenderAccess.Write(this, 8, value); }
    public bool CaptureOcclusion { get => RenderAccess.Read<bool>(this, 9); set => RenderAccess.Write(this, 9, value); }
    public int CaptureResolution { get => RenderAccess.Read<int>(this, 10); set => RenderAccess.Write(this, 10, Math.Clamp(RenderAccess.Finite(value), 16, 2048)); }
    public Vector3 CaptureDirection { get => RenderAccess.Read<Vector3>(this, 11); set => RenderAccess.Write(this, 11, value); }
}

/// <summary>Distances are in metres. Resolution is the face size in pixels.</summary>
public sealed class ReflectionProbe : Component
{
    public ReflectionProbeMode Mode { get => RenderAccess.Read<ReflectionProbeMode>(this, 1); set => RenderAccess.Write(this, 1, value); }
    public ReflectionProbeShape Shape { get => RenderAccess.Read<ReflectionProbeShape>(this, 2); set => RenderAccess.Write(this, 2, value); }
    public Vector3 Extents { get => RenderAccess.Read<Vector3>(this, 3); set => RenderAccess.Write(this, 3, value); }
    public float Radius { get => RenderAccess.Read<float>(this, 4); set => RenderAccess.Write(this, 4, value); }
    public float BlendDistance { get => RenderAccess.Read<float>(this, 5); set => RenderAccess.Write(this, 5, value); }
    public bool BoxProjection { get => RenderAccess.Read<bool>(this, 6); set => RenderAccess.Write(this, 6, value); }
    public bool SeparateProjection { get => RenderAccess.Read<bool>(this, 7); set => RenderAccess.Write(this, 7, value); }
    public Vector3 ProjectionExtents { get => RenderAccess.Read<Vector3>(this, 8); set => RenderAccess.Write(this, 8, value); }
    public Vector3 ProjectionOffset { get => RenderAccess.Read<Vector3>(this, 9); set => RenderAccess.Write(this, 9, value); }
    public Vector3 CaptureOffset { get => RenderAccess.Read<Vector3>(this, 10); set => RenderAccess.Write(this, 10, value); }
    public int Importance { get => RenderAccess.Read<int>(this, 11); set => RenderAccess.Write(this, 11, value); }
    public float Intensity { get => RenderAccess.Read<float>(this, 12); set => RenderAccess.Write(this, 12, value); }
    public uint Resolution
    {
        get => RenderAccess.Read<uint>(this, 13);
        set => RenderAccess.Write(this, 13, value is 64 or 128 or 256 or 512 ? value : throw new ArgumentOutOfRangeException(nameof(value)));
    }
    public float CaptureNearClip { get => RenderAccess.Read<float>(this, 14); set => RenderAccess.Write(this, 14, Math.Clamp(RenderAccess.Finite(value), 0.001f, 1000f)); }
    public ProbeRefreshMode RefreshMode { get => RenderAccess.Read<ProbeRefreshMode>(this, 15); set => RenderAccess.Write(this, 15, value); }
    public bool TimeSlicing { get => RenderAccess.Read<bool>(this, 16); set => RenderAccess.Write(this, 16, value); }
    public EnvMapAsset Custom { get => RenderAccess.Read<EnvMapAsset>(this, 17); set => RenderAccess.Write(this, 17, value); }
    public void Refresh() => RenderAccess.Write(this, 90, true);
}

/// <summary>Extents, probe spacing and blend distance are in metres. NormalBias and ViewBias are in grid cells.</summary>
public sealed class IrradianceVolume : Component
{
    public IrradianceVolumeMode Mode { get => RenderAccess.Read<IrradianceVolumeMode>(this, 1); set => RenderAccess.Write(this, 1, value); }
    public Vector3 Extents { get => RenderAccess.Read<Vector3>(this, 2); set => RenderAccess.Write(this, 2, value); }
    public float ProbeSpacing { get => RenderAccess.Read<float>(this, 3); set => RenderAccess.Write(this, 3, Math.Clamp(RenderAccess.Finite(value), 0.001f, 100000f)); }
    public float BlendDistance { get => RenderAccess.Read<float>(this, 4); set => RenderAccess.Write(this, 4, value); }
    public int Importance { get => RenderAccess.Read<int>(this, 5); set => RenderAccess.Write(this, 5, value); }
    public float Intensity { get => RenderAccess.Read<float>(this, 6); set => RenderAccess.Write(this, 6, value); }
    public float NormalBias { get => RenderAccess.Read<float>(this, 7); set => RenderAccess.Write(this, 7, value); }
    public float ViewBias { get => RenderAccess.Read<float>(this, 8); set => RenderAccess.Write(this, 8, value); }
    public IrradianceOrder SHOrder { get => RenderAccess.Read<IrradianceOrder>(this, 9); set => RenderAccess.Write(this, 9, value); }
    public uint CaptureResolution
    {
        get => RenderAccess.Read<uint>(this, 10);
        set => RenderAccess.Write(this, 10, value is 16 or 32 or 64 ? value : throw new ArgumentOutOfRangeException(nameof(value)));
    }
    public float ValidityThreshold { get => RenderAccess.Read<float>(this, 11); set => RenderAccess.Write(this, 11, Math.Clamp(RenderAccess.Finite(value), 0f, 1f)); }
}

/// <summary>Environment rotation is in degrees. Fog distances are in metres and exposure compensation is in stops.</summary>
public static unsafe partial class Scene
{
    public static class Environment
    {
        public static Vector3 BackgroundColor { get => RenderAccess.Read<Vector3>(null, 1); set => RenderAccess.Write(null, 1, value); }
        public static float DiffuseIntensity { get => RenderAccess.Read<float>(null, 2); set => RenderAccess.Write(null, 2, value); }
        public static float SpecularIntensity { get => RenderAccess.Read<float>(null, 3); set => RenderAccess.Write(null, 3, value); }
        public static float Rotation { get => RenderAccess.Read<float>(null, 4); set => RenderAccess.Write(null, 4, value); }
        public static float SkyboxIntensity { get => RenderAccess.Read<float>(null, 5); set => RenderAccess.Write(null, 5, value); }
        public static bool ShowSkybox { get => RenderAccess.Read<bool>(null, 6); set => RenderAccess.Write(null, 6, value); }

        public static class Fog
        {
            public static bool Enabled { get => RenderAccess.Read<bool>(null, 7); set => RenderAccess.Write(null, 7, value); }
            public static float Density { get => RenderAccess.Read<float>(null, 8); set => RenderAccess.Write(null, 8, value); }
            public static float HeightFalloff { get => RenderAccess.Read<float>(null, 9); set => RenderAccess.Write(null, 9, value); }
            public static float BaseHeight { get => RenderAccess.Read<float>(null, 10); set => RenderAccess.Write(null, 10, value); }
            public static Vector3 Albedo { get => RenderAccess.Read<Vector3>(null, 11); set => RenderAccess.Write(null, 11, value); }
            public static float Extinction { get => RenderAccess.Read<float>(null, 12); set => RenderAccess.Write(null, 12, value); }
            public static float Anisotropy { get => RenderAccess.Read<float>(null, 13); set => RenderAccess.Write(null, 13, value); }
            public static float StartDistance { get => RenderAccess.Read<float>(null, 14); set => RenderAccess.Write(null, 14, value); }
            public static float VolumetricDistance { get => RenderAccess.Read<float>(null, 15); set => RenderAccess.Write(null, 15, value); }
            public static float HistoryWeight { get => RenderAccess.Read<float>(null, 16); set => RenderAccess.Write(null, 16, value); }
            public static bool Noise { get => RenderAccess.Read<bool>(null, 17); set => RenderAccess.Write(null, 17, value); }
            public static bool FollowWind { get => RenderAccess.Read<bool>(null, 18); set => RenderAccess.Write(null, 18, value); }
            public static float NoiseScale { get => RenderAccess.Read<float>(null, 19); set => RenderAccess.Write(null, 19, value); }
            public static float NoiseAmount { get => RenderAccess.Read<float>(null, 20); set => RenderAccess.Write(null, 20, value); }
            public static Vector3 NoiseScroll { get => RenderAccess.Read<Vector3>(null, 21); set => RenderAccess.Write(null, 21, value); }
        }

        public static class Exposure
        {
            public static ExposureMode Mode { get => RenderAccess.Read<ExposureMode>(null, 22); set => RenderAccess.Write(null, 22, value); }
            public static float ManualEV100 { get => RenderAccess.Read<float>(null, 23); set => RenderAccess.Write(null, 23, value); }
            public static float Compensation { get => RenderAccess.Read<float>(null, 24); set => RenderAccess.Write(null, 24, value); }
        }
    }
}
