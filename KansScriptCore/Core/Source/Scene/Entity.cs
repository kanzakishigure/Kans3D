using System;
using System.Text;

namespace Kans
{
    public partial class Entity
    {
        public ulong ID { get; private set; }
        private Transform m_Transform;
        private MaterialComponent m_Material;
        private CameraComponent m_Camera;
        private ScriptComponent m_Script;
        private CharacterControllerComponent m_CharacterController;
        private JointComponent m_Joint;
        private RagdollComponent m_Ragdoll;
        private ParticleSystemComponent m_Particles;
        private VehicleComponent m_Vehicle;
        private ForceFieldComponent m_ForceField;
        private WindZoneComponent m_WindZone;
        private ClothComponent m_Cloth;
        private SpringBoneComponent m_SpringBone;
        private MotionColliderComponent m_MotionCollider;
        private AudioSource m_AudioSource;
        private MusicSetPlayer m_MusicSet;

        public Entity() : this(0) { }
        public Entity(ulong id)
        {
            ID = id;
            // Wrappers are created before callbacks, including for absent components.
            m_Transform = new Transform { Entity = this };
            m_Material = new MaterialComponent { Entity = this };
            m_Camera = new CameraComponent { Entity = this };
            m_Script = new ScriptComponent { Entity = this };
            m_CharacterController = new CharacterControllerComponent { Entity = this };
            m_Joint = new JointComponent { Entity = this };
            m_Ragdoll = new RagdollComponent { Entity = this };
            m_Particles = new ParticleSystemComponent { Entity = this };
            m_Vehicle = new VehicleComponent { Entity = this };
            m_ForceField = new ForceFieldComponent { Entity = this };
            m_WindZone = new WindZoneComponent { Entity = this };
            m_Cloth = new ClothComponent { Entity = this };
            m_SpringBone = new SpringBoneComponent { Entity = this };
            m_MotionCollider = new MotionColliderComponent { Entity = this };
            m_AudioSource = new AudioSource { Entity = this };
            m_MusicSet = new MusicSetPlayer { Entity = this };
        }

        protected virtual void OnCreate() { }
        protected virtual void OnUpdate(float ts) { }
        protected virtual void OnDestroy() { }
        protected virtual void OnFixedUpdate(float dt) { }
        /// <summary>Physics callbacks run after each fixed step on the owning body and touching collider entities with scripts,
        /// once per entity per body pair. Contact spans and other-entity wrappers are borrowed for the callback; copy IDs to retain them.</summary>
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
        internal void FixedUpdate(float dt)
        {
            Time.Step = dt;
            try { OnFixedUpdate(dt); }
            finally { Time.Step = null; }
        }
        internal void PhysicsEvent(int phase, Collision collision)
        { if (phase == 0) OnCollisionEnter(collision); else if (phase == 1) OnCollisionStay(collision); else OnCollisionExit(collision); }
        internal void TriggerEvent(int phase, Entity other)
        { if (phase == 0) OnTriggerEnter(other); else if (phase == 1) OnTriggerStay(other); else OnTriggerExit(other); }
        internal void Attach(ulong id) { ID = id; }
        internal void Create() => OnCreate();
        internal void Update(float ts) => OnUpdate(ts);
        internal void DestroyScript() => OnDestroy();

        /// <summary>Sets a runtime shader parameter on this rendered instance. Set it on the model root;
        /// it applies to all draws of that instance root, without changing the shared material.
        /// Scalar values use (value, 0, 0, 0). Names must fit in 255 UTF-8 bytes.</summary>
        public void SetMaterialParameter(string name, float value) => SetMaterialParameter(name, new Vector4(value, 0, 0, 0));

        /// <summary>Sets a runtime parameter on the model root's draws. Vector3 uses w = 0.</summary>
        public void SetMaterialParameter(string name, Vector3 value) => SetMaterialParameter(name, new Vector4(value.X, value.Y, value.Z, 0));

