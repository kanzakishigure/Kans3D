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
    KansVolume records[12];
    uint atlas[];
} kansVolumes;
// State, local RGBA16F (alpha is visibility), optional sky RGBA16F, then RG16F distance moments.
int KansSkyWords() { return kansVolumes.header.w>=0?200:0; }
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
    return moments ? kansVolumes.header.y*(204+KansSkyWords())+id*324 : kansVolumes.header.y*4+id*200;
}
vec3 KansTexel(int b,bool moments) {
    return vec3(unpackHalf2x16(kansVolumes.atlas[b]),moments?0.:unpackHalf2x16(kansVolumes.atlas[b+1]).x);
}
vec3 KansAtlas(int id,vec3 d,bool moments,float skyIntensity,out vec3 sky) {
    int side=moments?18:10, stepSize=moments?1:2;
    vec2 q=KansOct(d)*float(side-2)+.5;
    int b=KansTile(id,moments)+(int(q.x)+side*int(q.y))*stepSize;
    vec2 f=fract(q);
    int row=b+side*stepSize;
    vec3 value=mix(mix(KansTexel(b,moments),KansTexel(b+stepSize,moments),f.x),
                   mix(KansTexel(row,moments),KansTexel(row+stepSize,moments),f.x),f.y);
    sky=vec3(0);
    if(!moments && KansSkyWords()!=0 && skyIntensity>0.) {
        b+=kansVolumes.header.y*200;
        row=b+20;
        sky=mix(mix(KansTexel(b,false),KansTexel(b+2,false),f.x),
                                mix(KansTexel(row,false),KansTexel(row+2,false),f.x),f.y);
    }
    return value;
}
vec3 KansAtlas(int id,vec3 d,bool moments,float intensity) {
    vec3 sky;
    vec3 local=KansAtlas(id,d,moments,intensity,sky);
    return local+intensity*sky;
}
// Fog has no surface normal. Share interpolation and visibility between
// opposite irradiance samples at the same receiver position.
#ifdef FOG_LIGHTING
const bool kansFogPair=true;
#else
const bool kansFogPair=false;
#endif
vec4 KansCorner(KansVolume v,vec3 local,vec3 normal,vec3 offset,vec3 last,vec3 q,vec3 f,int first,ivec3 stride,int j,vec2 intensity,out vec3 specular) {
    specular=vec3(0);
    ivec3 bit=ivec3(j,j>>1,j>>2)&1;
    vec3 tri=mix(1.-f,f,vec3(bit));
    float w=tri.x*tri.y*tri.z;
    if(w<=0.) return vec4(0);
    ivec3 p=ivec3(q)+bit;
    int id=first+bit.x*stride.x+bit.y*stride.y+bit.z*stride.z;
    vec4 state=KansState(id);
    if(state.w<=0.) return vec4(0);
    vec3 delta=mat3(v.basis)*((vec3(p)-.5*last)*v.extentSpacing.w-local)+state.xyz;
    float wrap=kansFogPair?.5:.5+.5*dot(normal,delta/max(length(delta),1e-6));
    vec3 toPoint=offset-delta;
    vec2 m=KansAtlas(id,toPoint,true,0.).xy;
    // Cap grazing-ray uncertainty and retain the unbiased receiver distance
    // to suppress probes across thin walls.
    float sigma=.05*v.extentSpacing.w;
    float variance=max(1e-5,min(sigma*sigma,m.y-m.x*m.x));
    float excess=max(0.,max(length(delta),length(toPoint))-m.x);
    float visibility=variance/(variance+excess*excess);
    float confidence=(.05+wrap*wrap)*visibility*visibility*visibility;
    float attenuation=min(1.,confidence/.2);
    w*=max(1e-8,confidence*attenuation*attenuation);
    vec3 sky;
    vec3 light=KansAtlas(id,normal,false,max(intensity.x,intensity.y),sky);
    vec3 irradiance=light+intensity.x*sky;
    specular=w*(light+intensity.y*sky);
    if(kansFogPair) irradiance=.5*(irradiance+KansAtlas(id,-normal,false,intensity.x));
    return w*vec4(irradiance,1);
}
vec4 KansDynamic(KansVolume v,vec3 local,vec3 normal,vec3 offset,vec2 intensity,out vec3 specular) {
    vec3 last=vec3(v.gridOrder.xyz-1);
    vec3 q=clamp((local+mat3(v.inverseBasis)*offset)/v.extentSpacing.w+.5*last,vec3(0),last);
    vec3 f=fract(q);
    // The physical grid wraps independently on each axis. A stride can
    // be negative at a wrap or zero at the clamped outer boundary.
    ivec3 origin=ivec3(q);
    ivec3 upper=min(origin+1,v.gridOrder.xyz-1);
    int first=KansProbeIndex(v,origin);
    ivec3 stride=ivec3(KansProbeIndex(v,ivec3(upper.x,origin.yz)),
                       KansProbeIndex(v,ivec3(origin.x,upper.y,origin.z)),
                       KansProbeIndex(v,ivec3(origin.xy,upper.z)))-first;
    vec4 sum=vec4(0);
    specular=vec3(0);
    // Issue independent fetches in pairs, retaining the original summation order.
    for(int j=0;j<8;j+=2) {
        vec3 a,b;
        sum+=KansCorner(v,local,normal,offset,last,q,f,first,stride,j+0,intensity,a);
        sum+=KansCorner(v,local,normal,offset,last,q,f,first,stride,j+1,intensity,b);
        specular+=a;
        specular+=b;
    }
    return sum;
}
vec4 KansDynamic(KansVolume v,vec3 local,vec3 normal,vec3 offset,float intensity) {
    vec3 unused;
    return KansDynamic(v,local,normal,offset,vec2(intensity),unused);
}
vec4 KansDynamic(KansVolume v,vec3 local,vec3 normal,vec3 offset) {
    return KansDynamic(v,local,normal,offset,1.);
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
// Keep the true receiver position. Clamp only the outer grid's texel indices
// and limit the visibility test to the probe's local neighbourhood.
#include <Kans3D/RainExposure.glsl>
float KansSkyVisibility(vec3 position,vec3 direction) {
    if(kansVolumes.header.y==0) return 1.;
    KansVolume v=kansVolumes.records[kansVolumes.header.x-1];
    if(v.slotPriority.w==0) return 1.;
    vec3 local=(v.inverseBasis*vec4(position,1)).xyz;
    // Only extrapolate across the outer blend band and beyond. Interior
    // probes may be uninitialized during warmup or deliberately inactive.
    vec3 edge=v.extentSpacing.xyz-abs(local);
    float depth=min(edge.x,min(edge.y,edge.z));
    if(depth>=v.sampling.x) return 1.;
    vec3 last=vec3(v.gridOrder.xyz-1);
    vec3 grid=local/v.extentSpacing.w+.5*last;
    vec3 q=clamp(grid,vec3(0),last);
    // Broaden the filter along extrapolated axes. A single edge probe
    // behind a wall cannot represent a distant receiver.
    vec3 spread=smoothstep(vec3(.5),vec3(2.5),abs(grid-q));
    // Pair the outside layer with the central layer on those axes only.
    ivec3 stride=ivec3(mix(vec3(1),sign(q-grid)*ceil(.5*last),greaterThan(spread,vec3(0))));
    vec3 fraction=mix(fract(q),vec3(.5),spread);
    vec2 uv=KansOct(direction)*8.+.5;
    vec2 f=fract(uv);
    float total=0.,sky=0.;
    for(int j=0;j<8;++j) {
        ivec3 bit=ivec3(j,j>>1,j>>2)&1;
        vec3 tri=mix(1.-fraction,fraction,vec3(bit));
        float w=tri.x*tri.y*tri.z;
        if(w<=0.) continue;
        ivec3 cellIndex=ivec3(q)+stride*bit;
        int id=KansProbeIndex(v,cellIndex);
        // Empty space (-1) still has a valid sky distribution. Reject untraced,
        // relocated (0) and interior (-2) probes.
        vec4 state=KansState(id);
        float status=state.w;
        if(status==0. || status< -1.) continue;
        vec3 cell=(vec3(cellIndex)-.5*last)*v.extentSpacing.w;
        vec3 receiver=mat3(v.basis)*(local-cell)-state.xyz;
        float distanceToSurface=min(length(receiver),2.*v.extentSpacing.w);
        vec2 moments=KansAtlas(id,receiver,true,0.).xy;
        float variance=max(1e-5,moments.y-moments.x*moments.x);
        float excess=max(0.,distanceToSurface-moments.x);
        float confidence=variance/(variance+excess*excess);
        w*=max(1e-6,confidence*confidence*confidence);
        int b=KansTile(id,false)+2*(int(uv.x)+10*int(uv.y))+1;
        sky+=w*mix(mix(unpackHalf2x16(kansVolumes.atlas[b]).y,unpackHalf2x16(kansVolumes.atlas[b+2]).y,f.x),
                   mix(unpackHalf2x16(kansVolumes.atlas[b+20]).y,unpackHalf2x16(kansVolumes.atlas[b+22]).y,f.x),f.y);
        total+=w;
    }
    float fade=clamp(depth/max(v.sampling.x,1e-6),0.,1.);
    return total>0.?mix(sky/total,1.,fade):1.;
}
float KansReflectionWeight(float roughness,float cutoff) {
    return 1.-smoothstep(cutoff-.1,cutoff,roughness);
}
vec3 KansRoughGI(vec3 position,vec3 normal,vec3 viewDir,vec3 direction,vec3 sky) {
    vec3 result=vec3(0);
    float remaining=1.;
    for(int i=0;i<kansVolumes.header.x && remaining>0.;++i) {
        KansVolume v=kansVolumes.records[i];
        if(v.gridOrder.w!=0) continue;
        vec3 local=(v.inverseBasis*vec4(position,1)).xyz;
        vec3 edge=v.extentSpacing.xyz-abs(local);
        float depth=min(edge.x,min(edge.y,edge.z));
        if(depth<=0.) continue;
        vec4 gi=KansDynamic(v,local,direction,normal*v.sampling.z+viewDir*v.sampling.w,u_Frame.EnvironmentInfo.y);
        if(gi.w<=0.) continue;
        float weight=remaining*clamp(depth/max(v.sampling.x,1e-6),0.,1.);
        result+=weight*gi.rgb/gi.w*v.sampling.y;
        remaining-=weight;
    }
    if(remaining>0.) result+=sky*remaining*KansSkyVisibility(position,direction);
    return result;
}
// Return diffuse irradiance E/pi, matching the sky cube before blending.
vec3 KansVolumeIrradiance(vec3 position, vec3 normal, vec3 viewDir, vec2 intensity, out vec3 specular) {
    float skyIntensity=intensity.x;
    vec2 cs=u_Frame.EnvironmentInfo.zw;
    vec3 d=cs==vec2(1,0)?normal:vec3(cs.x*normal.x-cs.y*normal.z,normal.y,cs.y*normal.x+cs.x*normal.z);
    vec3 environment=textureLod(u_IrradianceMap,d,0.).rgb;
    vec3 forwardSky=environment*skyIntensity;
    vec3 specularSky=environment*intensity.y;
    specular=specularSky;
    vec3 sky=forwardSky, reverseSky=vec3(0);
    if(kansFogPair) {
        reverseSky=textureLod(u_IrradianceMap,-d,0.).rgb*skyIntensity;
        sky=.5*(forwardSky+reverseSky);
    }
    if(kansVolumes.header.x==0) return sky;
    specular=vec3(0);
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
        vec3 offset=kansFogPair?vec3(0):normal*v.sampling.z+viewDir*v.sampling.w;
        if(v.gridOrder.w==0) {
            vec3 glossy;
            vec4 sampleGI=KansDynamic(v,local,normal,offset,intensity,glossy);
            if(sampleGI.w>0.) {
                float fade=v.sampling.x>0.?clamp(depth/v.sampling.x,0.,1.):1.;
                float weight=fade*(1.-accumulated);
                // A standalone diffuse map is absent from the probe rays.
                vec3 indirect=sampleGI.rgb/sampleGI.w*v.sampling.y;
                glossy=glossy/sampleGI.w*v.sampling.y;
                if((kansVolumes.header.z&1)!=0) {
                    indirect+=sky;
                    glossy+=specularSky;
                }
                specular+=glossy*weight;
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
            if(!kansFogPair && dot(delta,normal)<0.) w*=.05;
            bool l2=v.gridOrder.w==2;
            if(kansFogPair) {
                // The constant SH coefficient already gives the spherical mean.
                vec4 dc=KansReadSH(v.slotPriority.x,p);
                if(l2 ? KansReadSH(v.slotPriority.x,p+ivec3(0,0,6*v.gridOrder.z)).w<=0. : dc.x<0.) continue;
                light+=w*h[0]*dc.xyz;
                total+=w;
                continue;
            }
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
        vec3 baked=max(light/total,vec3(0))*v.sampling.y*weight;
        result+=baked;
        specular+=baked;
        accumulated+=weight;
    }
    if(accumulated<1. && kansVolumes.header.y>0) {
        float visibility=KansSkyVisibility(position,normal);
        // Visibility is directional. A clear opposite hemisphere must not
        // admit light from the occluded one.
        sky=forwardSky*visibility;
        specularSky*=visibility;
        if(kansFogPair) sky=.5*(sky+reverseSky*KansSkyVisibility(position,-normal));
    }
    specular+=specularSky*(1.-accumulated);
    return result+sky*(1.-accumulated);
}
vec3 KansVolumeIrradiance(vec3 position,vec3 normal,vec3 viewDir,float intensity) {
    vec3 unused;
    return KansVolumeIrradiance(position,normal,viewDir,vec2(intensity),unused);
}
vec3 KansVolumeIrradiance(vec3 position,vec3 normal,vec3 viewDir) {
    return KansVolumeIrradiance(position,normal,viewDir,u_Frame.EnvironmentInfo.x);
}
#endif
#endif
)glsl"
