using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Kans;

[StructLayout(LayoutKind.Sequential)]
public struct MeshVertex
{
    public Vector3 Position, Normal;
    public Vector2 UV;
    public Vector4 Colour, Tangent;

    public MeshVertex(Vector3 position, Vector2 uv = default)
    {
        Position = position;
        Normal = new Vector3(0, 0, 1);
        UV = uv;
        Colour = new Vector4(1, 1, 1, 1);
        Tangent = new Vector4(1, 0, 0, 1);
    }
}

[Flags]
public enum MeshCompute { None = 0, Normals = 1, Tangents = 2 }

/// <summary>Each section count covers consecutive indices and selects the next material slot.</summary>
/// <example>
/// var shape = RuntimeMesh.Create("Blade", vertices, indices, compute: MeshCompute.Normals);
/// mesh.Mesh = shape;
/// collider.MeshAsset = shape;
/// shape.SetVertices(0, changed);
/// </example>
public sealed unsafe class RuntimeMesh : RuntimeAsset
{
    private RuntimeMesh(string name, ulong* w, string creator) : base(name, w, creator) {}
    public MeshAsset Mesh => new(Handle);
    public static implicit operator MeshAsset(RuntimeMesh value) => value.Mesh;

    public static RuntimeMesh Create(string name, ReadOnlySpan<MeshVertex> vertices, ReadOnlySpan<uint> indices,
        ReadOnlySpan<uint> sectionCounts = default, MeshCompute compute = MeshCompute.None, Bounds? bounds = null,
        AssetLifetime lifetime = AssetLifetime.Scene, [CallerMemberName] string creator = "")
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(name);
        var handle = Submit(default, name, vertices, indices, sectionCounts, compute, bounds, lifetime);
        ulong* w = stackalloc ulong[2] { handle.Source, handle.Local };
        return new(name, w, creator);
    }

    public void SetData(ReadOnlySpan<MeshVertex> vertices, ReadOnlySpan<uint> indices,
        ReadOnlySpan<uint> sectionCounts = default, MeshCompute compute = MeshCompute.None, Bounds? bounds = null)
    {
        Submit(Handle, Name, vertices, indices, sectionCounts, compute, bounds, default);
    }

    private static AssetHandle Submit(AssetHandle handle, string name, ReadOnlySpan<MeshVertex> vertices,
        ReadOnlySpan<uint> indices, ReadOnlySpan<uint> counts, MeshCompute compute, Bounds? bounds, AssetLifetime lifetime)
    {
        Bounds box = bounds.GetValueOrDefault();
        fixed (MeshVertex* v = vertices)
        fixed (uint* i = indices, c = counts)
        {
            ulong* w = stackalloc ulong[12] { handle.Source, handle.Local, (ulong)v, (ulong)vertices.Length,
                (ulong)i, (ulong)indices.Length, (ulong)c, (ulong)counts.Length, (ulong)compute,
                bounds.HasValue ? (ulong)&box : 0, (ulong)lifetime, 0 };
            if (Scene.Text(SceneOp.Render, name, 0, handle.IsValid ? 60024UL : 60023UL, w, 12) == 0)
                throw new ArgumentException($"Invalid mesh '{name}'. Use finite vertices, in-range triangles and sections covering all indices. Split meshes over 512 MiB or 1,000,000 sections.");
            return new(w[0], w[1]);
        }
    }

    /// <summary>Provide a second texture coordinate per vertex for a_UV1 at location 6.</summary>
    public void SetUV1(ReadOnlySpan<Vector2> coordinates)
    {
        fixed (Vector2* data = coordinates)
        {
            ulong* w = stackalloc ulong[12] { 0, 0, (ulong)data, (ulong)coordinates.Length, 0, 0, 0, 0, 0, 0, 0, 0 };
            Change(60030, w, 12);
        }
    }

    public void SetVertices(int start, ReadOnlySpan<MeshVertex> vertices, MeshCompute compute = MeshCompute.None,
        Bounds? bounds = null)
    {
        Bounds box = bounds.GetValueOrDefault();
        fixed (MeshVertex* v = vertices)
        {
            ulong* w = stackalloc ulong[12] { 0, 0, (ulong)v, (ulong)vertices.Length, (ulong)start, 0, 0, 0,
                (ulong)compute, bounds.HasValue ? (ulong)&box : 0, 0, 0 };
            Change(60025, w, 12);
        }
    }
}
