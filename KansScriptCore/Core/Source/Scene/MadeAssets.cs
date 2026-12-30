using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Threading.Tasks;

namespace Kans;

public enum AssetLifetime { Scene, Game }
public enum PixelFormat { SRGB, RGBA8, R8, RGBA32Float }
public enum TextureFilter { Linear, Nearest }
public enum TextureWrap { Repeat, Clamp, Mirror }

/// <summary>Copies of the asset handle refer to the same resource. Release invalidates them all.</summary>
public abstract class RuntimeAsset : IDisposable
{
    public string Name { get; }
    private static readonly System.Collections.Concurrent.ConcurrentQueue<AssetHandle> forgotten = new();
    private AssetHandle handle;

    private static readonly System.Collections.Generic.List<AssetHandle> candidates = new();
    private static readonly System.Collections.Generic.HashSet<AssetHandle> fields = new();
    [ThreadStatic] private static bool tracing;
    internal static void Mark(AssetHandle id) { if (tracing) fields.Add(id); }
    public AssetHandle Handle
    {
        get
        {
            if (!handle.IsValid) throw new ObjectDisposedException(Name);
            return handle;
        }
    }

    ~RuntimeAsset()
    {
        if (handle.IsValid) forgotten.Enqueue(handle);
    }

    internal static unsafe void CollectForgotten()
    {
        while (forgotten.TryDequeue(out var id)) candidates.Add(id);
        if (candidates.Count == 0) return;
        fields.Clear();
        tracing = true;
        try { Interop.Host.TraceAssetFields(); }
        finally { tracing = false; }
        var handles = CollectionsMarshal.AsSpan(candidates);
        int count = 0;
        for (int i = 0; i < handles.Length; ++i)
            if (!fields.Contains(handles[i]))
            {
                var tmp = handles[count];
                handles[count++] = handles[i];
                handles[i] = tmp;
            }
        if (count == 0) return;
        fixed (AssetHandle* data = handles)
            Scene.Call(SceneOp.Render, 0, 60029, data, count * 2);
        candidates.RemoveAll(static id => !id.IsValid);
    }

    private protected unsafe RuntimeAsset(string name, ulong* words, string creator)
    {
        Name = name;
        handle = new(words[0], words[1]);
        Scene.Text(SceneOp.Render, creator, 0, 60017, words, 2);
    }

    private protected unsafe void Change(ulong op, ulong* words, int count, string? key = null)
    {
        words[0] = handle.Source;
        words[1] = handle.Local;
        ulong result = key == null ? Scene.Call(SceneOp.Render, 0, op, words, count) :
            Scene.Text(SceneOp.Render, key, 0, op, words, count);
        if (result == 0)
        {
            if (!handle.IsValid || Scene.Call(SceneOp.Render, 0, 60018, words, 2) == 0)
                throw new ObjectDisposedException(Name);
            throw new ArgumentException($"Invalid data for '{Name}' ({key ?? "update"}). Check the range and format.");
        }
    }

    public unsafe void Release()
    {
        if (!handle.IsValid) return;
        var id = handle;
        Scene.Call(SceneOp.Render, 0, 60011, &id, 2);
        handle = default;
        GC.SuppressFinalize(this);
    }

    public void Dispose() => Release();
}

/// <example>
/// private RuntimeTexture? image;
/// private RuntimeSprite? icon;
/// protected override void Awake()
/// {
///     image = RuntimeTexture.Create("Score", 16, 16);
///     image.SetPixels(0, 0, 1, 1, new byte[] { 255, 0, 0, 255 });
///     icon = image.Sprite("Digit", 0, 0, 16, 16);
///     Entity.AddComponent&lt;SpriteRenderer&gt;().Sprite = icon;
/// }
/// protected override void OnDestroy() { icon?.Release(); image?.Release(); }
/// </example>
public sealed class RuntimeTexture : RuntimeAsset
{
    public int Width { get; }
    public int Height { get; }
    public TextureAsset Texture => new(Handle);
    public static implicit operator TextureAsset(RuntimeTexture image) => image.Texture;

