using Kans.Interop;
namespace Kans
{
    public class Cloth : Component
    {
        public SettingsList<ClothColliderGroupView> ColliderGroups => new(this, 100, static (o, i) => new(o, i));
        /// <summary>Changing the cloth asset resets particle positions and velocities.</summary>
        public ClothAsset Asset { get => RenderAccess.Read<ClothAsset>(this, 1); set => RenderAccess.Write(this, 1, value); }
        /// <summary>Changing the mesh section resets particle positions and velocities.</summary>
        public uint Section { get => RenderAccess.Read<uint>(this, 2); set => RenderAccess.Write(this, 2, value); }
        /// <summary>Hertz.</summary>
        public float SubstepRate { get => RenderAccess.Read<float>(this, 3); set => RenderAccess.Write(this, 3, System.Math.Clamp(RenderAccess.Finite(value), 1f, 1000f)); }
        public uint MaxSubsteps { get => RenderAccess.Read<uint>(this, 4); set => RenderAccess.Write(this, 4, System.Math.Clamp(RenderAccess.Finite(value), 1u, 1024u)); }
        public uint Iterations { get => RenderAccess.Read<uint>(this, 5); set => RenderAccess.Write(this, 5, System.Math.Clamp(RenderAccess.Finite(value), 1u, 128u)); }
        public float TetherScale { get => RenderAccess.Read<float>(this, 6); set => RenderAccess.Write(this, 6, System.Math.Clamp(RenderAccess.Finite(value), 1f, 10f)); }
        /// <summary>Kilograms.</summary>
        public float ParticleMass { get => RenderAccess.Read<float>(this, 7); set => RenderAccess.Write(this, 7, System.Math.Clamp(RenderAccess.Finite(value), 1e-06f, 100f)); }
        /// <summary>Kilograms per square metre.</summary>
        public float AreaDensity { get => RenderAccess.Read<float>(this, 8); set => RenderAccess.Write(this, 8, System.Math.Clamp(RenderAccess.Finite(value), 0f, 100f)); }
        public float Lift { get => RenderAccess.Read<float>(this, 9); set => RenderAccess.Write(this, 9, System.Math.Clamp(RenderAccess.Finite(value), 0f, 100f)); }
        public float Drag { get => RenderAccess.Read<float>(this, 10); set => RenderAccess.Write(this, 10, System.Math.Clamp(RenderAccess.Finite(value), 0f, 100f)); }
        public Entity? Center { get => Scene.Resolve(RenderAccess.Read<ulong>(this, 11)); set => RenderAccess.Write(this, 11, value?.ID ?? 0); }
        /// <summary>Metres per second.</summary>
        public float LinearInertiaLimit { get => RenderAccess.Read<float>(this, 12); set => RenderAccess.Write(this, 12, System.Math.Clamp(RenderAccess.Finite(value), 0f, 10000f)); }
        /// <summary>Degrees per second.</summary>
        public float AngularInertiaLimit { get => RenderAccess.Read<float>(this, 13); set => RenderAccess.Write(this, 13, System.Math.Clamp(RenderAccess.Finite(value), 0f, 100000f)); }
        /// <summary>Metres.</summary>
        public float TeleportDistance { get => RenderAccess.Read<float>(this, 14); set => RenderAccess.Write(this, 14, System.Math.Clamp(RenderAccess.Finite(value), 0f, 10000f)); }
        /// <summary>Degrees.</summary>
        public float TeleportRotation { get => RenderAccess.Read<float>(this, 15); set => RenderAccess.Write(this, 15, System.Math.Clamp(RenderAccess.Finite(value), 0f, 180f)); }
        /// <summary>Metres.</summary>
        public float Thickness { get => RenderAccess.Read<float>(this, 16); set => RenderAccess.Write(this, 16, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f)); }
        public bool GroundPlane { get => RenderAccess.Read<bool>(this, 17); set => RenderAccess.Write(this, 17, value); }
        /// <summary>Metres.</summary>
        public float GroundHeight { get => RenderAccess.Read<float>(this, 18); set => RenderAccess.Write(this, 18, value); }
        /// <summary>Metres.</summary>
        public float DisableDistance { get => RenderAccess.Read<float>(this, 19); set => RenderAccess.Write(this, 19, System.Math.Clamp(RenderAccess.Finite(value), 0f, 100000f)); }
        public bool SimulateWhenNotVisible { get => RenderAccess.Read<bool>(this, 20); set => RenderAccess.Write(this, 20, value); }
        public float MaxDistanceScale { get => RenderAccess.Read<float>(this, 21); set => RenderAccess.Write(this, 21, System.Math.Clamp(RenderAccess.Finite(value), 0f, 100f)); }
        private PropertyValue Read(int p) => PhysicsCalls.Read(Entity.ID,74,p);
        private void Write(int p,PropertyValue value, [System.Runtime.CompilerServices.CallerMemberName] string name = "") => PhysicsCalls.Write(Entity.ID,74,value,p|1024,property:name);
        /// <summary>Changing this resets particle positions and velocities.</summary>
        public bool Enabled { get => Read(0).Integer!=0; set => Write(0,new(){Integer=value?1:0}); }
        public float GravityScale { get => Read(1).X; set => Write(1,new(){X=value}); }
        public float WindScale { get => Read(2).X; set => Write(2,new(){X=value}); }
        public float InertiaScale { get => Read(3).X; set => Write(3,new(){X=value}); }
        public float StretchCompliance { get => Read(4).X; set => Write(4,new(){X=value}); }
        public float BendCompliance { get => Read(5).X; set => Write(5,new(){X=value}); }
        public float Damping { get => Read(6).X; set => Write(6,new(){X=value}); }
        public float VelocityDrag { get => Read(7).X; set => Write(7,new(){X=value}); }
        public void SetMaxDistanceScale(float scale) => Write(8,new(){X=scale});
        /// <summary>Restores particle positions on the next simulation step and clears their velocities.</summary>
        public void Reset() => PhysicsCalls.Write(Entity.ID,75,default,0);
    }
    public class ClothComponent : Cloth { }
}
