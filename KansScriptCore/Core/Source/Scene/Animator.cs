using System;
using System.Collections.Generic;
using System.Text;
using Kans.Interop;

namespace Kans
{
    public readonly record struct ActionHandle(string ID);
    public enum AnimationEventKind { Clip, Action, ActionStarted, SectionChanged, ActionBlendingOut, ActionEnded }
    public sealed record AnimationEvent(ulong EntityID, AnimationEventKind Kind, string Name, string Payload,
        string Slot, string Section, string Action, string Clip, double Time, bool Interrupted);

    public class Animator : Component
    {
        public SettingsList<AnimatorLayerView> Layers => new(this, 61, static (o, i) => new(o, i));
        public SettingsList<AnimatorInitialParameterView> InitialParameters => new(this, 80, static (o, i) => new(o, i));
        public SettingsList<AnimatorRetargetView> Retargets => new(this, 100, static (o, i) => new(o, i));

        public void SetFloat(string name, float value) => SettingText.Send(this, 66, name, weight: value);
        public void SetBool(string name, bool value) => SettingText.Send(this, 67, name, weight: value ? 1 : 0);
        public void SetTrigger(string name) => SettingText.Send(this, 68, name);
        public void ResetTrigger(string name) => SettingText.Send(this, 69, name);
        public double GetParameter(string name) => SettingText.Number(this, 70, name);
        public void SetInt(string name, int value) => SettingText.Number(this, 71, name, value);
        public void SetShapeKeyWeight(string name, float weight) => SettingText.Send(this, 72, name, weight: weight);
        public void AddShapeKeyWeight(string name, float weight) => SettingText.Send(this, 73, name, weight: weight);
        public void ClearShapeKeyOverride(string name) => SettingText.Send(this, 74, name);
        /// <summary>Changing the skeleton discards the current animation player and state.</summary>
        public SkeletonAsset Skeleton { get => RenderAccess.Read<SkeletonAsset>(this, 1); set => RenderAccess.Write(this, 1, value); }
        /// <summary>Changing the controller discards the current animation player and state.</summary>
        public AnimationControllerAsset Controller { get => RenderAccess.Read<AnimationControllerAsset>(this, 2); set => RenderAccess.Write(this, 2, value); }
        public bool ApplyRootMotion { get => RenderAccess.Read<bool>(this, 3); set => RenderAccess.Write(this, 3, value); }
        public double Speed { get => RenderAccess.Read<double>(this, 4); set => RenderAccess.Write(this, 4, value); }
        public AnimatorClockSource ClockSource { get => RenderAccess.Read<AnimatorClockSource>(this, 5); set => RenderAccess.Write(this, 5, value); }
        public Entity? ClockEntity { get => Scene.Resolve(RenderAccess.Read<ulong>(this, 6)); set => RenderAccess.Write(this, 6, value?.ID ?? 0); }
        /// <summary>Changing the profile discards the current animation player and state.</summary>
        public RetargetProfileAsset RetargetProfile { get => RenderAccess.Read<RetargetProfileAsset>(this, 7); set => RenderAccess.Write(this, 7, value); }
        public unsafe bool Enabled
        {
            get => Scene.Call(SceneOp.AnimatorEnabled, Entity.ID) != 0;
            set => Scene.Call(SceneOp.AnimatorEnabled, Entity.ID, value ? 2UL : 1UL);
        }
        private unsafe bool Call(int operation, string? asset = null, string? slot = null,
            string? from = null, string? to = null, float blendIn = 0, float blendOut = 0, float speed = 1)
        {
            static byte[]? Utf8(string? value)
            {
                if (value == null) return null;
                if (value.Contains('\0')) throw new ArgumentException("Animation names cannot contain NUL.");
                return Encoding.UTF8.GetBytes(value + "\0");
            }
            fixed (byte* a = Utf8(asset), s = Utf8(slot), f = Utf8(from), t = Utf8(to))
                return InternalCalls.Api.AnimationCommand(Entity.ID, operation, a, s, f, t, blendIn, blendOut, speed) > 0;
        }
        public bool PlayAction(ActionHandle action, string? slot = null, float speed = 1) => PlayAction(action.ID, slot, speed);
        public bool PlayAction(ActionAsset action, string? slot = null, float speed = 1) =>
            PlayAction(action.Handle.ToString(), slot, speed);
        public bool PlayClip(string slot, AnimationClipAsset clip, float blendIn = .2f, float blendOut = .2f, float speed = 1) =>
            PlayClip(slot, clip.Handle.ToString(), blendIn, blendOut, speed);
        public bool PlayAction(string action, string? slot = null, float speed = 1) => Call(0, action, slot, speed: speed);
        public bool PlayClip(string slot, string clip, float blendIn = .2f, float blendOut = .2f, float speed = 1) =>
            Call(1, clip, slot, blendIn: blendIn, blendOut: blendOut, speed: speed);
        public bool StopAction(string slot, float blendOut = .2f) => Call(2, slot: slot, blendOut: blendOut);
        public bool JumpToSection(string slot, string name) => Call(3, slot: slot, from: name);
        public bool IsActionPlaying(string slot) => Call(4, slot: slot);
        public bool SetNextSection(string slot, string from, string to) => Call(5, slot: slot, from: from, to: to);
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task<AnimationEvent> EventAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen<AnimationEvent>(h => Event += h, h => Event -= h, token);
        public event System.Action<AnimationEvent> Event
        {
            add => AnimationEvents.Subscribe(Entity.ID, false, value);
            remove => AnimationEvents.Unsubscribe(Entity.ID, false, value);
        }
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task<AnimationEvent> ActionEndedAsync(string? action = null, System.Threading.CancellationToken token = default)
            => NextEvent.Listen<AnimationEvent>(h => ActionEnded += h, h => ActionEnded -= h, token, e => action == null || e.Action == action);
        public event System.Action<AnimationEvent> ActionEnded
        {
            add => AnimationEvents.Subscribe(Entity.ID, true, value);
            remove => AnimationEvents.Unsubscribe(Entity.ID, true, value);
        }
    }
    internal static unsafe class AnimationEvents
    {
        private sealed class Subscription
        {
            internal readonly ulong Entity, Owner;
            internal readonly bool EndOnly;
            internal readonly System.Action<AnimationEvent> Handler;
            internal Subscription(ulong entity, ulong owner, bool endOnly, System.Action<AnimationEvent> handler)
            { Entity = entity; Owner = owner; EndOnly = endOnly; Handler = handler; }
        }
        private static readonly Subscriptions<Subscription> s_Subscriptions = new();
        internal static void Reset() => s_Subscriptions.Clear();
        internal static void Subscribe(ulong entity, bool endOnly, System.Action<AnimationEvent> handler)
        {
            Scheduler.RequireMainThread();
            foreach (System.Action<AnimationEvent> callback in handler.GetInvocationList())
                s_Subscriptions.Add(new(entity, UI.Owner, endOnly, callback));
        }
        internal static void Unsubscribe(ulong entity, bool endOnly, System.Action<AnimationEvent> handler)
        {
            Scheduler.RequireMainThread();
            s_Subscriptions.Remove(handler, s => s.Entity == entity && s.EndOnly == endOnly, s => s.Handler);
        }
        private static string Read(int index, int field, ref AnimationEventData data)
        {
            fixed (AnimationEventData* d = &data)
            {
                int size = InternalCalls.Api.ReadAnimationEvent(index, d, field, null, 0);
                if (size <= 0) throw new InvalidOperationException("Animation event is unavailable.");
                byte[] text = new byte[size];
                fixed (byte* p = text) InternalCalls.Api.ReadAnimationEvent(index, d, field, p, size);
                return Encoding.UTF8.GetString(text, 0, size - 1);
            }
        }
        internal static void Drain()
        {
            if (!UI.Playing || s_Subscriptions.Count == 0) return;
            var subscriptions = s_Subscriptions.Snapshot();
            AnimationEventData data = default;
            for (int index = 0; InternalCalls.Api.ReadAnimationEvent(index, &data, 0, null, 0) > 0; ++index)
            {
                var e = new AnimationEvent(data.Entity, (AnimationEventKind)data.Kind, Read(index, 0, ref data),
                    Read(index, 1, ref data), Read(index, 2, ref data), Read(index, 3, ref data), Read(index, 4, ref data),
                    Read(index, 5, ref data), data.Time, data.Interrupted != 0);
                foreach (var node in subscriptions)
                {
                    var s = node.Value;
                    if (!UI.Playing) return;
                    if (s.Entity != e.EntityID || (s.EndOnly && e.Kind != AnimationEventKind.ActionEnded) ||
                        node.List == null) continue;
                    using var scope = new UI.ScriptScope(s.Owner);
                    try { s.Handler(e); }
                    catch (OperationCanceledException) { }
                    catch (Exception ex) { Log.Error($"Animation handler exception entity={e.EntityID}: {ex}"); }
                }
            }
        }
    }
}
