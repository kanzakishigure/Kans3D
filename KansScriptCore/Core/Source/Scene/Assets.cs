using System;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using System.Threading.Tasks;

namespace Kans;

public static class Assets
{
    private static class Kind<T> where T : unmanaged, IAssetReference
    {
        // Mirrors AssetType. All script asset references wrap one AssetHandle.
        internal static readonly ulong Value = typeof(T).Name switch
        {
            nameof(SceneAsset) => 1,
            nameof(TextureAsset) => 2,
            nameof(MaterialAsset) => 3,
            nameof(StaticMeshAsset) => 4,
            nameof(MeshAsset) => 5,
            nameof(MeshSourceAsset) => 6,
            nameof(EnvMapAsset) => 7,
            nameof(ModelAsset) => 8,
            nameof(ShaderAsset) => 9,
            nameof(SkeletonAsset) => 10,
            nameof(AnimationClipAsset) => 11,
            nameof(AnimationControllerAsset) => 12,
            nameof(AudioClipAsset) => 13,
            nameof(FontAsset) => 14,
            nameof(UIAsset) => 15,
            nameof(ExpressionAsset) => 16,
            nameof(ActionAsset) => 17,
            nameof(TimelineAsset) => 18,
            nameof(PhysicsMaterialAsset) => 19,
            nameof(ClothAsset) => 20,
            nameof(RagdollAsset) => 21,
            nameof(VfxSystemAsset) => 22,
            nameof(VfxEmitterAsset) => 23,
            nameof(VfxModuleAsset) => 24,
            nameof(VectorFieldAsset) => 25,
            nameof(MaterialParameterCollectionAsset) => 26,
            nameof(AudioBusLayoutAsset) => 27,
            nameof(VideoClipAsset) => 28,
            nameof(AudioEventAsset) => 29,
            nameof(AudioAttenuationAsset) => 30,
            nameof(AudioHRTFAsset) => 31,
            nameof(MusicSetAsset) => 32,
            nameof(VolumeProfileAsset) => 33,
            nameof(RetargetProfileAsset) => 34,
            nameof(GeometryCacheAsset) => 35,
            nameof(UIStyle) => 36,
            nameof(StringTableAsset) => 37,
            nameof(PrefabAsset) => 38,
            nameof(SpriteAsset) => 39,
            nameof(SpriteAnimationAsset) => 40,
            nameof(TileSetAsset) => 41,
            _ => 0
        };
    }

    public static unsafe T Find<T>(string path) where T : unmanaged, IAssetReference
    {
        AssetHandle handle = default;
        Scene.Text(SceneOp.AssetFind, path, Kind<T>.Value, 0, (ulong*)&handle, 1);
        return sizeof(T) == sizeof(AssetHandle) ? Unsafe.As<AssetHandle, T>(ref handle) : default;
    }

    public static unsafe void FindAll<T>(string prefix, List<T> list) where T : unmanaged, IAssetReference
    {
        list.Clear();
        int count = checked((int)Scene.Text(SceneOp.AssetPrefix, prefix, Kind<T>.Value));
        if (count == 0 || sizeof(T) != sizeof(AssetHandle)) return;
        var matches = new T[count];
        fixed (T* output = matches)
            Scene.Text(SceneOp.AssetPrefix, prefix, Kind<T>.Value, 0, (ulong*)output, count);
        list.AddRange(matches);
    }

    public static AssetPreload Preload<T>(IReadOnlyList<T> list) where T : struct, IAssetReference
    {
        var handles = new AssetHandle[list.Count];
        for (int i = 0; i < handles.Length; ++i) handles[i] = list[i].Handle;
        return new AssetPreload(handles);
    }
}

public sealed class AssetPreload
{
    private readonly Task task;
    private readonly List<string> errors = new();
    public IReadOnlyList<string> Errors => errors;
    public float Progress { get; private set; }
    public TaskAwaiter GetAwaiter() => task.GetAwaiter();
    internal AssetPreload(AssetHandle[] handles) => task = Load(handles);

    private unsafe bool Poll(AssetHandle handle)
    {
        ulong state = Scene.Call(SceneOp.AssetPreload, handle.Source, handle.Local);
        if (state == 0) return false;
        if (state == 1) return true;
        var bytes = new byte[checked((int)(state - 2))];
        fixed (byte* data = bytes)
            Scene.Call(SceneOp.AssetPreload, handle.Source, handle.Local, data, bytes.Length);
        var message = bytes.Length == 0 ? "Asset manager unavailable" : System.Text.Encoding.UTF8.GetString(bytes);
        errors.Add($"{handle} {message}");
        return true;
    }

    private async Task Load(AssetHandle[] handles)
    {
        int remaining = handles.Length;
        while (remaining > 0)
        {
            for (int i = remaining - 1; i >= 0; --i)
            {
                if (!Poll(handles[i])) continue;
                handles[i] = handles[--remaining];
            }
            Progress = 1f - (float)remaining / handles.Length;
            if (remaining > 0) await Wait.NextFrame();
        }
        Progress = 1f;
    }
}
