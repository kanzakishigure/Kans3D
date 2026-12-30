using System;
using System.Text;
using Kans.Interop;
namespace Kans
{
    public class ParticleSystem : Component
    {
        public SpriteLighting Lighting { get => RenderAccess.Read<SpriteLighting>(this, 53); set => RenderAccess.Write(this, 53, value); }
        public uint? SeedOverride
        {
            get { long value = RenderAccess.Read<long>(this, 50); return value < 0 ? null : (uint)value; }
            set => RenderAccess.Write(this, 50, value.HasValue ? (long)value.Value : -1L);
        }
        public Bounds? FixedBounds
        {
            get => RenderAccess.Read<bool>(this, 51) ? RenderAccess.Read<Bounds>(this, 52) : null;
            set
            {
                if (value.HasValue) RenderAccess.Write(this, 52, value.Value);
                else RenderAccess.Write(this, 51, false);
            }
        }
        public VfxSystemAsset System { get => RenderAccess.Read<VfxSystemAsset>(this, 1); set => RenderAccess.Write(this, 1, value); }
        public bool AutoActivate { get => RenderAccess.Read<bool>(this, 2); set => RenderAccess.Write(this, 2, value); }
        public bool Loop { get => RenderAccess.Read<bool>(this, 3); set => RenderAccess.Write(this, 3, value); }
        public bool Prewarm { get => RenderAccess.Read<bool>(this, 4); set => RenderAccess.Write(this, 4, value); }
        public bool RandomSeed { get => RenderAccess.Read<bool>(this, 5); set => RenderAccess.Write(this, 5, value); }
        public float TimeScale { get => RenderAccess.Read<float>(this, 6); set => RenderAccess.Write(this, 6, global::System.Math.Max(0, RenderAccess.Finite(value))); }
        public uint FieldLayer { get => RenderAccess.Read<uint>(this, 7); set => RenderAccess.Write(this, 7, global::System.Math.Clamp(RenderAccess.Finite(value), 0u, 31u)); }
        public bool KillUnderCover { get => RenderAccess.Read<bool>(this, 8); set => RenderAccess.Write(this, 8, value); }
        public uint CollisionMask { get => RenderAccess.Read<uint>(this, 9); set => RenderAccess.Write(this, 9, value); }
        internal static unsafe PropertyValue Call(ulong entity,int op,PropertyValue value=default,string? name=null,int type=0)
        {
            if(name?.Contains('\0')==true)throw new ArgumentException("VFX name cannot contain NUL.",nameof(name));
            byte[]? bytes=name==null?null:Encoding.UTF8.GetBytes(name+"\0");
            int result;fixed(byte* text=bytes)result=InternalCalls.Api.VfxCommand(entity,op,type,text,&value,null);
            if(result==-2)throw new ArgumentException("VFX user parameter type mismatch: "+name);
            if(result<0)throw new ArgumentException("Unknown VFX name or invalid value: "+name);
            if(result==0)throw new InvalidOperationException("VFX system is unavailable.");
            return value;
        }
        public void Activate(bool reset=true)=>Call(Entity.ID,0,new(){Integer=reset?1:0});
        public void Deactivate()=>Call(Entity.ID,1);
        public void DeactivateImmediate()=>Call(Entity.ID,2);
        public void Pause()=>Call(Entity.ID,3);
        public void Resume()=>Call(Entity.ID,4);
        public bool IsActive=>Call(Entity.ID,5).Integer!=0;
        public bool IsComplete=>Call(Entity.ID,6).Integer!=0;
        // GPU particle counts arrive asynchronously, normally one or two retired frames later.
        public uint ParticleCount=>(uint)Call(Entity.ID,7).Integer;
        public void Emit(string emitterName,uint count)=>Call(Entity.ID,8,new(){Integer=count},emitterName);
        /// <summary>Override particle materials on this particle system. Pass default to restore.</summary>
        public void SetMaterial(MaterialAsset material) => Call(Entity.ID, 12, default, material.Handle.ToString());
        /// <summary>Override a material sampler on this effect. Pass default to restore it.</summary>
        public unsafe void SetTexture(string name, TextureAsset picture)
        {
            PropertyValue value = default;
            *(AssetHandle*)&value = picture.Handle;
            Call(Entity.ID, 13, value, name);
        }
        public void SetFloat(string name,float value)=>Call(Entity.ID,10,new(){X=value},name,0);
        public float GetFloat(string name)=>Call(Entity.ID,11,default,name,0).X;
        public void SetInt(string name,int value)=>Call(Entity.ID,10,new(){Integer=value},name,4);
        public int GetInt(string name)=>(int)Call(Entity.ID,11,default,name,4).Integer;
        public void SetBool(string name,bool value)=>Call(Entity.ID,10,new(){Integer=value?1:0},name,5);
        public bool GetBool(string name)=>Call(Entity.ID,11,default,name,5).Integer!=0;
        public void SetVector2(string name,Vector2 value)=>Call(Entity.ID,10,new(){X=value.X,Y=value.Y},name,1);
        public Vector2 GetVector2(string name){var v=Call(Entity.ID,11,default,name,1);return new(v.X,v.Y);}
        public void SetVector3(string name,Vector3 value)=>Call(Entity.ID,10,new(){X=value.X,Y=value.Y,Z=value.Z},name,2);
        public Vector3 GetVector3(string name){var v=Call(Entity.ID,11,default,name,2);return new(v.X,v.Y,v.Z);}
        public void SetVector4(string name,Vector4 value)=>Call(Entity.ID,10,new(){X=value.X,Y=value.Y,Z=value.Z,W=value.W},name,3);
        public Vector4 GetVector4(string name){var v=Call(Entity.ID,11,default,name,3);return new(v.X,v.Y,v.Z,v.W);}
        public void SetColor(string name,Vector4 value)=>Call(Entity.ID,10,new(){X=value.X,Y=value.Y,Z=value.Z,W=value.W},name,6);
        public Vector4 GetColor(string name){var v=Call(Entity.ID,11,default,name,6);return new(v.X,v.Y,v.Z,v.W);}
    }
    public static class Vfx
    {
        public static Entity SpawnSystemAtLocation(VfxSystemAsset asset, Vector3 position, Quaternion rotation, bool autoDestroy = true) =>
            SpawnSystemAtLocation(asset.Handle.ToString(), position, rotation, autoDestroy);
        public static unsafe Entity SpawnSystemAtLocation(string asset,Vector3 position,Quaternion rotation,bool autoDestroy=true)
        {
            if(asset==null||asset.Contains('\0'))throw new ArgumentException("Invalid VFX asset ID.",nameof(asset));
            var bytes=Encoding.UTF8.GetBytes(asset+"\0");PropertyValue value=new(){X=position.X,Y=position.Y,Z=position.Z};PropertyValue second=new(){X=rotation.X,Y=rotation.Y,Z=rotation.Z,W=rotation.W,Integer=autoDestroy?1:0};
            int result;fixed(byte* text=bytes)result=InternalCalls.Api.VfxCommand(0,100,0,text,&value,&second);
            if(result<=0)throw new ArgumentException("VFX system is unavailable or invalid: "+asset);
            return new Entity((ulong)value.Integer);
        }
    }
}
