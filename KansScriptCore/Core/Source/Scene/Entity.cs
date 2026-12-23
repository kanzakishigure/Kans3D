using System;
using System.Text;
using System.Collections.Generic;

namespace Kans
{
    public partial class Entity
    {
        private Scene.Identity? identity;
        public ulong ID => identity?.Value ?? 0;
        private readonly Transform m_Transform;
        private readonly Component[] wrappers;

        public Entity() : this(0) { }
        public Entity(ulong id)
        {
            if (id != 0) identity = Scene.IdentityFor(id);
            // Allocate wrappers once, including for components added during play.
            wrappers = new Component[]
            {
                m_Transform = new Transform { Entity = this, NativeID = ComponentIds.TransformComponent },
                new DirectionalLight { Entity = this, NativeID = ComponentIds.DirLightComponent },
                new PointLight { Entity = this, NativeID = ComponentIds.PointLightComponent },
                new SpotLight { Entity = this, NativeID = ComponentIds.SpotLightComponent },
                new AreaLight { Entity = this, NativeID = ComponentIds.AreaLightComponent },
                new MeshRenderer { Entity = this, NativeID = ComponentIds.MeshComponent },
                new VideoPlayer { Entity = this, NativeID = ComponentIds.VideoPlayerComponent },
                new Volume { Entity = this, NativeID = ComponentIds.VolumeComponent },
                new ReflectionProbe { Entity = this, NativeID = ComponentIds.ReflectionProbeComponent },
                new IrradianceVolume { Entity = this, NativeID = ComponentIds.IrradianceVolumeComponent },
                new FogVolume { Entity = this, NativeID = ComponentIds.FogVolumeComponent },
                new IK { Entity = this, NativeID = ComponentIds.IKComponent },
                new ShapeKeys { Entity = this, NativeID = ComponentIds.ShapeKeysComponent },
                new AimConstraint { Entity = this, NativeID = ComponentIds.AimConstraintComponent },
                new MultiParentConstraint { Entity = this, NativeID = ComponentIds.MultiParentConstraintComponent },
                new PoseDriver { Entity = this, NativeID = ComponentIds.PoseDriverComponent },
                new SurfaceAnchor { Entity = this, NativeID = ComponentIds.SurfaceAnchorComponent },
                new AudioListener { Entity = this, NativeID = ComponentIds.AudioListenerComponent },
                new AudioReverbZone { Entity = this, NativeID = ComponentIds.AudioReverbZoneComponent },
                new GeometryCache { Entity = this, NativeID = ComponentIds.GeometryCacheComponent },
                new MaterialParameterDrivers { Entity = this, NativeID = ComponentIds.MaterialParameterDriversComponent },
                new MaterialComponent { Entity = this, NativeID = ComponentIds.MaterialComponent },
                new CameraComponent { Entity = this, NativeID = ComponentIds.CameraComponent },
                new ScriptComponent { Entity = this, NativeID = ComponentIds.ScriptComponent },
                new AnimatorComponent { Entity = this, NativeID = ComponentIds.AnimatorComponent },
                new TimelinePlayerComponent { Entity = this, NativeID = ComponentIds.TimelinePlayerComponent },
                new CharacterControllerComponent { Entity = this, NativeID = ComponentIds.CharacterControllerComponent },
                new JointComponent { Entity = this, NativeID = ComponentIds.JointComponent },
                new RigidBodyComponent { Entity = this, NativeID = ComponentIds.RigidBodyComponent },
                new BoxColliderComponent { Entity = this, NativeID = ComponentIds.BoxColliderComponent },
                new SphereColliderComponent { Entity = this, NativeID = ComponentIds.SphereColliderComponent },
                new CapsuleColliderComponent { Entity = this, NativeID = ComponentIds.CapsuleColliderComponent },
                new MeshColliderComponent { Entity = this, NativeID = ComponentIds.MeshColliderComponent },
                new ParticleSystemComponent { Entity = this, NativeID = ComponentIds.ParticleSystemComponent },
                new RagdollComponent { Entity = this, NativeID = ComponentIds.RagdollComponent },
                new VehicleComponent { Entity = this, NativeID = ComponentIds.VehicleComponent },
                new ForceFieldComponent { Entity = this, NativeID = ComponentIds.ForceFieldComponent },
                new WindZoneComponent { Entity = this, NativeID = ComponentIds.WindZoneComponent },
                new ClothComponent { Entity = this, NativeID = ComponentIds.ClothComponent },
                new SpringBoneComponent { Entity = this, NativeID = ComponentIds.SpringBoneComponent },
                new MotionColliderComponent { Entity = this, NativeID = ComponentIds.MotionColliderComponent },
                new AudioSource { Entity = this, NativeID = ComponentIds.AudioSourceComponent },
                new MusicSetPlayer { Entity = this, NativeID = ComponentIds.MusicSetPlayerComponent },
                new TextRenderer { Entity = this, NativeID = ComponentIds.TextComponent },
                new SpriteRenderer { Entity = this, NativeID = ComponentIds.SpriteRendererComponent },
                new UIScreenComponent { Entity = this, NativeID = ComponentIds.UIScreenComponent },
                new UIWorldComponent { Entity = this, NativeID = ComponentIds.UIWorldComponent },
            };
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
        internal void InvokeJointBreak(Joint joint) => OnJointBreak(joint);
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
        internal void Attach(ulong id) { identity = Scene.IdentityFor(id); }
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

        private T? Collect<T>(List<T>? results = null) where T : class
        {
            bool known = false;
            foreach (var wrapper in wrappers)
            {
                if (wrapper is not T match) continue;
                known = true;
                if (!InternalCalls.HasComponent(ID, wrapper.NativeID)) continue;
                if (results == null) return match;
                results.Add(match);
            }
            return Interop.Host.Find<T>(ID, results, known);
        }

        public bool HasComponent<T>() where T : class => GetComponent<T>() != null;
        public T? GetComponent<T>() where T : class => Collect<T>();
        public bool TryGetComponent<T>([System.Diagnostics.CodeAnalysis.NotNullWhen(true)] out T? result) where T : class => (result = Collect<T>()) != null;
        public void GetComponents<T>(List<T> results) where T : class
        {
            results.Clear();
            Collect(results);
        }
        public T? GetComponentInParent<T>() where T : class
        {
            for (Entity? e = this; e != null; e = e.Transform.Parent?.Entity)
                if (e.Collect<T>() is T value) return value;
            return null;
        }
        public T? GetComponentInChildren<T>() where T : class => Descend<T>(null);
        public void GetComponentsInChildren<T>(List<T> results) where T : class
        {
            results.Clear();
            Descend(results);
        }
        private T? Descend<T>(List<T>? results) where T : class
        {
            if (Collect(results) is T found) return found;
            foreach (var child in Transform.Children)
                if (child.Entity.Descend(results) is T value) return value;
            return null;
        }
        public bool RemoveComponent<T>() where T : class
        {
            if (Collect<T>() is not Component component) return false;
            component.Remove();
            return true;
        }
        public unsafe T AddComponent<T>() where T : Component, new()
        {
            uint type = ComponentType<T>.ID;
            if (type == 0) return Interop.Host.Add<T>(this);
            if (InternalCalls.Api.AddComponent(ID, type) <= 0)
                throw new InvalidOperationException($"Cannot add {typeof(T).Name} to entity {ID}.");
            return GetComponent<T>()!;
        }
        internal bool PendingDestroy;
        public unsafe void Destroy()
        {
            if (InternalCalls.Api.DestroyEntity(ID) > 0)
                Scene.Resolve(ID)!.PendingDestroy = true;
        }
    }

