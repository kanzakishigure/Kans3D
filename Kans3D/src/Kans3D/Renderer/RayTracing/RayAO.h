#pragma once
namespace Kans::RayAOShaders
{
    inline constexpr char Common[] = R"(
layout(local_size_x=8,local_size_y=8) in;
layout(set=0,binding=4,std140) uniform Params {
    mat4 inverseProjection; mat4 view; mat4 inverseView; mat4 previousView;
    vec4 search; vec4 temporal;
} p;
layout(set=0,binding=5) uniform sampler2D Depth;
layout(set=0,binding=6) uniform sampler2D Normal;
layout(set=0,binding=7) uniform sampler2D Raw;
layout(set=0,binding=8) uniform sampler2D History;
layout(set=0,binding=9) uniform sampler2D Velocity;
#ifdef BENT
#define AO_FORMAT rgba16f
#else
#define AO_FORMAT rg16f
#endif
layout(set=0,binding=10,AO_FORMAT) uniform writeonly image2D Result;
vec2 foldOct(vec2 v) { return (1-abs(v.yx))*mix(vec2(-1),vec2(1),greaterThanEqual(v,vec2(0))); }
vec2 encodeBent(vec3 v) {
    v/=max(dot(abs(v),vec3(1)),1e-7);
    return v.z<0 ? foldOct(v.xy) : v.xy;
}
vec3 unpackBent(vec2 v) {
    vec3 n=vec3(v,1-dot(abs(v),vec2(1)));
    if(n.z<0) n.xy=foldOct(n.xy);
    return normalize(n);
}
vec3 unproject(vec2 uv, float depth) {
    vec4 v=p.inverseProjection*vec4(uv*2-1,depth,1);
    return v.xyz/v.w;
}
vec3 position(vec2 uv) { return unproject(uv,textureLod(Depth,uv,0).r); }
vec3 decode(vec2 v) {
    vec2 f=v*2-1; vec3 n=vec3(f,1-abs(f.x)-abs(f.y));
    float t=clamp(-n.z,0,1); n.xy+=mix(vec2(t),vec2(-t),greaterThanEqual(n.xy,vec2(0)));
    return normalize(mat3(p.view)*normalize(n));
}

)";
    inline constexpr const char* Pass[] = {
R"(
layout(set=0,binding=0) uniform accelerationStructureEXT scene;
void main() {
    ivec2 id=ivec2(gl_GlobalInvocationID.xy), size=imageSize(Result);
    if(any(greaterThanEqual(id,size))) return;
    vec2 uv=(vec2(id)+.5)/vec2(size);
    vec2 dims=vec2(textureSize(Depth,0));
    uv=(floor(uv*dims)+.5)/dims;
    vec4 surface=textureLod(Normal,uv,0);
    if((surface.a!=1 && surface.a!=3) || textureLod(Depth,uv,0).r>=1) {
        imageStore(Result,id,vec4(1,0,0,0)); return;
    }
    vec3 P=position(uv), N=decode(surface.rg);
    vec3 T=normalize(cross(abs(N.z)<.99 ? vec3(0,0,1) : vec3(1,0,0),N));
    vec3 B=cross(N,T);
    float bias=min(p.search.x*.02,max(.001,-P.z*.0001));
    vec3 origin=(p.inverseView*vec4(P+N*bias,1)).xyz;
    // Per-pixel Cranley-Patterson rotation of an R2 sequence.
    vec3 h=fract(vec3(id.xyx)*vec3(.1031,.1030,.0973));
    h+=dot(h,h.yzx+33.33);
    vec2 shift=fract((h.xx+h.yz)*h.zy);
    float blocked=0;
    vec3 hidden=vec3(0);
    for(int i=0;i<int(p.search.y);++i) {
        vec2 u=fract(shift+(p.search.z*p.search.y+i)*vec2(.754877666,.569840296));
        float a=6.2831853*u.y;
        vec3 d=sqrt(u.x)*(cos(a)*T+sin(a)*B)+sqrt(1-u.x)*N;
        KansRayHit hit;
        if(KansClosestHit(scene,7u,origin,0.,mat3(p.inverseView)*d,p.search.x,0u,hit)) {
            float w=1.-smoothstep(.4*p.search.x,p.search.x,hit.t);
            w*=p.temporal.w;
            blocked+=w;
            hidden+=w*d;
        }
    }
    // Subtract the blocked moment from the known cosine hemisphere mean.
    vec3 bent=N*(2./3.)-hidden/p.search.y;
    imageStore(Result,id,vec4(1.-blocked/p.search.y,-P.z,encodeBent(dot(bent,N)>0.?bent:N)));
})",
R"(
void main() {
    ivec2 id=ivec2(gl_GlobalInvocationID.xy), size=imageSize(Result);
    if(any(greaterThanEqual(id,size))) return;
    vec4 v=texelFetch(Raw,id,0);
    vec2 uv=(vec2(id)+.5)/vec2(size);
    vec2 oldUV=uv+textureLod(Velocity,uv,0).rg+p.temporal.xy;
    if(v.g>0 && p.temporal.z>0 && all(greaterThanEqual(oldUV,vec2(0))) && all(lessThan(oldUV,vec2(1)))) {
        vec4 old=textureLod(History,oldUV,0);
        float expected=-(p.previousView*p.inverseView*vec4(position(uv),1)).z;
        if(old.g>0 && abs(old.g-expected)<max(.01,abs(expected)*.008)) {
            float lo=v.r, hi=v.r;
            // A narrow clamp mistakes a run of unblocked rays for a disocclusion.
            for(int y=-2;y<=2;y++) for(int x=-2;x<=2;x++) {
                vec4 q=texelFetch(Raw,clamp(id+ivec2(x,y),ivec2(0),size-1),0);
                if(abs(q.g-v.g)<max(.02,v.g*.04)) { lo=min(lo,q.r); hi=max(hi,q.r); }
            }
            float w=.92*p.search.w;
            v.r=mix(v.r,clamp(old.r,lo,hi),w);
#ifdef BENT
            vec3 prior=mat3(p.view)*transpose(mat3(p.previousView))*unpackBent(old.ba);
            v.ba=encodeBent(mix(unpackBent(v.ba),prior,hi==lo?0.:w));
#endif
        }
    }
    imageStore(Result,id,v);
})",
R"(
void main() {
    ivec2 id=ivec2(gl_GlobalInvocationID.xy), size=imageSize(Result);
    if(any(greaterThanEqual(id,size))) return;
    vec4 v=texelFetch(Raw,id,0);
    if(v.g<=0 || p.search.w==0) { imageStore(Result,id,v); return; }
    vec3 n=decode(textureLod(Normal,(vec2(id)+.5)/vec2(size),0).rg);
    vec3 bent=vec3(0);
    float sum=0, weights=0;
    for(int y=-2;y<=2;y++) for(int x=-2;x<=2;x++) {
        ivec2 q=clamp(id+ivec2(x,y),ivec2(0),size-1);
        vec4 sampleAO=texelFetch(Raw,q,0);
        vec3 other=decode(textureLod(Normal,(vec2(q)+.5)/vec2(size),0).rg);
        float w=exp(-float(x*x+y*y)*.3-abs(sampleAO.g-v.g)/max(.01,v.g*.01))
                *pow(max(0.,dot(n,other)),32.)*float(sampleAO.g>0);
        sum+=w*sampleAO.r;
        weights+=w;
#ifdef BENT
        bent+=w*unpackBent(sampleAO.ba);
#endif
    }
    v.r=mix(v.r,sum/max(weights,1e-6),p.search.w);
#ifdef BENT
    v.ba=encodeBent(mix(unpackBent(v.ba),bent/max(weights,1e-6),p.search.w));
#endif
    imageStore(Result,id,v);
})"};
}
