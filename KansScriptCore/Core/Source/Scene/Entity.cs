using System;
using System.Text;
using System.Collections.Generic;

namespace Kans
{
    public partial class Entity
    {
        private readonly Entity? identity;
        private readonly int hash;
        private ulong value;
        private bool unloaded;
        /// <summary>Runtime identifier, or zero after destruction or scene exit.</summary>
        public ulong ID => identity?.value ?? 0;

        internal void Invalidate(bool unloading)
        {
            value = 0;
            unloaded = unloading;
        }
        private readonly Transform m_Transform;
        private Component?[]? wrappers;

        public Entity() : this(0) { }
        public Entity(ulong id)
        {
            value = id;
            hash = id.GetHashCode();
            if (id != 0) identity = Scene.Register(id, this);
            m_Transform = new Transform { Entity = this, NativeID = ComponentIds.TransformComponent };
        }

        private static readonly Func<Component>[] factories =
        {
            static () => new Transform { NativeID = ComponentIds.TransformComponent },
            static () => new DirectionalLight { NativeID = ComponentIds.DirLightComponent },
            static () => new PointLight { NativeID = ComponentIds.PointLightComponent },
            static () => new SpotLight { NativeID = ComponentIds.SpotLightComponent },
            static () => new AreaLight { NativeID = ComponentIds.AreaLightComponent },
            static () => new MeshRenderer { NativeID = ComponentIds.MeshComponent },
            static () => new VideoPlayer { NativeID = ComponentIds.VideoPlayerComponent },
            static () => new Volume { NativeID = ComponentIds.VolumeComponent },
            static () => new ReflectionProbe { NativeID = ComponentIds.ReflectionProbeComponent },
            static () => new IrradianceVolume { NativeID = ComponentIds.IrradianceVolumeComponent },
            static () => new FogVolume { NativeID = ComponentIds.FogVolumeComponent },
            static () => new IK { NativeID = ComponentIds.IKComponent },
            static () => new ShapeKeys { NativeID = ComponentIds.ShapeKeysComponent },
            static () => new AimConstraint { NativeID = ComponentIds.AimConstraintComponent },
            static () => new MultiParentConstraint { NativeID = ComponentIds.MultiParentConstraintComponent },
            static () => new PoseDriver { NativeID = ComponentIds.PoseDriverComponent },
            static () => new SurfaceAnchor { NativeID = ComponentIds.SurfaceAnchorComponent },
            static () => new AudioListener { NativeID = ComponentIds.AudioListenerComponent },
            static () => new AudioReverbZone { NativeID = ComponentIds.AudioReverbZoneComponent },
            static () => new GeometryCache { NativeID = ComponentIds.GeometryCacheComponent },
            static () => new MaterialParameterDrivers { NativeID = ComponentIds.MaterialParameterDriversComponent },
#pragma warning disable CS0618 // Legacy queries must still return no component.
            static () => new MaterialComponent { NativeID = ComponentIds.MaterialComponent },
#pragma warning restore CS0618
            static () => new Camera { NativeID = ComponentIds.CameraComponent },
            static () => new ScriptComponent { NativeID = ComponentIds.ScriptComponent },
            static () => new Animator { NativeID = ComponentIds.AnimatorComponent },
            static () => new TimelinePlayer { NativeID = ComponentIds.TimelinePlayerComponent },
            static () => new CharacterController { NativeID = ComponentIds.CharacterControllerComponent },
            static () => new Joint { NativeID = ComponentIds.JointComponent },
            static () => new Rigidbody { NativeID = ComponentIds.RigidBodyComponent },
            static () => new BoxCollider { NativeID = ComponentIds.BoxColliderComponent },
            static () => new SphereCollider { NativeID = ComponentIds.SphereColliderComponent },
            static () => new CapsuleCollider { NativeID = ComponentIds.CapsuleColliderComponent },
            static () => new MeshCollider { NativeID = ComponentIds.MeshColliderComponent },
            static () => new ParticleSystem { NativeID = ComponentIds.ParticleSystemComponent },
            static () => new Ragdoll { NativeID = ComponentIds.RagdollComponent },
            static () => new Vehicle { NativeID = ComponentIds.VehicleComponent },
            static () => new ForceField { NativeID = ComponentIds.ForceFieldComponent },
            static () => new WindZone { NativeID = ComponentIds.WindZoneComponent },
            static () => new Cloth { NativeID = ComponentIds.ClothComponent },
            static () => new SpringBone { NativeID = ComponentIds.SpringBoneComponent },
            static () => new MotionCollider { NativeID = ComponentIds.MotionColliderComponent },
            static () => new AudioSource { NativeID = ComponentIds.AudioSourceComponent },
            static () => new MusicSetPlayer { NativeID = ComponentIds.MusicSetPlayerComponent },
            static () => new TextRenderer { NativeID = ComponentIds.TextComponent },
            static () => new Line { NativeID = ComponentIds.LineComponent },
            static () => new Trail { NativeID = ComponentIds.TrailComponent },
            static () => new Tilemap { NativeID = ComponentIds.TilemapComponent },
            static () => new SpriteAnimator { NativeID = ComponentIds.SpriteAnimatorComponent },
            static () => new SortingGroup { NativeID = ComponentIds.SortingGroupComponent },
            static () => new Rigidbody2D { NativeID = ComponentIds.RigidBody2DComponent },
            static () => new BoxCollider2D { NativeID = ComponentIds.BoxCollider2DComponent },
            static () => new CircleCollider2D { NativeID = ComponentIds.CircleCollider2DComponent },
            static () => new CapsuleCollider2D { NativeID = ComponentIds.CapsuleCollider2DComponent },
            static () => new PolygonCollider2D { NativeID = ComponentIds.PolygonCollider2DComponent },
            static () => new EdgeCollider2D { NativeID = ComponentIds.EdgeCollider2DComponent },
            static () => new Area2D { NativeID = ComponentIds.Area2DComponent },
            static () => new Joint2D { NativeID = ComponentIds.Joint2DComponent },
            static () => new CharacterController2D { NativeID = ComponentIds.CharacterController2DComponent },
            static () => new Light2D { NativeID = ComponentIds.Light2DComponent },
            static () => new ShadowCaster2D { NativeID = ComponentIds.ShadowCaster2DComponent },
            static () => new SpriteMask { NativeID = ComponentIds.SpriteMaskComponent },
            static () => new SpriteRenderer { NativeID = ComponentIds.SpriteRendererComponent },
            static () => new UIScreenComponent { NativeID = ComponentIds.UIScreenComponent },
            static () => new UIWorldComponent { NativeID = ComponentIds.UIWorldComponent },
        };

