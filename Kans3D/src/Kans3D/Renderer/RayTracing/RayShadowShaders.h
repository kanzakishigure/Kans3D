#pragma once
namespace Kans::RayShadowShaders
{
    constexpr char Common[] = R"(
layout(local_size_x=8,local_size_y=8) in;
struct Light {
    vec4 positionRange, directionCone, rightWidth, upHeight;
    vec4 settings; // kind, source radius (tan for sun), normal offset, distance limit
    ivec4 history;
};
layout(set=0,binding=4,std430) readonly buffer Lights { Light lights[]; };
layout(set=0,binding=5) uniform sampler2D Depth;
layout(set=0,binding=6) uniform sampler2D Normal;
layout(push_constant) uniform Camera { mat4 inverseVP; vec4 eye; ivec4 params; };
// Low 16 bits retain the exact half visibility, next 5 encode age 1..32.
// Width code 0 is invalid. Preserve 1/64 pixel steps up to 16 pixels
// (the spatial kernel saturates by then), then 1/16 through 64 pixels.
uint encodeHistory(float value,float age,float width) {
    uint code=width<0.?0u:1u+uint(round(min(width,16.)*64.+max(width-16.,0.)*16.));
    return packHalf2x16(vec2(value,0)) | (uint(age-1.)<<16) | (code<<21);
}
float historyWidth(uint data) {
    int q=int(data>>21)-1;
    return q<0?-1.:float(min(q,1024))/64.+float(max(q-1024,0))/16.;
}
vec3 decode(vec2 v) {
    vec2 f=v*2-1; vec3 n=vec3(f,1-abs(f.x)-abs(f.y));
    float t=clamp(-n.z,0,1); n.xy+=mix(vec2(t),vec2(-t),greaterThanEqual(n.xy,vec2(0)));
    return normalize(n);
}
vec3 position(ivec2 p,float d) {
    vec2 uv=(vec2(p)+.5)/textureSize(Depth,0);
    vec4 h=inverseVP*vec4(uv*2-1,d,1);
    return h.xyz/h.w;
}
float footprint(ivec2 p,float d,vec3 P) {
    return max(length(position(p+ivec2(1,0),d)-P),1e-6);
}
)";
    constexpr char Trace[] = R"(
