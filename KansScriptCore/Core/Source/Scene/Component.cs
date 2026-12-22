namespace Kans
{
    public class Component
    {
        internal uint NativeID;
        internal System.Collections.Generic.Dictionary<System.Type, object>? Views;
        public void Remove() => Interop.Host.Remove(this);
        public Entity Entity { get; internal set; } = null!;
    }
    public partial class TransformComponent : Component
    {
        /// <summary>Legacy alias for local Position.</summary>
        public Vector3 Translation
        {
            get => InternalCalls.GetTranslation(Entity.ID);
            set => InternalCalls.SetTranslation(Entity.ID, value);
        }
        /// <summary>Legacy local Euler radians. Use LocalRotation for a quaternion.</summary>
        public Vector3 Rotation
        {
            get => InternalCalls.GetRotation(Entity.ID);
            set => InternalCalls.SetRotation(Entity.ID, value);
        }
    }
    public class MaterialComponent : Component { }
    public class CameraComponent : Camera { }
    public class ScriptComponent : Component { }
}
