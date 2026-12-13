R"glsl(#ifndef KANS_IRRADIANCE_VOLUMES
#define KANS_IRRADIANCE_VOLUMES
// Compute and fragment set 0: Frame (0), sky irradiance (2), list (43),
// eight separate sampler3D slots (44..51). Bind unused slots to the first image.
#ifndef KANS3D_ENGINE_GLSL
#include <Kans3D/Frame.glsl>
layout(set=0,binding=2) uniform samplerCube u_IrradianceMap;
#endif
struct KansVolume {
    mat4 basis, inverseBasis;
    vec4 extentSpacing, sampling; // blend, intensity, normal and view offsets in metres
    ivec4 gridOrder, slotPriority;
};
layout(std430,set=0,binding=43) readonly buffer KansIrradianceVolumes {
    ivec4 header;
    KansVolume records[];
} kansVolumes;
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
)glsl"
