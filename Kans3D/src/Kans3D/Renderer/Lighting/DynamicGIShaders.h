#pragma once
namespace Kans::GIShaders
{
    constexpr auto Common   = R"(
#define KANS_GI_UPDATE
#include <Kans3D/IrradianceVolumes.glsl>
layout(push_constant) uniform Params {
    mat4 rotation;
    vec4 sun, power, settings;
    ivec4 limits;
};
layout(set=0,binding=5,std430) readonly buffer Jobs { ivec4 jobs[]; };
struct Ray { vec4 direction; vec4 light; };
layout(set=0,binding=6,std430) buffer Results { Ray rays[]; };
#ifdef KANS_PIPELINE
int job=int(gl_LaunchIDEXT.y), lane=int(gl_LaunchIDEXT.x);
#else
int job=int(gl_WorkGroupID.x);
int lane=int(gl_LocalInvocationIndex);
#endif
ivec4 task=jobs[job];
KansVolume grid=kansVolumes.records[task.w];
int id=KansProbeIndex(grid,task.xyz);
int firstRay=job*limits.x;
)";
    constexpr auto HitLighting = R"(
layout(set=0,binding=0) uniform accelerationStructureEXT scene;
layout(set=0,binding=4,std430) readonly buffer Normals { mat4 normals[]; };
struct Light { vec4 positionRange, directionCone, energy, shadow; };
layout(set=0,binding=7,std430) readonly buffer Lighting { Light lights[]; };
#ifdef GI_SKY
layout(set=0,binding=8) uniform samplerCube sky;
#endif
#ifdef GI_MAPS
layout(set=0,binding=9,std430) readonly buffer ShadowData {
    mat4 cascades[4],spots[64];
    vec4 rects[64],cameraDepth,splits;
};
layout(set=0,binding=10) uniform sampler2DShadow cascadeAtlas;
layout(set=0,binding=11) uniform sampler2DShadow spotAtlas;
layout(set=0,binding=12) uniform samplerCubeShadow point0;
layout(set=0,binding=13) uniform samplerCubeShadow point1;
layout(set=0,binding=14) uniform samplerCubeShadow point2;
layout(set=0,binding=15) uniform samplerCubeShadow point3;
float mapVisibility(int k,vec3 p) {
    vec4 clip,rect;
    if(k<0) {
        float depth=dot(cameraDepth,vec4(p,1));
        int c=0;
        while(c<limits.w && depth>splits[c]) ++c;
        if(c==limits.w) return -1.;
        clip=cascades[c]*vec4(p,1);
        rect=vec4(.5*vec2(c&1,c>>1),.5,.5);
    } else {
        Light light=lights[job*limits.y+k];
        if(light.shadow.x<0.) return -1.;
        int slot=int(light.shadow.x);
        if(light.shadow.y>0.) {
            vec3 d=p-light.positionRange.xyz;
            float ref=length(d)/light.shadow.y-light.shadow.z;
            if(ref>1.) return -1.;
            if(slot==0) return texture(point0,vec4(d,ref));
            if(slot==1) return texture(point1,vec4(d,ref));
            if(slot==2) return texture(point2,vec4(d,ref));
            return texture(point3,vec4(d,ref));
        }
        rect=rects[slot];
        clip=spots[slot]*vec4(p,1);
    }
    if(clip.w<=0.) return -1.;
    vec3 q=clip.xyz/clip.w;
    q.xy=q.xy*.5+.5;
    if(any(lessThan(q,vec3(0)))||any(greaterThan(q,vec3(1)))) return -1.;
    vec3 uv=vec3(rect.xy+q.xy*rect.zw,q.z-.00001);
    return k<0?textureLod(cascadeAtlas,uv,0.):textureLod(spotAtlas,uv,0.);
}
#endif
vec3 normalAt(KansGeometry g,uint i) {
    uint b=(g.normalStride/4u)*KansVertex(g,i);
    return vec3(g.normals.values[b],g.normals.values[b+1],g.normals.values[b+2]);
}
vec3 shade(KansRayHit h,vec3 p,vec3 d) {
#ifdef PROBE_PAYLOAD
    vec2 zn=unpackHalf2x16(kansPayload.baseZnx);
    vec2 et=unpackHalf2x16(kansPayload.emissionZtx);
    vec3 n=normalize(vec3(zn.y,unpackHalf2x16(kansPayload.normalYZ)));
    vec3 emission=vec3(unpackHalf2x16(kansPayload.emissionXY),et.x);
    vec3 backlight=vec3(et.y,unpackHalf2x16(kansPayload.transmissionYZ));
#else
    KansSurface material=KansUnpackSurface(kansPayload.value);
    vec3 n=normalize(material.Normal), emission=material.Emission;
    vec3 backlight=material.Transmission;
#endif
    vec3 lit=vec3(0);
    for(int k=-1;k<limits.y;++k) {
        uint layers=floatBitsToUint(k<0?sun.w:lights[job*limits.y+k].shadow.w);
        if((layers&kansPayload.renderLayers)==0u) continue;
        vec3 l=-sun.xyz, energy=power.rgb;
        float dist=1e5;
        if(k>=0) {
            Light a=lights[job*limits.y+k];
            l=a.positionRange.xyz-p;
            dist=max(.001,length(l));
            l/=dist;
            float fade=max(0.,1.-pow(dist/a.positionRange.w,4.));
            energy=a.energy.rgb*(fade*fade/max(.01,dist*dist));
            if(a.directionCone.w<0.) {
                float facing=dot(a.directionCone.xyz,l);
                energy*=a.energy.w>0.?abs(facing):max(facing,0.);
            }
            if(a.directionCone.w>0.)
                energy*=smoothstep(a.directionCone.w,a.energy.w,dot(-l,a.directionCone.xyz));
        }
        bool through=dot(n,l)<0. && any(greaterThan(backlight,vec3(0)));
        vec3 offsetNormal=through?-n:n;
        energy*=max(0.,dot(offsetNormal,l));
        if(!any(greaterThan(energy,vec3(0))) || dist<=.005) continue;
        float visibility=-1.;
#ifdef GI_MAPS
        visibility=mapVisibility(k,p+offsetNormal*.002);
#endif
        if(visibility<0.) visibility=KansAnyHit(scene,11u,p+offsetNormal*.002,.001,l,dist-.003)?0.:1.;
        if(through) emission+=backlight*energy*(visibility*.318309886);
        else lit+=energy*(visibility*.318309886);
    }
#ifdef KANS_REFLECTION
    lit+=KansVolumeIrradiance(p,n,-d);
    emission+=.04*KansProbeSpecular(p,reflect(d,n),1.);
#else
    if(limits.z!=0) {
        vec4 prev=KansDynamic(grid,(grid.inverseBasis*vec4(p,1)).xyz,n,n*grid.sampling.z-d*grid.sampling.w,power.w);
        if(prev.w>0.) lit+=prev.rgb/prev.w;
    }
#endif
#ifdef KANS_HIT_LIGHTING
    // Visibility uses payload zero, so the packed hit remains available.
    // Explicit half lanes avoid a red/green reversal observed on NVIDIA 617.14.
#ifdef PROBE_PAYLOAD
    uvec2 packedBase=uvec2(kansPayload.baseXY,kansPayload.baseZnx);
#else
    uvec2 packedBase=kansPayload.value.a.xy;
#endif
    vec3 base=vec3(unpackHalf2x16(packedBase.x & 0xffffu).x,
                   unpackHalf2x16(packedBase.x >> 16u).x,unpackHalf2x16(packedBase.y).x);
#endif
    return emission+base*lit;
}
)";
    constexpr auto Trace = R"(