layout(set=0,binding=0) uniform accelerationStructureEXT scene;
layout(set=0,binding=1,r16f) uniform writeonly image2DArray Mask;
layout(set=0,binding=7,r16f) uniform writeonly image2DArray Width;
layout(set=0,binding=8,std430) buffer Counter { uint rays; };
const float tau=6.283185307;
vec2 disk(vec2 u) { return sqrt(u.x)*vec2(cos(tau*u.y),sin(tau*u.y)); }
#ifndef KANS_PIPELINE
shared uint groupRays;
#endif
void tracePixel() {
    ivec3 p=ivec3(gl_GlobalInvocationID);
    if(any(greaterThanEqual(p,imageSize(Mask)))) return;
    vec4 nr=texelFetch(Normal,p.xy,0);
    float d=texelFetch(Depth,p.xy,0).r;
    Light l=lights[p.z];
    int kind=int(l.settings.x);
    vec3 P=position(p.xy,d);
    vec3 delta=l.positionRange.xyz-P;
    float dist=length(delta);
    if(d>=1 || (nr.a!=1 && nr.a!=3) || (kind!=0 && (dist<1e-5 ||
       (l.positionRange.w>0 && dist>l.positionRange.w) ||
       (kind==2 && dot(-delta/dist,l.directionCone.xyz)<l.directionCone.w)))) {
        imageStore(Mask,p,vec4(1)); imageStore(Width,p,vec4(-1)); return;
    }
    vec3 N=decode(nr.xy);
    float pixel=footprint(p.xy,d,P);
    if(nr.a==3 && dot(N,kind==0 ? -l.directionCone.xyz : delta)<0.) N=-N;
    precise vec3 origin=P+N*max(0.00005*max(1.,length(P-eye.xyz)),min(.25*pixel,l.settings.z));
    vec3 axis=kind==0 ? -l.directionCone.xyz : normalize(l.positionRange.xyz-origin);
    vec3 T=normalize(cross(axis,abs(axis.z)<.9?vec3(0,0,1):vec3(0,1,0)));
    vec3 B=cross(axis,T);
    precise vec2 seed=fract(vec2(dot(vec3(p),vec3(.06711056,.00583715,.413)),
                         dot(vec3(p),vec3(.75487766,.56984029,.317))));
    seed=fract(52.9829189*seed);
    float blocked=0, width=0;
    for(int i=0;i<params.y;++i) {
        vec2 u=fract(seed+vec2(.754877666,.569840296)*float(params.x*params.y+i));
        vec2 q=disk(u);
        float radius=l.settings.y;
        vec3 ray;
        if(kind==0) ray=axis+radius*(T*q.x+B*q.y);
        else {
            vec3 offset;
            if(kind<=2) {
                // Sample the solid angle subtended by the sphere.
                float cosine=sqrt(max(0.,1.-pow(min(radius/dist,1.),2.)));
                float z=mix(1.,cosine,u.x);
                vec3 dir=axis*z+sqrt(max(0.,1.-z*z))*(T*cos(tau*u.y)+B*sin(tau*u.y));
                offset=(dir-axis)*length(l.positionRange.xyz-origin);
            } else {
                if(kind==3) q=u*2-1;
                offset=l.rightWidth.xyz*l.rightWidth.w*q.x+l.upHeight.xyz*l.upHeight.w*q.y;
            }
            ray=l.positionRange.xyz+offset-origin;
        }
        float limit=kind==0 ? l.settings.w : min(length(ray),l.settings.w);
#ifdef KANS_PIPELINE
        // Only the denoiser consumes penumbra width. An unfiltered soft
        // sample needs the same binary visibility as a hard shadow.
        if(radius==0. || params.w==0) {
            if(KansAnyHit(scene,0x03u,origin,0.,normalize(ray),limit)) blocked++;
            continue;
        }
#endif
        float hit;
        if(KansAnyHit(scene,0x03u,origin,0.,normalize(ray),limit,hit)) {
            blocked++;
            width+=min(64.,hit*radius/(pixel*(kind==0 ? 1. : max(.001,dist-hit))));
        }
    }
#ifdef KANS_PIPELINE
    atomicAdd(rays,uint(params.y));
#else
    atomicAdd(groupRays,uint(params.y));
#endif
    imageStore(Mask,p,vec4(1.-blocked/params.y));
    imageStore(Width,p,vec4(width/max(blocked,1.)));
}
void main() {
#ifdef KANS_PIPELINE
    tracePixel();
#else
    if(gl_LocalInvocationIndex==0) groupRays=0;
    barrier();
    tracePixel();
    barrier();
    if(gl_LocalInvocationIndex==0 && groupRays!=0) atomicAdd(rays,groupRays);
#endif
}
)";
    constexpr char Temporal[] = R"(
