using System;
using System.Runtime.InteropServices;
using Kans.Interop;

namespace Kans
{
    public enum RigidbodyType2D { Static, Kinematic, Dynamic }
    public enum JointType2D { Distance, Hinge, Slider, Wheel, Weld, Target }
    public enum Combine2D { Average, Minimum, Multiply, Maximum }

    /// <summary>Contacts are borrowed for this callback. Each point stores its normal impulse in Impulse.X.</summary>
    public readonly ref struct Collision2D
    {
        public readonly ulong OtherID, ColliderID, OtherColliderID;
        public readonly ReadOnlySpan<ContactPoint> Contacts;
        public Entity? Collider => Scene.Resolve(ColliderID);
        public Entity? OtherCollider => Scene.Resolve(OtherColliderID);
        public readonly Vector2 Point, SecondPoint, Normal;
        public readonly (int X, int Y)? OtherCell;
        public readonly int PointCount;
        public readonly float Impulse;
        public Entity? OtherEntity => Scene.Resolve(OtherID);
        internal unsafe Collision2D(PhysicsEventData* data)
        {
            OtherID = data->Other;
            PointCount = data->Count;
            OtherCell = data->HasTile != 0 ? (data->TileX, data->TileY) : null;
            ColliderID = data->Collider;
            OtherColliderID = data->OtherCollider;
            Contacts = new ReadOnlySpan<ContactPoint>(data->Contacts, PointCount);
            var a = PointCount > 0 ? Contacts[0] : default;
            var b = PointCount > 1 ? Contacts[1] : default;
            Point = new(a.Position.X, a.Position.Y);
            SecondPoint = new(b.Position.X, b.Position.Y);
            Normal = new(a.Normal.X, a.Normal.Y);
            Impulse = data->Impulse.X;
        }
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct RaycastHit2D
    {
        public ulong ColliderID, BodyID;
        public Vector2 Point, Normal;
        public float Fraction;
        public Entity? Collider => Scene.Resolve(ColliderID);
        public Entity? Body => Scene.Resolve(BodyID);
    }

    public struct ContactFilter2D
    {
        public uint LayerMask = uint.MaxValue;
        public bool Triggers;
        public Entity? Ignore;
        public ContactFilter2D() { }
    }

    public static unsafe class Physics2D
    {
        private static int Query(uint kind, Vector2 start, Vector2 delta, Vector2 half, float radius,
                                 Span<RaycastHit2D> hits, ContactFilter2D? filter)
        {
            var q = new PhysicsQueryData {
                Kind = kind, Origin = new(start.X, start.Y, 0), Direction = new(delta.X, delta.Y, 0),
                HalfExtents = new(half.X, half.Y, 0), Radius = radius, LayerMask = filter?.LayerMask ?? uint.MaxValue,
                Ignore = filter?.Ignore?.ID ?? 0, Triggers = filter?.Triggers == true ? 1u : 0u
            };
            fixed (RaycastHit2D* result = hits)
                return InternalCalls.Api.PhysicsQuery(&q, (RaycastHit*)result, hits.Length, 0);
        }
        public static bool Raycast(Vector2 origin, Vector2 delta, out RaycastHit2D hit, ContactFilter2D? filter = null)
        {
            Span<RaycastHit2D> result = stackalloc RaycastHit2D[1];
            bool found = RaycastNonAlloc(origin, delta, result, filter) != 0;
            hit = found ? result[0] : default;
            return found;
        }
        public static int RaycastNonAlloc(Vector2 origin, Vector2 delta, Span<RaycastHit2D> hits, ContactFilter2D? filter = null)
            => Query(4, origin, delta, default, 0, hits, filter);
        public static int CircleCast(Vector2 origin, float radius, Vector2 delta, Span<RaycastHit2D> hits, ContactFilter2D? filter = null)
            => Query(4, origin, delta, default, radius, hits, filter);
        public static int BoxCast(Vector2 origin, Vector2 half, Vector2 delta, Span<RaycastHit2D> hits, ContactFilter2D? filter = null)
            => Query(4, origin, delta, half, 0, hits, filter);
        public static int OverlapCircle(Vector2 center, float radius, Span<RaycastHit2D> hits, ContactFilter2D? filter = null)
            => Query(5, center, default, default, radius, hits, filter);
        public static int OverlapBox(Vector2 center, Vector2 half, Span<RaycastHit2D> hits, ContactFilter2D? filter = null)
            => Query(5, center, default, half, 0, hits, filter);
        public static bool ClosestPoint(Entity entity, Vector2 point, out Vector2 result)
        {
            PropertyValue v = new() { X = point.X, Y = point.Y };
            InternalCalls.Api.PhysicsCommand(entity.ID, 2006, 0, &v, null, null);
            result = new(v.X, v.Y);
            return v.Integer != 0;
        }
    }

    public abstract class PhysicsComponent2D : Component
    {
        internal PropertyValue Read(int index) => PhysicsCalls.Read(Entity.ID, 2000 + (int)NativeID, index);
        internal void Set(int index, PropertyValue value) => PhysicsCalls.Write(Entity.ID, 2000 + (int)NativeID, value, index | 1024);
        internal static Vector2 Vec(PropertyValue p) => new(p.X, p.Y);
        internal static PropertyValue Pack(Vector2 p) => new() { X = p.X, Y = p.Y };
        public void DropThrough(float seconds = .25f) => PhysicsCalls.Write(Entity.ID, 2004, new() { X = seconds });
    }

    public sealed class Rigidbody2D : PhysicsComponent2D
    {
        public bool Enabled { get => Read(0).Integer != 0; set => Set(0, new() { Integer = value ? 1 : 0 }); }
        public RigidbodyType2D Type { get => (RigidbodyType2D)Read(1).Integer; set => Set(1, new() { Integer = (long)value }); }
        public float Mass { get => Read(2).X; set => Set(2, new() { X = value }); }
        public float LinearDamping { get => Read(3).X; set => Set(3, new() { X = value }); }
        public float AngularDamping { get => Read(4).X; set => Set(4, new() { X = value }); }
        public float GravityScale { get => Read(5).X; set => Set(5, new() { X = value }); }
        public bool LockX { get => Read(6).Integer != 0; set => Set(6, new() { Integer = value ? 1 : 0 }); }
        public bool LockY { get => Read(7).Integer != 0; set => Set(7, new() { Integer = value ? 1 : 0 }); }
        public bool LockRotation { get => Read(8).Integer != 0; set => Set(8, new() { Integer = value ? 1 : 0 }); }
        public bool Bullet { get => Read(9).Integer != 0; set => Set(9, new() { Integer = value ? 1 : 0 }); }
        public bool Sleep { get => Read(10).Integer != 0; set => Set(10, new() { Integer = value ? 1 : 0 }); }
        public PhysicsInterpolation Interpolation { get => (PhysicsInterpolation)Read(11).Integer; set => Set(11, new() { Integer = (long)value }); }
        public Vector2 Velocity { get => Vec(PhysicsCalls.Read(Entity.ID, 2000)); set => PhysicsCalls.Write(Entity.ID, 2000, Pack(value)); }
        public float AngularVelocity { get => PhysicsCalls.Read(Entity.ID, 2001).X; set => PhysicsCalls.Write(Entity.ID, 2001, new() { X = value }); }
        public void AddForce(Vector2 force) => PhysicsCalls.Write(Entity.ID, 2002, Pack(force), 0);
        public void AddImpulse(Vector2 impulse) => PhysicsCalls.Write(Entity.ID, 2002, Pack(impulse), 1);
    }

    public sealed class BoxCollider2D : PhysicsComponent2D
    {
        public Vector2 Size { get => Vec(Read(0)); set => Set(0, Pack(value)); }
        public bool PerFrame { get => Read(1).Integer != 0; set => Set(1, new() { Integer = value ? 1 : 0 }); }
        public bool Enabled { get => Read(2).Integer != 0; set => Set(2, new() { Integer = value ? 1 : 0 }); }
        public Vector2 Offset { get => Vec(Read(3)); set => Set(3, Pack(value)); }
        public int Layer { get => (int)Read(4).Integer; set => Set(4, new() { Integer = (long)value }); }
        public bool Trigger { get => Read(5).Integer != 0; set => Set(5, new() { Integer = value ? 1 : 0 }); }
        public float Friction { get => Read(6).X; set => Set(6, new() { X = value }); }
        public Combine2D FrictionCombine { get => (Combine2D)Read(7).Integer; set => Set(7, new() { Integer = (long)value }); }
        public float Bounce { get => Read(8).X; set => Set(8, new() { X = value }); }
        public Combine2D BounceCombine { get => (Combine2D)Read(9).Integer; set => Set(9, new() { Integer = (long)value }); }
        public bool OneWay { get => Read(10).Integer != 0; set => Set(10, new() { Integer = value ? 1 : 0 }); }
        public Vector2 Direction { get => Vec(Read(11)); set => Set(11, Pack(value)); }
        public float Angle { get => Read(12).X; set => Set(12, new() { X = value }); }
        public float Margin { get => Read(13).X; set => Set(13, new() { X = value }); }
        public float BeltSpeed { get => Read(14).X; set => Set(14, new() { X = value }); }
    }

    public sealed class CircleCollider2D : PhysicsComponent2D
    {
        public float Radius { get => Read(0).X; set => Set(0, new() { X = value }); }
        public bool Enabled { get => Read(1).Integer != 0; set => Set(1, new() { Integer = value ? 1 : 0 }); }
        public Vector2 Offset { get => Vec(Read(2)); set => Set(2, Pack(value)); }
        public int Layer { get => (int)Read(3).Integer; set => Set(3, new() { Integer = (long)value }); }
        public bool Trigger { get => Read(4).Integer != 0; set => Set(4, new() { Integer = value ? 1 : 0 }); }
        public float Friction { get => Read(5).X; set => Set(5, new() { X = value }); }
        public Combine2D FrictionCombine { get => (Combine2D)Read(6).Integer; set => Set(6, new() { Integer = (long)value }); }
        public float Bounce { get => Read(7).X; set => Set(7, new() { X = value }); }
        public Combine2D BounceCombine { get => (Combine2D)Read(8).Integer; set => Set(8, new() { Integer = (long)value }); }
        public bool OneWay { get => Read(9).Integer != 0; set => Set(9, new() { Integer = value ? 1 : 0 }); }
        public Vector2 Direction { get => Vec(Read(10)); set => Set(10, Pack(value)); }
        public float Angle { get => Read(11).X; set => Set(11, new() { X = value }); }
        public float Margin { get => Read(12).X; set => Set(12, new() { X = value }); }
        public float BeltSpeed { get => Read(13).X; set => Set(13, new() { X = value }); }
    }

    public sealed class CapsuleCollider2D : PhysicsComponent2D
    {
        public float Radius { get => Read(0).X; set => Set(0, new() { X = value }); }
        public float Height { get => Read(1).X; set => Set(1, new() { X = value }); }
        public bool Enabled { get => Read(2).Integer != 0; set => Set(2, new() { Integer = value ? 1 : 0 }); }
        public Vector2 Offset { get => Vec(Read(3)); set => Set(3, Pack(value)); }
        public int Layer { get => (int)Read(4).Integer; set => Set(4, new() { Integer = (long)value }); }
        public bool Trigger { get => Read(5).Integer != 0; set => Set(5, new() { Integer = value ? 1 : 0 }); }
        public float Friction { get => Read(6).X; set => Set(6, new() { X = value }); }
        public Combine2D FrictionCombine { get => (Combine2D)Read(7).Integer; set => Set(7, new() { Integer = (long)value }); }
        public float Bounce { get => Read(8).X; set => Set(8, new() { X = value }); }
        public Combine2D BounceCombine { get => (Combine2D)Read(9).Integer; set => Set(9, new() { Integer = (long)value }); }
        public bool OneWay { get => Read(10).Integer != 0; set => Set(10, new() { Integer = value ? 1 : 0 }); }
        public Vector2 Direction { get => Vec(Read(11)); set => Set(11, Pack(value)); }
        public float Angle { get => Read(12).X; set => Set(12, new() { X = value }); }
        public float Margin { get => Read(13).X; set => Set(13, new() { X = value }); }
        public float BeltSpeed { get => Read(14).X; set => Set(14, new() { X = value }); }
    }

    public sealed class PolygonCollider2D : PhysicsComponent2D
    {
        public int PointCount => (int)Read(0).Integer;
        public void SetPoint(int index, Vector2 p) => Set(0, new() { X = p.X, Y = p.Y, Integer = index });
        public void SetPoints(ReadOnlySpan<Vector2> points)
        {
            Set(0, new() { Integer = -1 });
            for (int i = 0; i < points.Length; ++i) SetPoint(i, points[i]);
        }
        public float Accuracy { get => Read(1).X; set => Set(1, new() { X = value }); }
        public bool PerFrame { get => Read(2).Integer != 0; set => Set(2, new() { Integer = value ? 1 : 0 }); }
        public bool Enabled { get => Read(3).Integer != 0; set => Set(3, new() { Integer = value ? 1 : 0 }); }
        public Vector2 Offset { get => Vec(Read(4)); set => Set(4, Pack(value)); }
        public int Layer { get => (int)Read(5).Integer; set => Set(5, new() { Integer = (long)value }); }
        public bool Trigger { get => Read(6).Integer != 0; set => Set(6, new() { Integer = value ? 1 : 0 }); }
        public float Friction { get => Read(7).X; set => Set(7, new() { X = value }); }
        public Combine2D FrictionCombine { get => (Combine2D)Read(8).Integer; set => Set(8, new() { Integer = (long)value }); }
        public float Bounce { get => Read(9).X; set => Set(9, new() { X = value }); }
        public Combine2D BounceCombine { get => (Combine2D)Read(10).Integer; set => Set(10, new() { Integer = (long)value }); }
        public bool OneWay { get => Read(11).Integer != 0; set => Set(11, new() { Integer = value ? 1 : 0 }); }
        public Vector2 Direction { get => Vec(Read(12)); set => Set(12, Pack(value)); }
        public float Angle { get => Read(13).X; set => Set(13, new() { X = value }); }
        public float Margin { get => Read(14).X; set => Set(14, new() { X = value }); }
        public float BeltSpeed { get => Read(15).X; set => Set(15, new() { X = value }); }
    }

    public sealed class EdgeCollider2D : PhysicsComponent2D
    {
        public int PointCount => (int)Read(0).Integer;
        public void SetPoint(int index, Vector2 p) => Set(0, new() { X = p.X, Y = p.Y, Integer = index });
        public void SetPoints(ReadOnlySpan<Vector2> points)
        {
            Set(0, new() { Integer = -1 });
            for (int i = 0; i < points.Length; ++i) SetPoint(i, points[i]);
        }
        public bool Loop { get => Read(1).Integer != 0; set => Set(1, new() { Integer = value ? 1 : 0 }); }
        public bool Enabled { get => Read(2).Integer != 0; set => Set(2, new() { Integer = value ? 1 : 0 }); }
        public Vector2 Offset { get => Vec(Read(3)); set => Set(3, Pack(value)); }
        public int Layer { get => (int)Read(4).Integer; set => Set(4, new() { Integer = (long)value }); }
        public bool Trigger { get => Read(5).Integer != 0; set => Set(5, new() { Integer = value ? 1 : 0 }); }
        public float Friction { get => Read(6).X; set => Set(6, new() { X = value }); }
        public Combine2D FrictionCombine { get => (Combine2D)Read(7).Integer; set => Set(7, new() { Integer = (long)value }); }
        public float Bounce { get => Read(8).X; set => Set(8, new() { X = value }); }
        public Combine2D BounceCombine { get => (Combine2D)Read(9).Integer; set => Set(9, new() { Integer = (long)value }); }
        public bool OneWay { get => Read(10).Integer != 0; set => Set(10, new() { Integer = value ? 1 : 0 }); }
        public Vector2 Direction { get => Vec(Read(11)); set => Set(11, Pack(value)); }
        public float Angle { get => Read(12).X; set => Set(12, new() { X = value }); }
        public float Margin { get => Read(13).X; set => Set(13, new() { X = value }); }
        public float BeltSpeed { get => Read(14).X; set => Set(14, new() { X = value }); }
    }

    public sealed class Area2D : PhysicsComponent2D
    {
        public bool Enabled { get => Read(0).Integer != 0; set => Set(0, new() { Integer = value ? 1 : 0 }); }
        public Vector2 Force { get => Vec(Read(1)); set => Set(1, Pack(value)); }
        public float Damping { get => Read(2).X; set => Set(2, new() { X = value }); }
        public bool OverrideGravity { get => Read(3).Integer != 0; set => Set(3, new() { Integer = value ? 1 : 0 }); }
        public Vector2 Gravity { get => Vec(Read(4)); set => Set(4, Pack(value)); }
        public float Attraction { get => Read(5).X; set => Set(5, new() { X = value }); }
    }

    public sealed class Joint2D : PhysicsComponent2D
    {
        public bool Enabled { get => Read(0).Integer != 0; set => Set(0, new() { Integer = value ? 1 : 0 }); }
        public JointType2D Type { get => (JointType2D)Read(1).Integer; set => Set(1, new() { Integer = (long)value }); }
        public ulong Connected { get => (ulong)Read(2).Integer; set => Set(2, new() { Integer = (long)value }); }
        public Vector2 Anchor { get => Vec(Read(3)); set => Set(3, Pack(value)); }
        public Vector2 OtherAnchor { get => Vec(Read(4)); set => Set(4, Pack(value)); }
        public Vector2 Axis { get => Vec(Read(5)); set => Set(5, Pack(value)); }
        public float Length { get => Read(6).X; set => Set(6, new() { X = value }); }
        public float Hertz { get => Read(7).X; set => Set(7, new() { X = value }); }
        public float Damping { get => Read(8).X; set => Set(8, new() { X = value }); }
        public bool Limits { get => Read(9).Integer != 0; set => Set(9, new() { Integer = value ? 1 : 0 }); }
        public float Lower { get => Read(10).X; set => Set(10, new() { X = value }); }
        public float Upper { get => Read(11).X; set => Set(11, new() { X = value }); }
        public bool Motor { get => Read(12).Integer != 0; set => Set(12, new() { Integer = value ? 1 : 0 }); }
        public float Speed { get => Read(13).X; set => Set(13, new() { X = value }); }
        public float MotorForce { get => Read(14).X; set => Set(14, new() { X = value }); }
        public float BreakForce { get => Read(15).X; set => Set(15, new() { X = value }); }
        public bool Collide { get => Read(16).Integer != 0; set => Set(16, new() { Integer = value ? 1 : 0 }); }
    }

    public sealed class CharacterController2D : PhysicsComponent2D
    {
        public bool Enabled { get => Read(0).Integer != 0; set => Set(0, new() { Integer = value ? 1 : 0 }); }
        public float Radius { get => Read(1).X; set => Set(1, new() { X = value }); }
        public float Height { get => Read(2).X; set => Set(2, new() { X = value }); }
        public float Slope { get => Read(3).X; set => Set(3, new() { X = value }); }
        public float Step { get => Read(4).X; set => Set(4, new() { X = value }); }
        public float Snap { get => Read(5).X; set => Set(5, new() { X = value }); }
        public float Push { get => Read(6).X; set => Set(6, new() { X = value }); }
        public int Layer { get => (int)Read(7).Integer; set => Set(7, new() { Integer = (long)value }); }
        public void Move(Vector2 delta) => PhysicsCalls.Write(Entity.ID, 2003, Pack(delta));
        private PropertyValue State => PhysicsCalls.Read(Entity.ID, 2005);
        public bool IsGrounded => ((int)State.Z & 1) != 0;
        public bool OnWall => ((int)State.Z & 2) != 0;
        public bool OnCeiling => ((int)State.Z & 4) != 0;
        public Vector2 Normal => Vec(State);
        public Entity? Platform => Scene.Resolve((ulong)State.Integer);
    }
}
