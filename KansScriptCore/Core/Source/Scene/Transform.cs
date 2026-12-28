using System;

namespace Kans;

public sealed unsafe class Transform : Component
{
    public uint RenderLayers { get => RenderAccess.Read<uint>(this, 1); set => RenderAccess.Write(this, 1, value); }
    public uint EffectiveRenderLayers => RenderAccess.Read<uint>(this, 3);
    public bool CastWhenHidden { get => RenderAccess.Read<bool>(this, 2); set => RenderAccess.Write(this, 2, value); }
    public bool IsInRenderLayer(string name) => Kans.RenderLayers.Contains(EffectiveRenderLayers, name);

    /// <summary>Position relative to the parent.</summary>
    public Vector3 Position
    {
        get => InternalCalls.GetTranslation(Entity.ID);
        set => InternalCalls.SetTranslation(Entity.ID, value);
    }
    /// <summary>Orientation relative to the parent.</summary>
    public Quaternion Rotation
    {
        get => Quaternion.FromRadians(InternalCalls.GetRotation(Entity.ID));
        set => InternalCalls.SetRotation(Entity.ID, value.Radians());
    }
    /// <summary>Local rotation in degrees.</summary>
    public Vector3 EulerAngles
    {
        get => InternalCalls.GetRotation(Entity.ID) * Mathf.Rad2Deg;
        set => InternalCalls.SetRotation(Entity.ID, value * Mathf.Deg2Rad);
    }
    public Vector3 Scale
    {
        get
        {
            Vector3 v = default;
            Scene.Call(SceneOp.Scale, Entity.ID, data: &v);
            return v;
        }
        set => Scene.Call(SceneOp.SetScale, Entity.ID, data: &value);
    }
    public Matrix4x4 LocalToWorld
    {
        get
        {
            Matrix4x4 m = default;
            Scene.Call(SceneOp.World, Entity.ID, data: &m);
            return m;
        }
    }
    public Matrix4x4 WorldToLocal => Matrix4x4.Inverse(LocalToWorld);
    public Vector3 WorldPosition
    {
        get => TransformPoint(Vector3.Zero);
        set => Position = Parent?.InverseTransformPoint(value) ?? value;
    }
    public Quaternion WorldRotation
    {
        get
        {
            Quaternion q = Quaternion.Identity;
            Scene.Call(SceneOp.Orientation, Entity.ID, data: &q);
            return q;
        }
        set => Rotation = Parent is Transform p ? Quaternion.Inverse(p.WorldRotation) * value : value;
    }
    public Vector3 LossyScale
    {
        get
        {
            var m = LocalToWorld;
            return new(m.MultiplyVector(Vector3.UnitX).Length(), m.MultiplyVector(Vector3.UnitY).Length(),
                       m.MultiplyVector(Vector3.UnitZ).Length());
        }
    }
    public Transform? Parent
    {
        get => Scene.Resolve(Scene.Call(SceneOp.Parent, Entity.ID))?.Transform;
        set => SetParent(value);
    }
    public bool SetParent(Transform? parent, bool keepWorld = true) =>
        Scene.Call(SceneOp.Reparent, Entity.ID, parent?.Entity.ID ?? 0, size: keepWorld ? 1 : 0) != 0;
    public int ChildCount => (int)Scene.Call(SceneOp.Count, Entity.ID);
    public Transform GetChild(int index) => Scene.Resolve(Scene.Call(SceneOp.Child, Entity.ID, (ulong)index))?.Transform
                                            ?? throw new ArgumentOutOfRangeException(nameof(index));
    public ChildEnumerator Children => new(this);
    public struct ChildEnumerator
    {
        private readonly Transform owner;
        private int index;
        internal ChildEnumerator(Transform owner)
        {
            this.owner = owner;
            index = -1;
        }
        public ChildEnumerator GetEnumerator() => this;
        public Transform Current => owner.GetChild(index);
        public bool MoveNext() => ++index < owner.ChildCount;
    }

    // Right-handed camera/listener frame. Forward is -Z, right +X, up +Y.
    public Vector3 Forward => TransformDirection(Vector3.Forward);
    public Vector3 Right => TransformDirection(Vector3.Right);
    public Vector3 Up => TransformDirection(Vector3.Up);
    public void LookAt(Vector3 target) => LookAt(target, Vector3.Up);
    public void LookAt(Vector3 target, Vector3 up) => WorldRotation = Quaternion.LookRotation(target - WorldPosition,
                                                                                              up);
    public void Translate(Vector3 offset) => Position += Rotation * offset;
    public void Rotate(Quaternion delta) => Rotation *= delta;
    public void Rotate(Vector3 degrees) => Rotate(Quaternion.Euler(degrees));
    public Vector3 TransformPoint(Vector3 point) => LocalToWorld.MultiplyPoint(point);
    public Vector3 InverseTransformPoint(Vector3 point) => WorldToLocal.MultiplyPoint(point);
    public Vector3 TransformVector(Vector3 vector) => LocalToWorld.MultiplyVector(vector);
    public Vector3 InverseTransformVector(Vector3 vector) => WorldToLocal.MultiplyVector(vector);
    public Vector3 TransformDirection(Vector3 direction) => WorldRotation * direction;
    public Vector3 InverseTransformDirection(Vector3 direction) => Quaternion.Inverse(WorldRotation) * direction;
}