void main() {
    vec3 cell=(vec3(task.xyz)-.5*vec3(grid.gridOrder.xyz-1))*grid.extentSpacing.w;
    vec3 origin=(grid.basis*vec4(cell,1)).xyz+KansState(id).xyz;
    float limit=settings.x>0.?settings.x:1.5*length(vec3(grid.gridOrder.xyz))*grid.extentSpacing.w;
    {
        // Eight golden-angle steps are close to three full turns. Transpose
        // complete 8x8 blocks to keep adjacent launches pointing together.
        int start=lane & ~63;
        int i=start+64<=limits.x ? start+(lane%8)*8+(lane%64)/8 : lane;
        float z=1.-(2.*i+1.)/limits.x, a=2.39996323*i;
        vec3 d=mat3(rotation)*vec3(sqrt(max(0.,1.-z*z))*vec2(cos(a),sin(a)),z);
        KansRayHit h;
        vec3 value=vec3(0);
        float t=limit;
        bool found=KansClosestHit(scene,0x07u,origin,.001,d,limit,0u,h);
        if(found) {
            t=h.frontFace?h.t:-h.t;
            if(h.frontFace) value=shade(h,origin+d*t,d);
        }
#ifdef GI_SKY
        else {
            // (4 pi / ray count) / (4 pi / cube texel count).
            float side=float(textureSize(sky,0).x);
            float lod=.5*log2(6.*side*side/float(limits.x));
            vec3 rotated=vec3(settings.z*d.x-settings.w*d.z,d.y,settings.w*d.x+settings.z*d.z);
            value=textureLod(sky,rotated,lod).rgb;
        }
#endif
        rays[firstRay+i]=Ray(vec4(d,t),vec4(value,float(found)));
    }
}
)";
    constexpr auto Blend    = R"(
