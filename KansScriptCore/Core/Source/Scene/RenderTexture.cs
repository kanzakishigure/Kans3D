using System;
using System.Threading.Tasks;

namespace Kans;

public enum CameraClear { Sky, Colour, Depth, Nothing }
public enum RenderTextureFormat { RGBA8SRGB, RGBA16F }

public static class RenderLayers
{
    public static unsafe uint Named(string name)
    {
        uint bit = (uint)Scene.Text(SceneOp.Render, name, arg: 60000);
        return bit != 0 ? bit : throw new ArgumentException($"Unknown render layer '{name}'.", nameof(name));
    }

    public static uint Mask(params string[] names)
    {
        uint result = 0;
        foreach (string name in names) result |= Named(name);
        return result;
    }

    public static bool Contains(uint mask, string name) => (mask & Named(name)) != 0;
}

/// <example>
/// using var portrait = new RenderTexture(512, 512, RenderTextureFormat.RGBA8SRGB, "Portrait");
/// camera.Output = portrait;
/// camera.Render(RenderLayers.Mask("Default"));
/// byte[] rgba = await portrait.ReadPixelsAsync();
/// </example>
public sealed class RenderTexture : IDisposable
{
    public TextureAsset Texture { get; private set; }
    public string Name { get; }
    public RenderTextureFormat Format { get; }
    public static implicit operator TextureAsset(RenderTexture value) => value.Texture;

    public RenderTexture(int width, int height, RenderTextureFormat format, string name)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(name);
        Name = name;
        Format = format;
        Allocate(width, height, true);
    }

    /// <summary>Returns a scene-owned material copy with this picture in an existing texture slot.</summary>
    public unsafe MaterialAsset ApplyTo(MaterialAsset material, int textureSlot = 0)
    {
        ObjectDisposedException.ThrowIf(!Texture.Handle.IsValid, this);
        ulong* args = stackalloc ulong[5] { material.Handle.Source, material.Handle.Local,
            Texture.Handle.Source, Texture.Handle.Local, (ulong)textureSlot };
        if (Scene.Call(SceneOp.Render, 0, 60007, args, 5) == 0)
            throw new InvalidOperationException($"Cannot apply '{Name}'. Check the loaded material and texture slot.");
        return new MaterialAsset(new AssetHandle(args[0], args[1]));
    }

    public void Resize(int width, int height) => Allocate(width, height, false);

    private unsafe void Allocate(int width, int height, bool create)
    {
        if (!create) ObjectDisposedException.ThrowIf(!Texture.Handle.IsValid, this);
        ulong* args = stackalloc ulong[5] { Texture.Handle.Source, Texture.Handle.Local, (ulong)width, (ulong)height, (ulong)Format };
        if (Scene.Text(SceneOp.Render, Name, 0, create ? 60001ul : 60002ul, args, 5) == 0)
            throw new InvalidOperationException($"Cannot allocate '{Name}' ({width} x {height}).");
        Texture = new(new(args[0], args[1]));
    }

    public unsafe void Dispose()
    {
        if (!Texture.Handle.IsValid) return;
        var handle = Texture.Handle;
        Scene.Call(SceneOp.Render, 0, 60003, &handle, 2);
        Texture = default;
    }
    public void Release() => Dispose();

    private static unsafe ulong Read(ulong op, ulong[] args, byte[]? bytes = null)
    {
        fixed (byte* destination = bytes)
        fixed (ulong* data = args)
        {
            args[2] = (ulong)destination;
            return Scene.Call(SceneOp.Render, 0, op, data, args.Length);
        }
    }

    /// <summary>Rows run from the top. Each pixel is four bytes or four half floats in RGBA order.</summary>
    public async Task<byte[]> ReadPixelsAsync()
    {
        ObjectDisposedException.ThrowIf(!Texture.Handle.IsValid, this);
        ulong[] args = { Texture.Handle.Source, Texture.Handle.Local, 0 };
        if (Read(60005, args) == 0) throw new InvalidOperationException($"Cannot read '{Name}'.");
        byte[] bytes = new byte[checked((int)args[1])];
        while (true)
        {
            ulong status = Read(60006, args, bytes);
            if (status == 2) return bytes;
            if (status == 0) throw new InvalidOperationException($"'{Name}' was released or resized.");
            await Wait.NextFrame();
        }
    }
}
