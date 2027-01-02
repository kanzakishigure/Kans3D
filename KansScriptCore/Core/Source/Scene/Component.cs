namespace Kans
{
    public class Component
    {
        internal uint NativeID;
        internal bool RemovalQueued;
        internal System.Collections.Generic.Dictionary<System.Type, object>? Views;
        /// <summary>Queues removal after the current phase. Script callbacks are disabled immediately.</summary>
        public void Remove() => Interop.Host.Remove(this);
        public Entity Entity { get; internal set; } = null!;
    }
    [System.Obsolete("Use MeshRenderer.GetMaterial(slot) and MeshRenderer.SetMaterial(slot, material).")]
    [System.ComponentModel.EditorBrowsable(System.ComponentModel.EditorBrowsableState.Never)]
    public class MaterialComponent : Component { }
    public class ScriptComponent : Component { }
}
