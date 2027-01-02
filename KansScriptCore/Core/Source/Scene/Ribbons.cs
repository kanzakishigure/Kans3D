using System;

namespace Kans;

public readonly struct RibbonColorStop(float at, Vector4 color)
{
    public readonly float At = at;
    public readonly Vector4 Color = color;
}

/// <summary>Texture mode 0 stretches, 1 repeats per unit, and 2 repeats per segment.</summary>
public abstract class Ribbon : Component
{
    /// <summary>Interior pairs of position and width. Positions increase from zero to one.</summary>
    public unsafe void SetWidthKeys(ReadOnlySpan<Vector2> keys)
    {
        fixed (Vector2* data = keys) SetKeys(60031, data, keys.Length);
    }
    public unsafe void SetColorStops(ReadOnlySpan<RibbonColorStop> stops)
    {
        fixed (RibbonColorStop* data = stops) SetKeys(60032, data, stops.Length);
    }
    private unsafe void SetKeys(ulong op, void* data, int length)
    {
        ulong* words = stackalloc ulong[3] { this is Trail ? 1UL : 0, (ulong)data, (ulong)length };
        if (Scene.Call(SceneOp.Render, Entity.ID, op, words, 3) == 0)
            throw new ArgumentException("Use increasing positions between 0 and 1, finite colours and non-negative widths.");
    }
    public Vector4 Color { get => RenderAccess.Read<Vector4>(this, 1); set => RenderAccess.Write(this, 1, value); }
    public Vector4 EndColor { get => RenderAccess.Read<Vector4>(this, 2); set => RenderAccess.Write(this, 2, value); }
    public float Width { get => RenderAccess.Read<float>(this, 3); set => RenderAccess.Write(this, 3, value >= 0 ? value : throw new ArgumentOutOfRangeException(nameof(value))); }
    public float EndWidth { get => RenderAccess.Read<float>(this, 4); set => RenderAccess.Write(this, 4, value >= 0 ? value : throw new ArgumentOutOfRangeException(nameof(value))); }
    public uint SortingLayerID { get => RenderAccess.Read<uint>(this, 22); set => RenderAccess.Write(this, 22, value); }
    public MaskInteraction MaskInteraction { get => RenderAccess.Read<MaskInteraction>(this, 23); set => RenderAccess.Write(this, 23, value); }
    public int SortingOrder { get => RenderAccess.Read<int>(this, 5); set => RenderAccess.Write(this, 5, value); }
    public int TextureMode { get => RenderAccess.Read<int>(this, 6); set => RenderAccess.Write(this, 6, (uint)value <= 2 ? value : throw new ArgumentOutOfRangeException(nameof(value))); }
    public bool Emitting { get => RenderAccess.Read<bool>(this, 7); set => RenderAccess.Write(this, 7, value); }
    public bool WorldSpace { get => RenderAccess.Read<bool>(this, 8); set => RenderAccess.Write(this, 8, value); }
    public bool Flat { get => RenderAccess.Read<bool>(this, 9); set => RenderAccess.Write(this, 9, value); }
    public bool RoundCorners { get => RenderAccess.Read<bool>(this, 10); set => RenderAccess.Write(this, 10, value); }
    public bool RoundEnds { get => RenderAccess.Read<bool>(this, 11); set => RenderAccess.Write(this, 11, value); }
    public bool Lit { get => RenderAccess.Read<bool>(this, 12); set => RenderAccess.Write(this, 12, value); }
    public bool CastShadows { get => RenderAccess.Read<bool>(this, 13); set => RenderAccess.Write(this, 13, value); }
    public MaterialAsset Material { get => RenderAccess.Read<MaterialAsset>(this, 14); set => RenderAccess.Write(this, 14, value); }
}

/// <example>
/// var line = Entity.AddComponent&lt;Line&gt;();
/// line.SetPoint(1, new Vector3(3, 2, 0));
/// line.EndWidth = 0;
/// </example>
public sealed class Line : Ribbon
{
    public bool Closed { get => RenderAccess.Read<bool>(this, 19); set => RenderAccess.Write(this, 19, value); }
    public int Count { get => RenderAccess.Read<int>(this, 20); set => RenderAccess.Write(this, 20, value); }
    public Vector3 GetPoint(int index) => RenderAccess.Read<Vector3>(this, 21, default, index);
    public void SetPoint(int index, Vector3 point) => RenderAccess.Write(this, 21, point, index);
    public void SetPoints(ReadOnlySpan<Vector3> points)
    {
        foreach (var point in points) RenderAccess.Finite(point);
        Count = points.Length;
        for (int i = 0; i < points.Length; ++i) SetPoint(i, points[i]);
    }
}

/// <summary>Local trails use the parent's space. Clear before reusing a pooled object.</summary>
public sealed class Trail : Ribbon
{
    public float Lifetime { get => RenderAccess.Read<float>(this, 15); set => RenderAccess.Write(this, 15, value >= 0 ? value : throw new ArgumentOutOfRangeException(nameof(value))); }
    public float MinimumDistance { get => RenderAccess.Read<float>(this, 16); set => RenderAccess.Write(this, 16, value >= 0 ? value : throw new ArgumentOutOfRangeException(nameof(value))); }
    public float BreakDistance { get => RenderAccess.Read<float>(this, 17); set => RenderAccess.Write(this, 17, value >= 0 ? value : throw new ArgumentOutOfRangeException(nameof(value))); }
    public void Clear() => RenderAccess.Write(this, 18, true);
}
