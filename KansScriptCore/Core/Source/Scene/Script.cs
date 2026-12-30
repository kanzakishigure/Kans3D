using System;
using System.Collections.Generic;

namespace Kans
{
    [AttributeUsage(AttributeTargets.Class, Inherited = false)]
    public sealed class ExecutionOrderAttribute : Attribute
    {
        public ExecutionOrderAttribute(int order) => Order = order;
        public int Order { get; }
    }

    /// <summary>Serialized fields are applied before Awake. During a Play reload the host
    /// saves fields and enabled state, calls OnDisable on active scripts, unloads the old
    /// assembly, recreates instances with their original IDs, restores fields and calls
    /// OnEnable on active enabled scripts. Awake and Start are not repeated.</summary>
    public abstract class Script : Component
    {
        internal PlayContext Lifetime = null!;
        /// <summary>Cancelled on destruction, Play exit or reload. Disabling leaves waits running.</summary>
        public System.Threading.CancellationToken DestroyToken => Lifetime.Token;
        public TimerHandle After(double seconds, Action action, bool unscaled = false) => Timer.After(seconds, action, unscaled, this);
        public TimerHandle Every(double seconds, Action action, bool unscaled = false) => Timer.Every(seconds, action, unscaled, this);
        public Transform Transform => Entity.Transform;
        public string Name { get => Entity.Name; set => Entity.Name = value; }
        /// <summary>Identifies this script slot across a Play reload, including repeated scripts of the same type.</summary>
        public ulong InstanceID { get; internal set; }
        internal bool Requested = true;
        /// <summary>Requests callbacks while the entity is active. Register signals in OnEnable to restore them after a disable.</summary>
        public bool Enabled { get => Requested; set => Interop.Host.Enable(this, value); }
        public bool HasComponent<T>() where T : class => Entity.HasComponent<T>();
        public T? GetComponent<T>() where T : class => Entity.GetComponent<T>();
        public bool TryGetComponent<T>([System.Diagnostics.CodeAnalysis.NotNullWhen(true)] out T? result) where T : class => Entity.TryGetComponent(out result);
        public T AddComponent<T>() where T : Component, new() => Entity.AddComponent<T>();
        public bool RemoveComponent<T>() where T : class => Entity.RemoveComponent<T>();
        public void GetComponents<T>(List<T> results) where T : class => Entity.GetComponents(results);
        public T? GetComponentInChildren<T>() where T : class => Entity.GetComponentInChildren<T>();
        public void GetComponentsInChildren<T>(List<T> results) where T : class => Entity.GetComponentsInChildren(results);
        public T? GetComponentInParent<T>() where T : class => Entity.GetComponentInParent<T>();

        /// <summary>Runs once after field restoration, when the entity first becomes active.</summary>
        protected virtual void Awake() { }
        internal void InvokeAwake() => Awake();
        /// <summary>Runs when this script becomes active. Register signal handlers here to receive events after reactivation.</summary>
        protected virtual void OnEnable() { }
        internal void InvokeOnEnable() => OnEnable();
        /// <summary>Runs once before the first update on an enabled script.</summary>
        protected virtual void Start() { }
        internal void InvokeStart() => Start();
        /// <summary>Runs once per active frame. Use Time.DeltaTime for the scaled frame duration.</summary>
        protected virtual void Update() { }
        internal void InvokeUpdate() => Update();
        /// <summary>Runs after Update and frame wait continuations.</summary>
        protected virtual void LateUpdate() { }
        internal void InvokeLateUpdate() => LateUpdate();
        /// <summary>Runs before each physics step. Time.DeltaTime is the fixed step duration.</summary>
        protected virtual void FixedUpdate() { }
        internal void InvokeFixedUpdate() => FixedUpdate();
        /// <summary>Runs on deactivation. The host removes owned subscriptions after this callback.</summary>
        protected virtual void OnDisable() { }
        internal void InvokeOnDisable() => OnDisable();
        /// <summary>Runs on destruction or Play exit for scripts that reached Awake.</summary>
        protected virtual void OnDestroy() { }
        internal void InvokeOnDestroy() => OnDestroy();
        protected virtual void OnCollisionEnter(Collision collision) { }
        protected virtual void OnCollisionStay(Collision collision) { }
        protected virtual void OnCollisionExit(Collision collision) { }
        /// <summary>Other is the opposing body. This wrapper is reused and is valid only during the callback; retain other.ID instead.</summary>
        protected virtual void OnTriggerEnter(Entity other) { }
        protected virtual void OnTriggerStay(Entity other) { }
        protected virtual void OnTriggerExit(Entity other) { }
        /// <summary>Hit entity wrappers are reused; retain IDs to store a hit beyond this callback.</summary>
        protected virtual void OnControllerColliderHit(ControllerColliderHit hit) { }
        protected virtual void OnJointBreak(Joint joint) { }
        internal void ControllerHit(ControllerColliderHit hit) => OnControllerColliderHit(hit);
        internal void JointBreak(Joint joint) => OnJointBreak(joint);
        protected virtual void OnCollisionEnter2D(Collision2D collision) { }
        protected virtual void OnCollisionStay2D(Collision2D collision) { }
        protected virtual void OnCollisionExit2D(Collision2D collision) { }
        protected virtual void OnTriggerEnter2D(Collision2D collision) { }
        protected virtual void OnTriggerStay2D(Collision2D collision) { }
        protected virtual void OnTriggerExit2D(Collision2D collision) { }
        protected virtual void OnJointBreak2D(Collision2D collision) { }
        internal void PhysicsEvent2D(int slot, Collision2D collision)
        {
            switch (slot)
            {
                case 0: OnCollisionEnter2D(collision); break;
                case 1: OnCollisionStay2D(collision); break;
                case 2: OnCollisionExit2D(collision); break;
                case 3: OnTriggerEnter2D(collision); break;
                case 4: OnTriggerStay2D(collision); break;
                case 5: OnTriggerExit2D(collision); break;
                case 6: OnJointBreak2D(collision); break;
            }
        }
        internal void PhysicsEvent(int phase, Collision collision)
        { if (phase == 0) OnCollisionEnter(collision); else if (phase == 1) OnCollisionStay(collision); else OnCollisionExit(collision); }
        internal void TriggerEvent(int phase, Entity other)
        { if (phase == 0) OnTriggerEnter(other); else if (phase == 1) OnTriggerStay(other); else OnTriggerExit(other); }
    }
}
