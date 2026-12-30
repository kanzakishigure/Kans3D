using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using Kans.Interop;
namespace Kans;

public readonly record struct SpriteAnimationAsset(AssetHandle Handle) : IAssetReference;
public sealed record SpriteFrameEvent(string Animation, int Frame, string Name, double? Number, string Text);

public sealed unsafe class SpriteAnimator : Component
{
    public SpriteAnimationAsset Asset { get => RenderAccess.Read<SpriteAnimationAsset>(this, 1); set => RenderAccess.Write(this, 1, value); }
    public float Speed { get => RenderAccess.Read<float>(this, 2); set => RenderAccess.Write(this, 2, value); }
    public bool Manual { get => RenderAccess.Read<bool>(this, 3); set => RenderAccess.Write(this, 3, value); }
    public bool IsReady => RenderAccess.Read<bool>(this, 4);
    public AssetPreload Preload() => Assets.Preload(new[] { Asset });
    public void Play(string name, bool restart = true)
    {
        fixed (byte* bytes = Encoding.UTF8.GetBytes(name + "\0"))
            RenderAccess.Write(this, restart ? 5u : 6u, (nint)bytes);
    }
    // A category can span several libraries. A miss leaves the current frame alone.
    internal bool TryPlay(string name)
    {
        fixed (byte* bytes = Encoding.UTF8.GetBytes(name + "\0"))
        {
            nint address = (nint)bytes;
            return Scene.Call(SceneOp.Render, Entity.ID, ((ulong)NativeID << 32) | 5u, &address, ~0) != 0;
        }
    }
    public void Stop() => RenderAccess.Write(this, 7, true);
    public void Pause() => RenderAccess.Write(this, 8, true);
    public void Step(double seconds) => RenderAccess.Write(this, 9, seconds);
    public int Frame
    {
        get => RenderAccess.Read<int>(this, 10);
        set
        {
            if (value < 0) throw new ArgumentOutOfRangeException(nameof(value));
            RenderAccess.Write(this, 10, value);
        }
    }
    public double Time => RenderAccess.Read<double>(this, 11);
    public bool IsFinished => RenderAccess.Read<bool>(this, 12);
    private string NameAt(uint field, int index = 0) => Marshal.PtrToStringUTF8(RenderAccess.Read<nint>(this, field, index: index)) ?? "";
    public string CurrentAnimation => NameAt(13);
    public (string Name, double Length)[] Animations
    {
        get
        {
            var clips = new (string, double)[RenderAccess.Read<int>(this, 14)];
            for (int i = 0; i < clips.Length; ++i) clips[i] = (NameAt(15, i), RenderAccess.Read<double>(this, 16, index: i));
            return clips;
        }
    }
    public Wait.Awaitable WaitUntilFinished() => Wait.Until(() => IsFinished);
    private sealed record Handler(ulong Id, ulong Owner, bool End, Action<SpriteFrameEvent> Callback);
    private static readonly Subscriptions<Handler> handlers = new();
    internal static void ResetHandlers() => handlers.Clear();
    private void Subscribe(bool end, Action<SpriteFrameEvent> callback)
    {
        Scheduler.RequireMainThread();
        foreach (Action<SpriteFrameEvent> part in callback.GetInvocationList()) handlers.Add(new(Entity.ID, UI.Owner, end, part));
    }
    private void Remove(bool end, Action<SpriteFrameEvent> callback)
    {
        Scheduler.RequireMainThread();
        handlers.Remove(callback, h => h.Id == Entity.ID && h.End == end, h => h.Callback);
    }
    public event Action<SpriteFrameEvent> Event { add => Subscribe(false, value); remove => Remove(false, value); }
    public event Action<SpriteFrameEvent> Finished { add => Subscribe(true, value); remove => Remove(true, value); }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    internal static void Dispatch(ulong id, byte* animation, int frame, byte* name, double number, byte* text)
    {
        try
        {
            if (!UI.Playing || handlers.Count == 0) return;
            var e = new SpriteFrameEvent(Marshal.PtrToStringUTF8((nint)animation)!, frame,
                Marshal.PtrToStringUTF8((nint)name) ?? "", double.IsNaN(number) ? null : number,
                Marshal.PtrToStringUTF8((nint)text) ?? "");
            foreach (var node in handlers.Snapshot())
            {
                var h = node.Value;
                if (node.List == null || h.Id != id || h.End != (name == null)) continue;
                using var scope = new UI.ScriptScope(h.Owner);
                try { h.Callback(e); }
                catch (Exception ex) { Log.Error($"Sprite animation handler on {id}: {ex}"); }
            }
        }
        catch (Exception ex) { Log.Error($"Sprite animation on {id}: {ex}"); }
    }
}