layout(local_size_x=256) in;
shared Ray cache[512];
shared float history;
shared vec3 previousLight[64];
void main() {
    for(int i=lane;i<limits.x;i+=256) cache[i]=rays[firstRay+i];
    // Fetch the previous interior in parallel, then reduce in texel order.
    if(lane<64 && KansState(id).w>0.) {
        int b=KansTile(id,false)+2*(11+lane%8+lane/8*10);
        vec3 rgb=KansTexel(b,false);
        if(KansSkyWords()!=0 && power.w>0.) rgb+=power.w*KansTexel(b+kansVolumes.header.y*200,false);
        previousLight[lane]=rgb;
    }
    barrier();
    if(lane==0) {
        history=0.;
        float state=KansState(id).w;
        if(state>0.) {
            vec3 mean=vec3(0);
            for(int i=0;i<limits.x;++i) mean+=cache[i].light.rgb*(cache[i].light.w==0.?power.w:1.);
            float current=length(mean)/limits.x;
            vec3 previous=vec3(0);
            float old=0.;
            for(int i=0;i<64;++i) {
                vec3 rgb=previousLight[i];
                previous+=rgb;
                old+=length(rgb)/64.;
            }
            // Equal-energy hue changes evade the intensity test. Positive state
            // remains active. 12..8 spend five updates at higher blend weight,
            // then 7..2 require six settled updates before another burst.
            float scale=length(previous)*length(mean);
            bool changed=scale>1e-5 && dot(previous,mean)<.9*scale;
            if(state==1. && changed) state=12.;
            bool boost=state>7.;
            if(state>1.) {
                state=boost || !changed ? state-1. : 7.;
                kansVolumes.atlas[4*id+3]=floatBitsToUint(state);
            }
            history=boost || abs(current-old)>.25*max(current,old)?min(.55,settings.y):settings.y;
        }
    }
    barrier();
    for(int k=lane;k<320;k+=256) {
        bool moments=k>=64;
        int side=moments?16:8;
        int index=moments?k-64:k;
        ivec2 xy=ivec2(index%side,index/side);
        vec2 uv=(vec2(xy)+.5)*2./side-1.;
        vec3 d=vec3(uv,1.-abs(uv.x)-abs(uv.y));
        if(d.z<0.) d.xy=KansFold(d.xy);
        d=normalize(d);
        vec3 sum=vec3(0), skySum=vec3(0);
        float total=0., misses=0.;
        for(int i=0;i<limits.x;++i) {
            Ray r=cache[i];
            float w=max(0.,dot(d,r.direction.xyz));
            if(moments) {
                w=pow(w,32.);
                float t=min(abs(r.direction.w),255.);
                sum.xy+=w*vec2(t,t*t);
            } else if(r.light.w==0.) {
                skySum+=w*r.light.rgb;
                misses+=w;
            } else sum+=w*r.light.rgb;
            total+=w;
        }
        float weight=total>1e-10?total:1e-10;
        vec3 value=clamp(sum/weight,vec3(0),vec3(65504));
        int stride=moments?1:2;
        int start=KansTile(id,moments);
        ivec2 p=xy+1;
        int b=start+stride*(p.x+p.y*(side+2));
        if(history>0.) value=mix(value,KansTexel(b,moments),history);
        // Misses and hits use the same solid angle, history and seam layout.
        bool storeSky=!moments && KansSkyWords()!=0;
        int skyOffset=kansVolumes.header.y*200;
        vec3 skyValue=clamp(skySum/weight,vec3(0),vec3(65504));
        if(storeSky && history>0.) skyValue=mix(skyValue,KansTexel(b+skyOffset,false),history);
        float skyFraction=misses/weight;
        if(!moments && history>0.)
            skyFraction=mix(skyFraction,unpackHalf2x16(kansVolumes.atlas[b+1]).y,history);
        // Reflect along each seam. Corners map to the opposite corner.
        for(int j=0;j<4;++j) {
            ivec2 dst=p;
            if((j&1)!=0) {
                if(p.x!=1 && p.x!=side) continue;
                dst=ivec2(p.x==1?0:side+1,side+1-p.y);
            }
            if((j&2)!=0) {
                if(p.y!=1 && p.y!=side) continue;
                dst=ivec2(side+1-p.x,p.y==1?0:side+1);
            }
            if(j==3) dst=ivec2(p.x==1?side+1:0,p.y==1?side+1:0);
            int outIndex=start+stride*(dst.x+dst.y*(side+2));
            kansVolumes.atlas[outIndex]=packHalf2x16(value.xy);
            if(!moments) kansVolumes.atlas[outIndex+1]=packHalf2x16(vec2(value.z,skyFraction));
            if(storeSky) {
                kansVolumes.atlas[outIndex+skyOffset]=packHalf2x16(skyValue.xy);
                kansVolumes.atlas[outIndex+skyOffset+1]=packHalf2x16(vec2(skyValue.z,0));
            }
        }
    }
}
)";
    constexpr auto Relocate = R"(
layout(local_size_x=1) in;
void main() {
    vec3 offset=KansState(id).xyz;
    float spacing=grid.extentSpacing.w;
    int back=0;
    bool nearby=false;
    vec4 closest=vec4(0,0,0,1e10);
    for(int i=0;i<limits.x;++i) {
        Ray r=rays[firstRay+i];
        if(r.direction.w<0.) {
            ++back;
            if(-r.direction.w<closest.w) closest=vec4(r.direction.xyz,-r.direction.w);
        } else if(r.light.w>0. && r.direction.w<1.7321*spacing) nearby=true;
    }
    float state=nearby?max(1.,KansState(id).w):-1.;
    if(back*4>limits.x) {
        vec3 moved=offset+closest.xyz*(closest.w+.05*spacing);
        if(length(moved)<=.45*spacing) {
            offset=moved;
            state=0.;
        } else state=-2.; // Inside geometry, even the sky estimate is invalid.
    }
    uvec4 bits=floatBitsToUint(vec4(offset,state));
    for(int i=0;i<4;++i) kansVolumes.atlas[4*id+i]=bits[i];
}
)";
} // namespace Kans::GIShaders