    internal static class ComponentType<T>
    {
        internal static readonly uint ID = (typeof(T) == typeof(Transform) || typeof(T) == typeof(TransformComponent)) ? ComponentIds.TransformComponent :
            typeof(T) == typeof(DirectionalLight) ? ComponentIds.DirLightComponent :
            typeof(T) == typeof(PointLight) ? ComponentIds.PointLightComponent :
            typeof(T) == typeof(SpotLight) ? ComponentIds.SpotLightComponent :
            typeof(T) == typeof(AreaLight) ? ComponentIds.AreaLightComponent :
            typeof(T) == typeof(MeshRenderer) ? ComponentIds.MeshComponent :
            typeof(T) == typeof(VideoPlayer) ? ComponentIds.VideoPlayerComponent :
            typeof(T) == typeof(Volume) ? ComponentIds.VolumeComponent :
            typeof(T) == typeof(ReflectionProbe) ? ComponentIds.ReflectionProbeComponent :
            typeof(T) == typeof(IrradianceVolume) ? ComponentIds.IrradianceVolumeComponent :
            typeof(T) == typeof(FogVolume) ? ComponentIds.FogVolumeComponent :
            typeof(T) == typeof(IK) ? ComponentIds.IKComponent :
            typeof(T) == typeof(ShapeKeys) ? ComponentIds.ShapeKeysComponent :
            typeof(T) == typeof(AimConstraint) ? ComponentIds.AimConstraintComponent :
            typeof(T) == typeof(MultiParentConstraint) ? ComponentIds.MultiParentConstraintComponent :
            typeof(T) == typeof(PoseDriver) ? ComponentIds.PoseDriverComponent :
            typeof(T) == typeof(SurfaceAnchor) ? ComponentIds.SurfaceAnchorComponent :
            typeof(T) == typeof(AudioListener) ? ComponentIds.AudioListenerComponent :
            typeof(T) == typeof(AudioReverbZone) ? ComponentIds.AudioReverbZoneComponent :
            typeof(T) == typeof(GeometryCache) ? ComponentIds.GeometryCacheComponent :
            typeof(T) == typeof(MaterialParameterDrivers) ? ComponentIds.MaterialParameterDriversComponent :
            typeof(T) == typeof(MaterialComponent) ? ComponentIds.MaterialComponent :
            (typeof(T) == typeof(Camera) || typeof(T) == typeof(CameraComponent)) ? ComponentIds.CameraComponent :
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
            (typeof(T) == typeof(TextRenderer) || typeof(T) == typeof(TextComponent)) ? ComponentIds.TextComponent :
            (typeof(T) == typeof(SpriteRenderer) || typeof(T) == typeof(SpriteRendererComponent)) ? ComponentIds.SpriteRendererComponent :
            typeof(T) == typeof(UIScreenComponent) ? ComponentIds.UIScreenComponent :
            typeof(T) == typeof(UIWorldComponent) ? ComponentIds.UIWorldComponent :
            0;
    }
}
