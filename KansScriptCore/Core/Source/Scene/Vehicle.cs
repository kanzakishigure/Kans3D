using Kans.Interop;
namespace Kans
{
    public struct VehicleWheelState
    {
        public bool Grounded;
        public ulong GroundEntityId;
        public Entity GroundEntity => new(GroundEntityId);
        public Vector3 ContactPoint,ContactNormal;
        public float SuspensionCompression,LongitudinalSlip,LateralSlip,AngularSpeed;
    }
    public class Vehicle : Component
    {
        /// <summary>Structural edits rebuild the drivetrain and discard wheel simulation state. Removing a wheel also removes its anti-roll bars. At least one wheel must remain.</summary>
        public SettingsList<VehicleWheelView> Wheels => new(this, 100, static (o, i) => new(o, i));
        /// <summary>Wheel indices must be distinct and valid. Moving wheels updates both indices.</summary>
        public SettingsList<VehicleAntiRollBarView> AntiRollBars => new(this, 200, static (o, i) => new(o, i));
        /// <summary>Editing ratios rebuilds the drivetrain. At least one forward gear must remain.</summary>
        public SettingsList<VehicleGearRatioView> GearRatios => new(this, 300, static (o, i) => new(o, i));
        public SettingsList<VehicleTorqueKeyView> TorqueKeys => new(this, 900, static (o, i) => new(o, i));
        public VehicleDriveModel DriveModel { get => RenderAccess.Read<VehicleDriveModel>(this, 1); set => RenderAccess.Write(this, 1, value); }
        /// <summary>Torque in newton metres. Changes rebuild the drivetrain.</summary>
        public float DirectDriveTorque { get => RenderAccess.Read<float>(this, 2); set => RenderAccess.Write(this, 2, value); }
        public float Ackermann { get => RenderAccess.Read<float>(this, 3); set => RenderAccess.Write(this, 3, System.Math.Clamp(RenderAccess.Finite(value), 0f, 1f)); }
        /// <summary>Peak torque in newton metres. Changes rebuild the drivetrain.</summary>
        public float MaxTorque { get => RenderAccess.Read<float>(this, 4); set => RenderAccess.Write(this, 4, System.Math.Max(0f, RenderAccess.Finite(value))); }
        public float MaxRpm { get => RenderAccess.Read<float>(this, 5); set => RenderAccess.Write(this, 5, System.Math.Max(1f, RenderAccess.Finite(value))); }
        /// <summary>Revolutions per minute. The solver limits idle speed to one below maximum speed.</summary>
        public float IdleRpm { get => RenderAccess.Read<float>(this, 6); set => RenderAccess.Write(this, 6, System.Math.Max(0f, RenderAccess.Finite(value))); }
        public float EngineMomentOfInertia { get => RenderAccess.Read<float>(this, 7); set => RenderAccess.Write(this, 7, System.Math.Max(.001f, RenderAccess.Finite(value))); }
        public float EngineDamping { get => RenderAccess.Read<float>(this, 8); set => RenderAccess.Write(this, 8, System.Math.Max(0f, RenderAccess.Finite(value))); }
        public float ReverseRatio { get => RenderAccess.Read<float>(this, 9); set => RenderAccess.Write(this, 9, System.Math.Min(-.001f, RenderAccess.Finite(value))); }
        public float FinalDrive { get => RenderAccess.Read<float>(this, 10); set => RenderAccess.Write(this, 10, System.Math.Max(.001f, RenderAccess.Finite(value))); }
        /// <summary>Seconds.</summary>
        public float SwitchTime { get => RenderAccess.Read<float>(this, 11); set => RenderAccess.Write(this, 11, System.Math.Max(0f, RenderAccess.Finite(value))); }
        public float UpShiftRatio { get => RenderAccess.Read<float>(this, 12); set => RenderAccess.Write(this, 12, System.Math.Clamp(RenderAccess.Finite(value), .001f, 1f)); }
        /// <summary>The solver limits this ratio to 0.001 below the upshift ratio.</summary>
        public float DownShiftRatio { get => RenderAccess.Read<float>(this, 13); set => RenderAccess.Write(this, 13, System.Math.Clamp(RenderAccess.Finite(value), 0f, .999f)); }
        public float ClutchStrength { get => RenderAccess.Read<float>(this, 14); set => RenderAccess.Write(this, 14, System.Math.Max(0f, RenderAccess.Finite(value))); }
        public VehicleDifferential Differential { get => RenderAccess.Read<VehicleDifferential>(this, 15); set => RenderAccess.Write(this, 15, value); }
        /// <summary>Limited-slip differential torque ratio.</summary>
        public float TorqueBias { get => RenderAccess.Read<float>(this, 16); set => RenderAccess.Write(this, 16, System.Math.Max(1f, RenderAccess.Finite(value))); }
        public VehicleRoadQuery RoadQuery { get => RenderAccess.Read<VehicleRoadQuery>(this, 17); set => RenderAccess.Write(this, 17, value); }
        public uint RoadLayerMask { get => RenderAccess.Read<uint>(this, 18); set => RenderAccess.Write(this, 18, value); }
        public uint LowSpeedSubsteps { get => RenderAccess.Read<uint>(this, 19); set => RenderAccess.Write(this, 19, System.Math.Clamp(RenderAccess.Finite(value), 1u, 16u)); }
        public uint HighSpeedSubsteps { get => RenderAccess.Read<uint>(this, 20); set => RenderAccess.Write(this, 20, System.Math.Clamp(RenderAccess.Finite(value), 1u, 16u)); }
        public float SubstepSpeedThreshold { get => RenderAccess.Read<float>(this, 21); set => RenderAccess.Write(this, 21, value); }
        private PropertyValue Read(int p) => PhysicsCalls.Read(Entity.ID,90,p);
        private void Write(int p,PropertyValue v, [System.Runtime.CompilerServices.CallerMemberName] string name = "") => PhysicsCalls.Write(Entity.ID,90,v,p|1024,property:name);
        public float Throttle {get=>Read(0).X;set=>Write(0,new(){X=value});}
        public float Brake {get=>Read(1).X;set=>Write(1,new(){X=value});}
        /// <summary>Steering from -1 to +1. Positive turns toward local +X, left when driving along +Z.</summary>
        public float Steer {get=>Read(2).X;set=>Write(2,new(){X=value});}
        public float Handbrake {get=>Read(3).X;set=>Write(3,new(){X=value});}
        public int TargetGear {get=>(int)Read(4).Integer;set=>Write(4,new(){Integer=value});}
        public bool AutomaticGearbox {get=>Read(5).Integer!=0;set=>Write(5,new(){Integer=value?1:0});}
        public float ForwardSpeed=>PhysicsCalls.Read(Entity.ID,91).X;
        public float EngineRpm=>PhysicsCalls.Read(Entity.ID,91).Y;
        public float TotalDriveTorque=>PhysicsCalls.Read(Entity.ID,91).Z;
        public int CurrentGear=>(int)PhysicsCalls.Read(Entity.ID,91).Integer;
        public unsafe VehicleWheelState GetWheelState(int index) {
            PropertyValue a=new(){Integer=index},b=new(){Integer=index};Vector3 normal=default;
            PhysicsCalls.Check(InternalCalls.Api.PhysicsCommand(Entity.ID,92,0,&a,&normal,null));
            PhysicsCalls.Check(InternalCalls.Api.PhysicsCommand(Entity.ID,93,0,&b,null,null));
            return new(){Grounded=a.W!=0,GroundEntityId=(ulong)a.Integer,ContactPoint=PhysicsCalls.V(a),ContactNormal=normal,SuspensionCompression=b.X,LongitudinalSlip=b.Y,LateralSlip=b.Z,AngularSpeed=b.W};
        }
    }
}