layout(set=0,binding=10,std140) uniform PreviousCamera { mat4 oldInverseVP; vec4 jitter; };
layout(set=0,binding=0) uniform sampler2DArray Raw;
layout(set=0,binding=1) uniform sampler2DArray Width;
layout(set=0,binding=2) uniform sampler2D Velocity;
layout(set=0,binding=3) uniform usampler2DArray Previous;
layout(set=0,binding=7) uniform sampler2D OldSurface;
layout(set=0,binding=8,r32ui) uniform writeonly uimage2DArray History;
layout(set=0,binding=9,rgba16f) uniform writeonly image2D Surface;
void main() {
    ivec3 p=ivec3(gl_GlobalInvocationID);
    ivec2 extent=textureSize(Depth,0);
    if(any(greaterThanEqual(p.xy,extent))) return;
    float d=texelFetch(Depth,p.xy,0).r;
    vec3 P=position(p.xy,d);
    vec2 n=texelFetch(Normal,p.xy,0).rg;
    // Split depth so distant surfaces retain full reprojection precision.
    if(p.z==0) {
        float high=unpackHalf2x16(packHalf2x16(vec2(d,0))).x;
        imageStore(Surface,p.xy,vec4(n,high,(d-high)*2048.));
    }
    float value=texelFetch(Raw,p,0).r;
    float width=texelFetch(Width,p,0).r;
    float age=1.;
    int slice=lights[p.z].history.x;
    if(width>=0 && slice>=0) {
        vec2 uv=(vec2(p.xy)+.5)/extent+texelFetch(Velocity,p.xy,0).rg+jitter.xy;
        ivec2 prev=ivec2(floor(uv*extent));
        if(all(greaterThanEqual(prev,ivec2(0))) && all(lessThan(prev,extent))) {
            vec4 old=texelFetch(OldSurface,prev,0);
            old.z+=old.w/2048.;
            uint data=texelFetch(Previous,ivec3(prev,slice),0).r;
            vec3 h=vec3(unpackHalf2x16(data).x,1u+((data>>16)&31u),historyWidth(data));
            vec4 prevP=oldInverseVP*vec4((vec2(prev)+.5)/extent*2.-1.,old.z,1);
            if(old.z<1 && h.z>=0 && dot(decode(n),decode(old.xy))>.92 &&
               length(prevP.xyz/prevP.w-P)<1.75*footprint(p.xy,d,P)) {
                float mean=0.;
                for(int y=-1;y<=1;y++) for(int x=-1;x<=1;x++)
                    mean+=texelFetch(Raw,ivec3(clamp(p.xy+ivec2(x,y),ivec2(0),extent-1),p.z),0).x/9.;
                float sigma=sqrt(max(0.,mean*(1.-mean)));
                float span=2.*sigma+min(.35,.04*h.z);
                age=min(32.,h.y+1.);
                value=mix(clamp(h.x,mean-span,mean+span),value,1./age);
                width=max(width,h.z*.9);
            }
        }
    }
    imageStore(History,p,uvec4(encodeHistory(value,age,width)));
}
)";
    constexpr char Spatial[] = R"(
layout(set=0,binding=0) uniform sampler2DArray InputMask;
layout(set=0,binding=1) uniform usampler2DArray History;
layout(set=0,binding=2,r16f) uniform writeonly image2DArray Result;
void main() {
    ivec3 p=ivec3(gl_GlobalInvocationID);
    ivec2 extent=textureSize(Depth,0);
    if(any(greaterThanEqual(p.xy,extent))) return;
    uint data=texelFetch(History,p,0).r;
    float radius=historyWidth(data);
    if(radius<0.) { imageStore(Result,p,vec4(1)); return; }
    float v=params.z==0?unpackHalf2x16(data).x:texelFetch(InputMask,p,0).r;
    for(int y=-1;y<=1;y++) for(int x=-1;x<=1;x++)
        radius=max(radius,historyWidth(texelFetch(History,ivec3(clamp(p.xy+ivec2(x,y),ivec2(0),extent-1),p.z),0).r));
    if(radius<.6) { imageStore(Result,p,vec4(v)); return; }
    float stepSize=clamp(radius*(params.z==0?.16:.32),1.,params.z==0?2.:5.);
    vec3 N=decode(texelFetch(Normal,p.xy,0).xy);
    float d=texelFetch(Depth,p.xy,0).x;
    vec3 P=position(p.xy,d);
    float scale=footprint(p.xy,d,P);
    float total=1.;
    for(int y=-2;y<=2;y++) for(int x=-2;x<=2;x++) {
        ivec3 q=p+ivec3(round(vec2(x,y)*stepSize),0);
        if((x==0 && y==0) || any(lessThan(q.xy,ivec2(0))) || any(greaterThanEqual(q.xy,extent))) continue;
        vec3 normal=decode(texelFetch(Normal,q.xy,0).xy);
        vec3 Q=position(q.xy,texelFetch(Depth,q.xy,0).x);
        float w=exp(-.5*float(x*x+y*y)-abs(dot(Q-P,N))/scale*4.)*pow(max(dot(normal,N),0.),32.);
        v+=(params.z==0?unpackHalf2x16(texelFetch(History,q,0).r).x:texelFetch(InputMask,q,0).r)*w;
        total+=w;
    }
    imageStore(Result,p,vec4(v/total));
}
)";
}