    private unsafe RuntimeTexture(string name, ulong* w, string creator) : base(name, w, creator)
    {
        Width = (int)w[2];
        Height = (int)w[3];
    }

    public static unsafe RuntimeTexture Create(string name, int width, int height, PixelFormat format = PixelFormat.SRGB,
        bool mips = false, TextureFilter filter = TextureFilter.Linear, TextureWrap wrap = TextureWrap.Repeat,
        AssetLifetime lifetime = AssetLifetime.Scene, [CallerMemberName] string creator = "")
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(name);
        ulong* w = stackalloc ulong[11] { 0, 0, (ulong)width, (ulong)height, (ulong)format, mips ? 1UL : 0,
            (ulong)filter, (ulong)wrap, (ulong)lifetime, 0, 0 };
        if (Scene.Text(SceneOp.Render, name, 0, 60013, w, 11) == 0)
            throw new ArgumentException($"Cannot make '{name}'. Use 1–16384 pixels per side and under 512 MiB including mips.");
        return new(name, w, creator);
    }

    public static unsafe RuntimeTexture CopyRegion(string name, TextureAsset source, int x, int y, int width, int height,
        AssetLifetime lifetime = AssetLifetime.Scene, [CallerMemberName] string creator = "")
    {
        ulong* w = stackalloc ulong[8] { source.Handle.Source, source.Handle.Local, (ulong)x, (ulong)y,
            (ulong)width, (ulong)height, (ulong)lifetime, 0 };
        if (Scene.Text(SceneOp.Render, name, 0, 60027, w, 8) == 0)
            throw new ArgumentException($"Cannot copy '{name}'. Enable Readable, load the texture and check its bounds.");
        return new(name, w, creator);
    }

    public static RuntimeTexture FromColours(string name, int width, int height, ReadOnlySpan<Vector4> colours,
        AssetLifetime lifetime = AssetLifetime.Scene, bool mips = false, TextureFilter filter = TextureFilter.Linear,
        TextureWrap wrap = TextureWrap.Repeat, [CallerMemberName] string creator = "")
    {
        if (colours.Length != (long)width * height) throw new ArgumentException(name);
        var image = Create(name, width, height, PixelFormat.RGBA32Float, mips, filter, wrap, lifetime, creator);
        try { image.SetPixels(MemoryMarshal.AsBytes(colours)); }
        catch { image.Release(); throw; }
        return image;
    }

    private static unsafe RuntimeTexture? DecodeStep(string name, ReadOnlySpan<byte> bytes, bool asyncDecode,
        bool mips, AssetLifetime lifetime, TextureFilter filter, TextureWrap wrap, string creator, ref ulong ticket)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(name);
        fixed (byte* data = bytes)
        {
            ulong* w = stackalloc ulong[11] { ticket, 0, (ulong)data, (ulong)bytes.Length, asyncDecode ? 1UL : 0,
                mips ? 1UL : 0, (ulong)filter, (ulong)wrap, (ulong)lifetime, 0, 0 };
            ulong result = Scene.Text(SceneOp.Render, name, 0, ticket == 0 ? 60014UL : 60015UL, w, 11);
            if (result == 0) throw new ArgumentException($"Cannot decode picture '{name}'. Check the image bytes.");
            ticket = w[0];
            return result == 2 ? null : new RuntimeTexture(name, w, creator);
        }
    }

    public static RuntimeTexture Decode(string name, ReadOnlySpan<byte> bytes, bool mips = false,
        AssetLifetime lifetime = AssetLifetime.Scene, TextureFilter filter = TextureFilter.Linear,
        TextureWrap wrap = TextureWrap.Repeat, [CallerMemberName] string creator = "")
    {
        ulong ticket = 0;
        return DecodeStep(name, bytes, false, mips, lifetime, filter, wrap, creator, ref ticket)!;
    }

    public static async Task<RuntimeTexture> DecodeAsync(string name, byte[] bytes, bool mips = false,
        AssetLifetime lifetime = AssetLifetime.Scene, TextureFilter filter = TextureFilter.Linear,
        TextureWrap wrap = TextureWrap.Repeat, [CallerMemberName] string creator = "")
    {
        ulong ticket = 0;
        while (true)
        {
            var image = DecodeStep(name, bytes, true, mips, lifetime, filter, wrap, creator, ref ticket);
            if (image != null) return image;
            try { await Wait.NextFrame(); }
            catch (OperationCanceledException)
            {
                Abandon(ticket);
                throw;
            }
        }
    }

    private static unsafe void Abandon(ulong ticket)
    {
        ulong* w = stackalloc ulong[2] { ticket, 0 };
        Scene.Call(SceneOp.Render, 0, 60019, w, 2);
    }

    public void SetPixels(ReadOnlySpan<byte> bytes) => SetPixels(0, 0, Width, Height, bytes);

    public unsafe void SetPixels(int x, int y, int width, int height, ReadOnlySpan<byte> bytes)
    {
        fixed (byte* data = bytes)
        {
            ulong* w = stackalloc ulong[8] { 0, 0, (ulong)x, (ulong)y, (ulong)width, (ulong)height,
                (ulong)data, (ulong)bytes.Length };
            Change(60012, w, 8);
        }
    }

    public unsafe RuntimeSprite Sprite(string name, int x, int y, int width, int height, float pixelsPerUnit = 100,
        Vector2? pivot = null, Vector4 border = default, AssetLifetime lifetime = AssetLifetime.Scene,
        [CallerMemberName] string creator = "")
    {
        return Sprite(name, x, y, width, height, default, default, default, pixelsPerUnit, pivot, border, lifetime, creator);
    }

    public unsafe RuntimeSprite Sprite(string name, int x, int y, int width, int height,
        TextureAsset normal, TextureAsset mask, TextureAsset emission, float pixelsPerUnit = 100,
        Vector2? pivot = null, Vector4 border = default, AssetLifetime lifetime = AssetLifetime.Scene,
        [CallerMemberName] string creator = "")
    {
        var p = pivot ?? new Vector2(.5f, .5f);
        float* values = stackalloc float[7] { p.X, p.Y, pixelsPerUnit, border.X, border.Y, border.Z, border.W };
        ulong* w = stackalloc ulong[14] { 0, 0, (ulong)x, (ulong)y, (ulong)width, (ulong)height,
            (ulong)values, (ulong)lifetime, normal.Handle.Source, normal.Handle.Local, mask.Handle.Source,
            mask.Handle.Local, emission.Handle.Source, emission.Handle.Local };
        Change(60016, w, normal.Handle.IsValid || mask.Handle.IsValid || emission.Handle.IsValid ? 14 : 10, name);
        return new(name, w, creator);
    }
}

