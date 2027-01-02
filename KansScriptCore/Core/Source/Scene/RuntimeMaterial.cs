using System;
using System.Runtime.CompilerServices;

namespace Kans;

/// <summary>Use SetMaterialParameter for one object and a RuntimeMaterial for values shared by several objects.</summary>
/// <example>
/// var fade = RuntimeMaterial.Create(mesh.GetMaterial(0), "Dissolve");
/// mesh.SetMaterial(0, fade);
/// fade.Set("Amount", .25f);
/// </example>
public sealed unsafe class RuntimeMaterial : RuntimeAsset
{
    private RuntimeMaterial(string name, ulong* w, string creator) : base(name, w, creator) {}
    public MaterialAsset Material => new(Handle);
    public static implicit operator MaterialAsset(RuntimeMaterial value) => value.Material;

    public static RuntimeMaterial Create(MaterialAsset parent, string name, AssetLifetime lifetime = AssetLifetime.Scene,
        [CallerMemberName] string creator = "")
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(name);
        ulong* w = stackalloc ulong[3] { parent.Handle.Source, parent.Handle.Local, (ulong)lifetime };
        if (Scene.Text(SceneOp.Render, name, 0, 60020, w, 3) == 0)
            throw new ArgumentException($"Cannot create '{name}'. Load the parent material first.");
        return new(name, w, creator);
    }

    public void Set(string key, float value) => Write(key, &value, 1);
    public void Set(string key, Vector2 value) => Write(key, &value.X, 2);
    public void Set(string key, Vector3 value) => Write(key, &value.X, 3);
    public void Set(string key, Vector4 value) => Write(key, &value.X, 4);
    public void SetSwitch(string key, bool enabled) => Set(key, enabled ? 1f : 0f);

    private void Write(string key, float* data, ulong width)
    {
        ulong* w = stackalloc ulong[5] { 0, 0, (ulong)data, width, 0 };
        Change(60021, w, 5, key);
    }

    public void SetTexture(int slot, TextureAsset value)
    {
        ulong* w = stackalloc ulong[5] { 0, 0, (ulong)slot, value.Handle.Source, value.Handle.Local };
        Change(60022, w, 5);
    }
}