        /// <summary>Sets a runtime parameter on the model root's draws. Undeclared material names are ignored.</summary>
        public unsafe void SetMaterialParameter(string name, Vector4 value)
        {
            byte* bytes = stackalloc byte[256];
            EncodeParameterName(name, bytes);
            InternalCalls.Api.SetMaterialParameter(ID, bytes, &value.X);
        }

        /// <summary>Removes a runtime override, restoring its binding or removing the instance parameter.</summary>
        public unsafe void ClearMaterialParameter(string name)
        {
            byte* bytes = stackalloc byte[256];
            EncodeParameterName(name, bytes);
            InternalCalls.Api.ClearMaterialParameter(ID, bytes);
        }

        /// <summary>Reads the current effective binding or override on this model root. Returns false and a zero vector when absent.</summary>
        public unsafe bool TryGetMaterialParameter(string name, out Vector4 value)
        {
            byte* bytes = stackalloc byte[256];
            EncodeParameterName(name, bytes);
            Vector4 result = default;
            bool found = InternalCalls.Api.GetMaterialParameter(ID, bytes, &result.X) != 0;
            value = result;
            return found;
        }

        private static unsafe void EncodeParameterName(string name, byte* bytes)
        {
            ArgumentNullException.ThrowIfNull(name);
            int length = Encoding.UTF8.GetByteCount(name);
            if (length > 255 || name.AsSpan().IndexOf('\0') >= 0)
                throw new ArgumentException("Parameter names must fit in 255 UTF-8 bytes and contain no NUL.", nameof(name));
            Encoding.UTF8.GetBytes(name.AsSpan(), new Span<byte>(bytes, length));
            bytes[length] = 0;
        }

        public bool HasComponent<T>() => InternalCalls.HasComponent(ID, ComponentType<T>.ID);
        public T? GetComponent<T>() where T : Component, new()
        {
            if (!HasComponent<T>()) return null;
            // These casts do not box or allocate; no reflection or generic Activator on the frame path.
            if (typeof(T) == typeof(TransformComponent)) return (T)(Component)m_Transform;
            if (typeof(T) == typeof(MaterialComponent)) return (T)(Component)m_Material;
            if (typeof(T) == typeof(CameraComponent)) return (T)(Component)m_Camera;
            if (typeof(T) == typeof(ScriptComponent)) return (T)(Component)m_Script;
            if (typeof(T) == typeof(CharacterController) || typeof(T) == typeof(CharacterControllerComponent)) return (T)(Component)m_CharacterController;
            if (typeof(T) == typeof(Joint) || typeof(T) == typeof(JointComponent)) return (T)(Component)m_Joint;
            if (typeof(T) == typeof(ParticleSystem) || typeof(T) == typeof(ParticleSystemComponent)) return (T)(Component)m_Particles;
            if (typeof(T) == typeof(Ragdoll) || typeof(T) == typeof(RagdollComponent)) return (T)(Component)m_Ragdoll;
            if (typeof(T) == typeof(Vehicle) || typeof(T) == typeof(VehicleComponent)) return (T)(Component)m_Vehicle;
            if (typeof(T) == typeof(ForceField) || typeof(T) == typeof(ForceFieldComponent)) return (T)(Component)m_ForceField;
            if (typeof(T) == typeof(WindZone) || typeof(T) == typeof(WindZoneComponent)) return (T)(Component)m_WindZone;
            if (typeof(T) == typeof(Cloth) || typeof(T) == typeof(ClothComponent)) return (T)(Component)m_Cloth;
            if (typeof(T) == typeof(SpringBone) || typeof(T) == typeof(SpringBoneComponent)) return (T)(Component)m_SpringBone;
            if (typeof(T) == typeof(MotionCollider) || typeof(T) == typeof(MotionColliderComponent)) return (T)(Component)m_MotionCollider;
            if (typeof(T) == typeof(AudioSource)) return (T)(Component)m_AudioSource;
            if (typeof(T) == typeof(MusicSetPlayer)) return (T)(Component)m_MusicSet;
            return new T { Entity = this };
        }
        public unsafe T AddComponent<T>() where T : Component, new()
        {
            if (InternalCalls.Api.AddComponent(ID, ComponentType<T>.ID) <= 0)
                throw new InvalidOperationException($"Cannot add {typeof(T).Name} to entity {ID}.");
            return GetComponent<T>()!;
        }
        public unsafe void Destroy() => InternalCalls.Api.DestroyEntity(ID);
    }

