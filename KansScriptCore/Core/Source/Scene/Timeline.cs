using System;
using System.Collections.Generic;
using System.Text;
using Kans.Interop;
namespace Kans
{
    public class TimelinePlayer : Component
    {
        public SettingsList<TimelinePlayerBindingView> Bindings => new(this, 80, static (o, i) => new(o, i));
        /// <summary>Changing the timeline stops playback and discards the current player.</summary>
        public TimelineAsset Timeline { get => RenderAccess.Read<TimelineAsset>(this, 1); set => RenderAccess.Write(this, 1, value); }
        public bool PlayOnStart { get => RenderAccess.Read<bool>(this, 2); set => RenderAccess.Write(this, 2, value); }
        public bool Loop { get => RenderAccess.Read<bool>(this, 3); set => RenderAccess.Write(this, 3, value); }
        public double Speed { get => RenderAccess.Read<double>(this, 4); set => RenderAccess.Write(this, 4, value); }
        public TimelineWrapMode WrapMode { get => RenderAccess.Read<TimelineWrapMode>(this, 5); set => RenderAccess.Write(this, 5, value); }
        public TimelineClockSource ClockSource { get => RenderAccess.Read<TimelineClockSource>(this, 6); set => RenderAccess.Write(this, 6, value); }
        public ulong AudioClockTrack { get => RenderAccess.Read<ulong>(this, 7); set => RenderAccess.Write(this, 7, value); }
        /// <summary>Seconds.</summary>
        public double AudioOffset { get => RenderAccess.Read<double>(this, 8); set => RenderAccess.Write(this, 8, value); }
        private unsafe bool Call(int operation, double time = 0, string? binding = null, ulong target = 0)
        {
            if (binding?.Contains('\0') == true) throw new ArgumentException("Binding name cannot contain NUL.");
            byte[]? text = binding == null ? null : Encoding.UTF8.GetBytes(binding + "\0");
            fixed (byte* p = text) return InternalCalls.Api.TimelineCommand(Entity.ID, operation, p, target, &time) > 0;
        }
        public bool Play() => Call(0);
        public void Pause() => Call(1);
        public void Stop() => Call(2);
        public bool Seek(double time) => Call(3, time);
        public bool SetBinding(string name, Entity entity) => Call(4, binding: name, target: entity.ID);
        public unsafe double Time { get { double t = 0; InternalCalls.Api.TimelineCommand(Entity.ID, 5, null, 0, &t); return t; } }
        public bool IsPlaying => Call(6);
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task FinishedAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen(h => Finished += h, h => Finished -= h, token);
        public event System.Action Finished
        {
            add => TimelineEvents.Add(Entity.ID, value);
            remove => TimelineEvents.Remove(Entity.ID, value);
        }
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task<(string, string)> EventAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Pair(h => Event += h, h => Event -= h, token);
        public event System.Action<string, string> Event
        {
            add => TimelineEvents.Add(Entity.ID, value);
            remove => TimelineEvents.Remove(Entity.ID, value);
        }
    }
    public static class Timeline
    {
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public static System.Threading.Tasks.Task<(string, string)> EventAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Pair(h => Event += h, h => Event -= h, token);
        public static event System.Action<string, string> Event
        {
            add => TimelineEvents.Add(0, value);
            remove => TimelineEvents.Remove(0, value);
        }
    }
    internal static unsafe class TimelineEvents
    {
        private sealed record Subscription(ulong Entity, ulong Owner, Delegate Handler);
        private static readonly Subscriptions<Subscription> s_Subscriptions = new();
        internal static void Reset() => s_Subscriptions.Clear();
        internal static void Add(ulong entity, Delegate handler)
        {
            Scheduler.RequireMainThread();
            foreach (var callback in handler.GetInvocationList()) s_Subscriptions.Add(new(entity, UI.Owner, callback));
        }
        internal static void Remove(ulong entity, Delegate handler)
        {
            Scheduler.RequireMainThread();
            s_Subscriptions.Remove(handler, s => s.Entity == entity && s.Handler.GetType() == handler.GetType(), s => s.Handler);
        }
        private static string Read(int index, int field, ref TimelineEventData data)
        {
            fixed (TimelineEventData* d = &data)
            {
                int count = InternalCalls.Api.ReadTimelineEvent(index, d, field, null, 0);
                if (count <= 0) throw new InvalidOperationException("Timeline event unavailable.");
                byte[] text = new byte[count];
                fixed (byte* p = text) InternalCalls.Api.ReadTimelineEvent(index, d, field, p, count);
                return Encoding.UTF8.GetString(text, 0, count - 1);
            }
        }
        internal static void Drain()
        {
            if (!UI.Playing) return;
            TimelineEventData data = default;
            for (int index = 0; InternalCalls.Api.ReadTimelineEvent(index, &data, 0, null, 0) > 0; ++index)
            {
                if (data.Reserved < 0) continue;
                if (data.Reserved == 1)
                {
                    InternalCalls.Api.ReadTimelineEvent(index, &data, 3, null, 0);
                    continue;
                }
                var name = Read(index, 0, ref data); var payload = Read(index, 1, ref data); var method = Read(index, 2, ref data);
                foreach (var node in s_Subscriptions.Snapshot())
                {
                    var s = node.Value;
                    if (!UI.Playing) return;
                    if ((s.Entity != 0 && s.Entity != data.Player) || node.List == null) continue;
                    using var scope = new UI.ScriptScope(s.Owner);
                    try {
                        if (data.Finished != 0 && s.Handler is System.Action done) done();
                        if (data.Finished == 0 && s.Handler is System.Action<string, string> callback) callback(name, payload);
                    } catch (OperationCanceledException) { }
                    catch (Exception ex) { Log.Error($"Timeline handler exception entity={data.Player}: {ex}"); }
                }
                if (UI.Playing && data.Finished == 0 && data.Target != 0 && method.Length != 0) Host.InvokeTimeline(data.Target, method, payload);
            }
        }
    }
}