public sealed unsafe class RuntimeSpriteAnimation : RuntimeAsset
{
    private RuntimeSpriteAnimation(string name, ulong* w, string creator) : base(name, w, creator) {}
    public static implicit operator SpriteAnimationAsset(RuntimeSpriteAnimation value) => new(value.Handle);

    public static RuntimeSpriteAnimation Create(string name, ReadOnlySpan<SpriteAsset> frames, double rate = 12,
        AssetLifetime lifetime = AssetLifetime.Scene, [CallerMemberName] string creator = "")
    {
        fixed (SpriteAsset* data = frames)
        {
            ulong* w = stackalloc ulong[6] { 0, 0, (ulong)data, (ulong)frames.Length,
                BitConverter.DoubleToUInt64Bits(rate), (ulong)lifetime };
            if (Scene.Text(SceneOp.Render, name, 0, 60026, w, 6) == 0)
                throw new ArgumentException($"Cannot make '{name}'. Supply loaded frames and a positive rate.");
            return new(name, w, creator);
        }
    }
}

public sealed class RuntimeSprite : RuntimeAsset
{
    internal unsafe RuntimeSprite(string name, ulong* w, string creator) : base(name, w, creator) {}
    public SpriteAsset Sprite => new(Handle);
    public static implicit operator SpriteAsset(RuntimeSprite value) => value.Sprite;
}
