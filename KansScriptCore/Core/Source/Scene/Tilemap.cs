using System;
using System.Runtime.InteropServices;
using System.Text;
namespace Kans;

public readonly record struct TileSetAsset(AssetHandle Handle) : IAssetReference;
public readonly record struct TileCell(uint ID, uint Flags = 0);
public sealed unsafe class Tilemap : Component
{
    [StructLayout(LayoutKind.Sequential)]
    private struct Request
    {
        public int X, Y, U, V;
        public uint ID, Flags;
        public Vector3 Position;
    }
    [StructLayout(LayoutKind.Sequential)]
    private struct Lookup
    {
        public int X, Y;
        public nint Name, Text;
    }
    public TileSetAsset TileSet { get => RenderAccess.Read<TileSetAsset>(this, 1); set => RenderAccess.Write(this, 1, value); }
    public Vector4 Color { get => RenderAccess.Read<Vector4>(this, 2); set => RenderAccess.Write(this, 2, value); }
    public MaterialAsset Material { get => RenderAccess.Read<MaterialAsset>(this, 3); set => RenderAccess.Write(this, 3, value); }
    public SpriteLighting Lighting { get => RenderAccess.Read<SpriteLighting>(this, 9); set => RenderAccess.Write(this, 9, value); }
    public TileCell GetCell(int x, int y)
    {
        var r = RenderAccess.Read(this, 4, new Request { X = x, Y = y });
        return new(r.ID, r.Flags);
    }
    public void SetCell(int x, int y, uint id, uint flags = 0) => Fill(x, y, x, y, id, flags);
    public void ClearCell(int x, int y) => SetCell(x, y, 0);
    public void Fill(int x, int y, int endX, int endY, uint id, uint flags = 0) =>
        RenderAccess.Write(this, 5, new Request { X = x, Y = y, U = endX, V = endY, ID = id, Flags = flags });
    public Vector3 CellToWorld(int x, int y) => RenderAccess.Read(this, 6, new Request { X = x, Y = y }).Position;
    public (int X, int Y) WorldToCell(Vector3 world)
    {
        var r = RenderAccess.Read(this, 7, new Request { Position = RenderAccess.Finite(world) });
        return (r.X, r.Y);
    }
    public string? GetValue(int x, int y, string name)
    {
        fixed (byte* bytes = Encoding.UTF8.GetBytes(name + "\0"))
            return Marshal.PtrToStringUTF8(RenderAccess.Read(this, 8, new Lookup { X = x, Y = y, Name = (nint)bytes }).Text);
    }
}