    internal static class ComponentType<T>
    {
        internal static readonly uint ID = typeof(T) == typeof(TransformComponent) ? ComponentIds.TransformComponent :
            typeof(T) == typeof(MaterialComponent) ? ComponentIds.MaterialComponent :
            typeof(T) == typeof(CameraComponent) ? ComponentIds.CameraComponent :
            typeof(T) == typeof(ScriptComponent) ? ComponentIds.ScriptComponent :
            (typeof(T) == typeof(Animator) || typeof(T) == typeof(AnimatorComponent)) ? ComponentIds.AnimatorComponent :
            (typeof(T) == typeof(TimelinePlayer) || typeof(T) == typeof(TimelinePlayerComponent)) ? ComponentIds.TimelinePlayerComponent :
            (typeof(T) == typeof(CharacterController) || typeof(T) == typeof(CharacterControllerComponent)) ? ComponentIds.CharacterControllerComponent :
            (typeof(T) == typeof(Joint) || typeof(T) == typeof(JointComponent)) ? ComponentIds.JointComponent :
            (typeof(T) == typeof(Rigidbody) || typeof(T) == typeof(RigidBodyComponent)) ? ComponentIds.RigidBodyComponent :
            (typeof(T) == typeof(BoxCollider) || typeof(T) == typeof(BoxColliderComponent)) ? ComponentIds.BoxColliderComponent :
            (typeof(T) == typeof(SphereCollider) || typeof(T) == typeof(SphereColliderComponent)) ? ComponentIds.SphereColliderComponent :
            (typeof(T) == typeof(CapsuleCollider) || typeof(T) == typeof(CapsuleColliderComponent)) ? ComponentIds.CapsuleColliderComponent :
            (typeof(T) == typeof(MeshCollider) || typeof(T) == typeof(MeshColliderComponent)) ? ComponentIds.MeshColliderComponent :
            (typeof(T) == typeof(ParticleSystem) || typeof(T) == typeof(ParticleSystemComponent)) ? ComponentIds.ParticleSystemComponent :
            (typeof(T) == typeof(Ragdoll) || typeof(T) == typeof(RagdollComponent)) ? ComponentIds.RagdollComponent :
            (typeof(T) == typeof(Vehicle) || typeof(T) == typeof(VehicleComponent)) ? ComponentIds.VehicleComponent :
            (typeof(T) == typeof(ForceField) || typeof(T) == typeof(ForceFieldComponent)) ? ComponentIds.ForceFieldComponent :
            (typeof(T) == typeof(WindZone) || typeof(T) == typeof(WindZoneComponent)) ? ComponentIds.WindZoneComponent :
            (typeof(T) == typeof(Cloth) || typeof(T) == typeof(ClothComponent)) ? ComponentIds.ClothComponent :
            (typeof(T) == typeof(SpringBone) || typeof(T) == typeof(SpringBoneComponent)) ? ComponentIds.SpringBoneComponent :
            (typeof(T) == typeof(MotionCollider) || typeof(T) == typeof(MotionColliderComponent)) ? ComponentIds.MotionColliderComponent :
            typeof(T) == typeof(AudioSource) ? ComponentIds.AudioSourceComponent :
            typeof(T) == typeof(MusicSetPlayer) ? ComponentIds.MusicSetPlayerComponent :
            typeof(T) == typeof(TextComponent) ? ComponentIds.TextComponent :
            typeof(T) == typeof(SpriteRendererComponent) ? ComponentIds.SpriteRendererComponent :
            typeof(T) == typeof(UIScreenComponent) ? ComponentIds.UIScreenComponent :
            typeof(T) == typeof(UIWorldComponent) ? ComponentIds.UIWorldComponent :
            0;
    }
}
