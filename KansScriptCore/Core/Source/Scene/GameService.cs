using System;
using System.Threading;

namespace Kans;

/// <summary>One instance per Play session. Starts before the first scene's scripts and ends after them.</summary>
public abstract class GameService
{
    internal PlayContext Lifetime = null!;
    public CancellationToken DestroyToken => Lifetime.Token;
    public TimerHandle After(double seconds, Action action, bool unscaled = false)
        => Timer.Start(seconds, action, unscaled, Lifetime, false);
    public TimerHandle Every(double seconds, Action action, bool unscaled = false)
        => Timer.Start(seconds, action, unscaled, Lifetime, true);
    protected virtual void Awake() {}
    protected virtual void Start() {}
    protected virtual void Update() {}
    protected virtual void LateUpdate() {}
    protected virtual void FixedUpdate() {}
    protected virtual void OnDestroy() {}
    protected virtual void SceneLoaded(SceneInfo scene) {}

    internal enum Phase { Awake, Start, Update, LateUpdate, FixedUpdate, Destroy, Loaded }
    internal void Invoke(Phase phase)
    {
        switch (phase)
        {
            case Phase.Awake: Awake(); break;
            case Phase.Start: Start(); break;
            case Phase.Update: Update(); break;
            case Phase.LateUpdate: LateUpdate(); break;
            case Phase.FixedUpdate: FixedUpdate(); break;
            case Phase.Destroy: OnDestroy(); break;
            case Phase.Loaded: SceneLoaded(SceneManager.Current); break;
        }
    }
}

public static class Services
{
    public static T Get<T>() where T : GameService => Interop.Host.Service<T>();
}
