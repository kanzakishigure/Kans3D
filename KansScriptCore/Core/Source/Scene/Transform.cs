using System;

namespace Kans;

public sealed class Transform : TransformComponent
{
    public new Quaternion Rotation
    {
        get => LocalRotation;
        set => LocalRotation = value;
    }
}

public unsafe partial class TransformComponent
{
    public Vector3 Position
    {
        get => Translation;
        set => Translation = value;
    }
    public Quaternion LocalRotation
    {
        get => Quaternion.FromRadians(Rotation);
        set => Rotation = value.Radians();
    }
    public Vector3 EulerAngles
    {
        get => Rotation * Mathf.Rad2Deg;
        set => Rotation = value * Mathf.Deg2Rad;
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
    public Matrix4x4 WorldToLocal => LocalToWorld.Inverse();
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
        set => LocalRotation = Parent is Transform p ? Quaternion.Inverse(p.WorldRotation) * value : value;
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
    public bool SetParent(TransformComponent? parent, bool keepWorld = true) =>
        Scene.Call(SceneOp.Reparent, Entity.ID, parent?.Entity.ID ?? 0, size: keepWorld ? 1 : 0) != 0;
    public int ChildCount => (int)Scene.Call(SceneOp.Count, Entity.ID);
    public Transform GetChild(int index) => Scene.Resolve(Scene.Call(SceneOp.Child, Entity.ID, (ulong)index))?.Transform
                                            ?? throw new ArgumentOutOfRangeException(nameof(index));
    public ChildEnumerator Children => new(this);
    public struct ChildEnumerator
    {
        private readonly TransformComponent owner;
        private int index;
        internal ChildEnumerator(TransformComponent owner)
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
    public void Translate(Vector3 offset) => Position += LocalRotation * offset;
    public void Rotate(Quaternion delta) => LocalRotation *= delta;
    public void Rotate(Vector3 degrees) => Rotate(Quaternion.Euler(degrees));
    public Vector3 TransformPoint(Vector3 point) => LocalToWorld.MultiplyPoint(point);
    public Vector3 InverseTransformPoint(Vector3 point) => WorldToLocal.MultiplyPoint(point);
    public Vector3 TransformVector(Vector3 vector) => LocalToWorld.MultiplyVector(vector);
    public Vector3 InverseTransformVector(Vector3 vector) => WorldToLocal.MultiplyVector(vector);
    public Vector3 TransformDirection(Vector3 direction) => WorldRotation * direction;
    public Vector3 InverseTransformDirection(Vector3 direction) => Quaternion.Inverse(WorldRotation) * direction;
}