        private static class Matches<T>
        {
            internal static readonly (int Slot, uint Id)[] Slots = Resolve();
            private static (int, uint)[] Resolve()
            {
                var slots = new List<(int, uint)>();
                for (int n = 0; n < factories.Length; ++n)
                    if (prototypes[n] is T) slots.Add((n, prototypes[n].NativeID));
                return slots.ToArray();
            }
        }
        private static readonly Component[] prototypes = Array.ConvertAll(factories, make => make());

        private Component Wrapper(int slot)
        {
            if (slot == 0) return m_Transform;
            wrappers ??= new Component?[factories.Length];
            if (wrappers[slot] is { } existing) return existing;
            var component = factories[slot]();
            component.Entity = this;
            return wrappers[slot] = component;
        }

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
            var slots = Matches<T>.Slots;
            foreach (var (slot, id) in slots)
            {
                if (!InternalCalls.HasComponent(ID, id)) continue;
                var match = (T)(object)Wrapper(slot);
                if (results == null) return match;
                results.Add(match);
            }
            return Interop.Host.Find<T>(ID, results, slots.Length != 0);
        }

        public bool HasComponent<T>() where T : class => GetComponent<T>() != null;
        /// <summary>Returns the first matching native component or script, including disabled scripts, or null if absent.</summary>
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
            var slots = Matches<T>.Slots;
            uint type = slots.Length == 1 ? slots[0].Id : 0;
            if (type == 0) return Interop.Host.Add<T>(this);
            if (InternalCalls.Api.AddComponent(ID, type) <= 0)
                throw new InvalidOperationException($"Cannot add {typeof(T).Name} to entity {ID}.");
            return GetComponent<T>()!;
        }
        internal bool PendingDestroy;
        /// <summary>Queues removal of the entity and its descendants after callbacks finish.</summary>
        public unsafe void Destroy()
        {
            if (InternalCalls.Api.DestroyEntity(ID) > 0)
                Scene.Resolve(ID)!.PendingDestroy = true;
        }
    }
}
