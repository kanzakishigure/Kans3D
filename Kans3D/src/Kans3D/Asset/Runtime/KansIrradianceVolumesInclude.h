R"glsl(#ifndef KANS_IRRADIANCE_VOLUMES
#define KANS_IRRADIANCE_VOLUMES
// Compute and fragment set 0: Frame (0), sky irradiance (2), list (43),
// eight separate sampler3D slots (44..51). Bind unused slots to the first image.
#if !defined(KANS3D_ENGINE_GLSL) && !defined(KANS_GI_UPDATE)
#include <Kans3D/Frame.glsl>
layout(set=0,binding=2) uniform samplerCube u_IrradianceMap;
#endif
struct KansVolume {
    mat4 basis, inverseBasis;
    vec4 extentSpacing, sampling; // blend, intensity, normal and view offsets in metres
    ivec4 gridOrder, slotPriority;
};
layout(std430,set=0,binding=43)
#ifndef KANS_GI_UPDATE
readonly
#endif
buffer KansIrradianceVolumes {
    ivec4 header;
    KansVolume records[9];
    uint atlas[];
} kansVolumes;
// Tile-major RGBA16F and RG16F. State precedes both atlases so it can be read back separately.
int KansProbeIndex(KansVolume v, ivec3 p) {
    ivec3 size=v.gridOrder.xyz;
    if(v.slotPriority.w!=0) {
        ivec3 shift=ivec3(round(v.basis[3].xyz/v.extentSpacing.w));
        p=ivec3(mod(vec3(p+shift),vec3(size)));
    }
    return v.slotPriority.z+p.x+size.x*(p.y+size.y*p.z);
}
vec4 KansState(int id) {
    int b=id*4;
    return uintBitsToFloat(uvec4(kansVolumes.atlas[b],kansVolumes.atlas[b+1],
                                  kansVolumes.atlas[b+2],kansVolumes.atlas[b+3]));
}
vec2 KansFold(vec2 p) { return (1.-abs(p.yx))*mix(vec2(-1),vec2(1),greaterThanEqual(p,vec2(0))); }
vec2 KansOct(vec3 d) {
    d/=max(1e-7,dot(abs(d),vec3(1)));
    return .5+.5*(d.z<0.?KansFold(d.xy):d.xy);
}
int KansTile(int id,bool moments) {
    return moments ? kansVolumes.header.y*204+id*324 : kansVolumes.header.y*4+id*200;
}
vec3 KansTexel(int b,bool moments) {
    return vec3(unpackHalf2x16(kansVolumes.atlas[b]),moments?0.:unpackHalf2x16(kansVolumes.atlas[b+1]).x);
}
vec3 KansAtlas(int id,vec3 d,bool moments) {
    int side=moments?18:10, stepSize=moments?1:2;
    vec2 q=KansOct(d)*float(side-2)+.5;
    int b=KansTile(id,moments)+(int(q.x)+side*int(q.y))*stepSize;
    vec2 f=fract(q);
    int row=b+side*stepSize;
    return mix(mix(KansTexel(b,moments),KansTexel(b+stepSize,moments),f.x),
               mix(KansTexel(row,moments),KansTexel(row+stepSize,moments),f.x),f.y);
}
vec4 KansDynamic(KansVolume v,vec3 local,vec3 normal,vec3 offset) {
    vec3 last=vec3(v.gridOrder.xyz-1);
    vec3 q=clamp((local+mat3(v.inverseBasis)*offset)/v.extentSpacing.w+.5*last,vec3(0),last);
    vec3 f=fract(q);
    vec4 sum=vec4(0);
    for(int j=0;j<8;++j) {
        ivec3 bit=ivec3(j,j>>1,j>>2)&1;
        vec3 tri=mix(1.-f,f,vec3(bit));
        float w=tri.x*tri.y*tri.z;
        if(w<=0.) continue;
        ivec3 p=ivec3(q)+bit;
        int id=KansProbeIndex(v,p);
        vec4 state=KansState(id);
        if(state.w<=0.) continue;
        vec3 delta=mat3(v.basis)*((vec3(p)-.5*last)*v.extentSpacing.w-local)+state.xyz;
        float wrap=.5+.5*dot(normal,delta/max(length(delta),1e-6));
        vec3 toPoint=offset-delta;
        vec2 m=KansAtlas(id,toPoint,true).xy;
        float variance=max(1e-5,m.y-m.x*m.x);
        float excess=max(0.,length(toPoint)-m.x);
        float visibility=variance/(variance+excess*excess);
        w*=max(1e-6,(.05+wrap*wrap)*visibility*visibility*visibility);
        sum+=w*vec4(KansAtlas(id,normal,false),1);
    }
    return sum;
}
#ifndef KANS_GI_UPDATE
layout(set=0,binding=44) uniform sampler3D kansSH0;
layout(set=0,binding=45) uniform sampler3D kansSH1;
layout(set=0,binding=46) uniform sampler3D kansSH2;
layout(set=0,binding=47) uniform sampler3D kansSH3;
layout(set=0,binding=48) uniform sampler3D kansSH4;
layout(set=0,binding=49) uniform sampler3D kansSH5;
layout(set=0,binding=50) uniform sampler3D kansSH6;
layout(set=0,binding=51) uniform sampler3D kansSH7;
// Incident radiance SH, RGBA16F in consecutive Z slabs of grid depth. Flatten RGB triples in real
// SH order 1,y,z,x,xy,yz,3zz-1,xz,xx-yy. L2 float 27 holds validity.
// L1 uses all 12 floats, so a negative red DC marks an invalid sample.
vec4 KansReadSH(int slot, ivec3 p) {
    if(slot==0) return texelFetch(kansSH0,p,0);
    if(slot==1) return texelFetch(kansSH1,p,0);
    if(slot==2) return texelFetch(kansSH2,p,0);
    if(slot==3) return texelFetch(kansSH3,p,0);
    if(slot==4) return texelFetch(kansSH4,p,0);
    if(slot==5) return texelFetch(kansSH5,p,0);
    if(slot==6) return texelFetch(kansSH6,p,0);
    return texelFetch(kansSH7,p,0);
}
// Return diffuse irradiance E/pi, matching the sky cube before blending.
vec3 KansVolumeIrradiance(vec3 position, vec3 normal, vec3 viewDir) {
    vec2 cs=u_Frame.EnvironmentInfo.zw;
    vec3 d=cs==vec2(1,0)?normal:vec3(cs.x*normal.x-cs.y*normal.z,normal.y,cs.y*normal.x+cs.x*normal.z);
    vec3 sky=textureLod(u_IrradianceMap,d,0.).rgb;
    if(u_Frame.EnvironmentInfo.x!=1.) sky*=u_Frame.EnvironmentInfo.x;
    if(kansVolumes.header.x==0) return sky;
    float x=normal.x,y=normal.y,z=normal.z;
    const float b0=1., b1=2./3., b2=.25;
    float h[9]=float[](.282094792*b0,.488602512*y*b1,.488602512*z*b1,.488602512*x*b1,
        1.09254843*x*y*b2,1.09254843*y*z*b2,.315391565*(3.*z*z-1.)*b2,
        1.09254843*x*z*b2,.546274215*(x*x-y*y)*b2);
    vec3 result=vec3(0);
    float accumulated=0.;
    for(int i=0;i<kansVolumes.header.x && accumulated<1.;++i){
        KansVolume v=kansVolumes.records[i];
        vec3 local=(v.inverseBasis*vec4(position,1)).xyz;
        vec3 edge=v.extentSpacing.xyz-abs(local);
        float depth=min(edge.x,min(edge.y,edge.z));
        if(depth<=0.) continue;
        vec3 offset=normal*v.sampling.z+viewDir*v.sampling.w;
        if(v.gridOrder.w==0) {
            vec4 sampleGI=KansDynamic(v,local,normal,offset);
            if(sampleGI.w>0.) {
                float fade=v.sampling.x>0.?clamp(depth/v.sampling.x,0.,1.):1.;
                float weight=fade*(1.-accumulated);
                // A standalone diffuse map is absent from the probe rays.
                vec3 indirect=sampleGI.rgb/sampleGI.w*v.sampling.y;
                if(kansVolumes.header.z!=0) indirect+=sky;
                result+=indirect*weight;
                accumulated+=weight;
            }
            continue;
        }
        vec3 last=vec3(v.gridOrder.xyz-1);
        vec3 q=clamp((local+mat3(v.inverseBasis)*offset)/v.extentSpacing.w+.5*last,vec3(0),last);
        vec3 f=fract(q), light=vec3(0);
        float total=0.;
        for(int j=0;j<8;++j){
            ivec3 bit=ivec3(j,j>>1,j>>2)&1;
            vec3 weights=mix(1.-f,f,vec3(bit));
            float w=weights.x*weights.y*weights.z;
            if(w<=0.) continue;
            ivec3 p=ivec3(q)+bit;
            vec3 delta=mat3(v.basis)*((vec3(p)-.5*last)*v.extentSpacing.w-local);
            if(dot(delta,normal)<0.) w*=.05;
            bool l2=v.gridOrder.w==2;
            vec4 c[7];
            for(int t=0;t<(l2?7:3);++t)
                c[t]=KansReadSH(v.slotPriority.x,p+ivec3(0,0,t*v.gridOrder.z));
            if(l2 ? c[6].w<=0. : c[0].x<0.) continue;
            for(int k=0;k<(l2?27:12);++k)
                light[k%3]+=w*h[k/3]*c[k/4][k%4];
            total+=w;
        }
        if(total<=0.) continue;
        float fade=v.sampling.x>0.?clamp(depth/v.sampling.x,0.,1.):1.;
        float weight=fade*(1.-accumulated);
        result+=max(light/total,vec3(0))*v.sampling.y*weight;
        accumulated+=weight;
    }
    return result+sky*(1.-accumulated);
}
#endif
#endif
)glsl"
