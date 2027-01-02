using System;
using System.Text;
using System.Threading;

namespace Kans;

public readonly record struct SceneInfo(string Path, string Name);

/// <summary>Await this operation to finish switching scenes. Cancellation and load errors propagate to the awaiter.</summary>
public sealed unsafe class SceneLoad
{
    internal readonly ulong Ticket;
    internal SceneLoad(ulong ticket) => Ticket = ticket;
    public float Progress { get; internal set; }
    /// <summary>True when loading reaches 100 percent. Activation can still be pending.</summary>
    public bool IsReady => Progress == 1;
    public bool IsDone { get; internal set; }
    public bool IsCancelled { get; internal set; }
    public string? Error { get; internal set; }
    internal bool Switching;
    /// <summary>Allows the scene to switch when ready. Call on the play thread.</summary>
    public void Activate()
    {
        Scheduler.RequireMainThread();
        if (!IsDone && !Switching) Scene.Call(SceneOp.LoadControl, arg: Ticket, size: 1);
    }
    /// <summary>Cancels a pending request. Once switching starts, cancellation has no effect.</summary>
    public void Cancel()
    {
        Scheduler.RequireMainThread();
        if (IsDone || Switching) return;
        Scene.Call(SceneOp.LoadControl, arg: Ticket);
        IsCancelled = IsDone = true;
    }

    private bool Completed()
    {
        if (IsCancelled) throw new OperationCanceledException();
        if (Error != null) throw new InvalidOperationException(Error);
        return IsDone;
    }
    public Wait.Awaitable WaitUntilReady() => Wait.Until(() => Completed() || IsReady);
    public Wait.Awaitable GetAwaiter() => Wait.Until(Completed).GetAwaiter();
}

public static class SceneManager
{
    private static ulong sequence;
    internal static SceneLoad? Pending, Switching;
    internal static readonly Signal<SceneInfo> Loaded = new(), Unloading = new();
    public static SceneInfo Current { get; internal set; } = new("", "");
    public static event Action<SceneInfo> SceneLoaded { add => Loaded.Add(value); remove => Loaded.Remove(value); }
    public static event Action<SceneInfo> SceneUnloading { add => Unloading.Add(value); remove => Unloading.Remove(value); }

    /// <summary>Loads synchronously at the end of this frame. Paths are relative to the project.</summary>
    public static unsafe bool Load(string path)
    {
        if (string.IsNullOrEmpty(path) || path.Contains('\0')) return false;
        var bytes = Encoding.UTF8.GetBytes(path + "\0");
        fixed (byte* text = bytes)
            if (InternalCalls.Api.LoadScene(text) <= 0) return false;
        Pending?.Cancel();
        Pending = null;
        return true;
    }

    /// <summary>With automatic activation disabled, await WaitUntilReady() then call Activate().</summary>
    public static unsafe SceneLoad LoadAsync(string path, bool activateWhenReady = true)
    {
        Scheduler.RequireMainThread();
        var load = new SceneLoad(++sequence);
        if (string.IsNullOrEmpty(path) || path.Contains('\0') || Encoding.UTF8.GetByteCount(path) > 16383 ||
            Scene.Text(SceneOp.LoadAsync, path, arg: load.Ticket, capacity: activateWhenReady ? 1 : 0) == 0)
        {
            load.Error = $"Cannot load '{path}'. Expected a project-relative .kans path during Play.";
            load.IsDone = true;
            Log.Error(load.Error);
            return load;
        }
        Pending?.Cancel();
        return Pending = load;
    }

    internal static void Reset(bool reload)
    {
        Loaded.Clear();
        Unloading.Clear();
        if (reload) return;
        Pending?.Cancel();
        Pending = null;
        Switching = null;
        Current = new("", "");
    }
}
