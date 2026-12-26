#pragma once
namespace Kans::FogShaders
{
    inline constexpr const char* Parameters     = R"(
layout(set=1,binding=0,std140) uniform FogParameters {
    mat4 inverseView; mat4 inverseProjection; mat4 previousVP; mat4 previousView;
    vec4 grid; vec4 medium; vec4 albedoG;
    vec4 temporal; // weight, history mode (0 reset, 1 reproject, 2 stationary), changed-light count (-1 global), jitter frame
    vec4 noise; vec4 scroll; vec4 previousDepth;
} f;
float sliceDepth(float z) { return .1*(exp(log(1+f.grid.w/.1)*z/f.grid.z)-1); }
vec3 viewAt(vec2 uv,float depth,out float scale) {
    vec4 a=f.inverseProjection*vec4(uv*2-1,0,1), b=f.inverseProjection*vec4(uv*2-1,1,1);
    vec3 lo=a.xyz/a.w, hi=b.xyz/b.w;
    float t=(-depth-lo.z)/(hi.z-lo.z);
    scale=mix(1/a.w,1/b.w,t);
    return mix(lo,hi,t);
}
vec3 viewAt(vec2 uv,float depth) { float scale; return viewAt(uv,depth,scale); }
vec3 worldAt(vec2 uv,float depth) { return (f.inverseView*vec4(viewAt(uv,depth),1)).xyz; }
)"
#include "FogJitter.inl"
R"(
vec3 jitter(ivec3 cell) { return fogOffset(uint(f.temporal.w),cell); }
vec3 sampleWorld(ivec3 cell) {
    vec3 j=jitter(cell);
    float a=sliceDepth(float(cell.z)),b=sliceDepth(float(cell.z+1));
    return worldAt((vec2(cell.xy)+j.xy)/f.grid.xy,mix(a,b,j.z));
}
)";
    inline constexpr const char* FroxelBounds   = R"(
struct FroxelSphere { vec3 center; float radius; };
vec2 cellDepths(ivec3 cell) { return vec2(sliceDepth(float(cell.z)),sliceDepth(float(cell.z+1))); }
FroxelSphere froxelSphere(ivec3 cell,vec2 depths) {
    vec2 uv=(vec2(cell.xy)+.5)/f.grid.xy;
    float nearScale,farScale;
    vec3 front=(f.inverseView*vec4(viewAt(uv,depths.x,nearScale),1)).xyz;
    vec3 back=(f.inverseView*vec4(viewAt(uv,depths.y,farScale),1)).xyz;
    vec3 halfDepth=.5*(back-front),center=front+halfDepth;
    float radius2=0;
    if(f.inverseProjection[0].zw==vec2(0)&&f.inverseProjection[1].zw==vec2(0)) {
        // Perspective and orthographic caps have the same axes. Use the larger cap for both ends
        // and test its opposite corner pairs, including any skew from the inverse view transform.
        float scale=max(abs(nearScale),abs(farScale));
        vec3 x=mat3(f.inverseView)*f.inverseProjection[0].xyz*(scale/f.grid.x);
        vec3 y=mat3(f.inverseView)*f.inverseProjection[1].xyz*(scale/f.grid.y);
        vec3 a=x+y,b=x-y;
        radius2=dot(halfDepth,halfDepth)+max(dot(a,a)+2*abs(dot(halfDepth,a)),
                                             dot(b,b)+2*abs(dot(halfDepth,b)));
    } else {
        // With a general projection the caps can be asymmetric. Enclose all eight corners.
        for(int i=0;i<8;++i) {
            vec2 corner=(vec2(cell.xy)+vec2(i&1,(i>>1)&1))/f.grid.xy;
            vec3 d=worldAt(corner,depths[i>>2])-center;
            radius2=max(radius2,dot(d,d));
        }
    }
    return FroxelSphere(center,sqrt(radius2));
}
bool outsideRange(float distance2,float radius,float range) {
    return range>0&&distance2>(range+radius)*(range+radius);
}
// Signed side distance is radial*cos(angle) - axial*sin(angle). Compare the squared
// radial term against the two sphere tangencies, keeping the sign of the axial terms.
int classifySpot(FroxelSphere sphere,vec4 positionRange,vec4 directionOuter) {
    vec3 d=sphere.center-positionRange.xyz;
    float distance2=dot(d,d),r=sphere.radius;
    if(outsideRange(distance2,r,positionRange.w))return -1;
    float axial=dot(d,directionOuter.xyz);
    if(axial<-r)return -1;
    float cosine2=directionOuter.w*directionOuter.w,sine2=max(0,1-cosine2);
    vec3 perpendicular=d-axial*directionOuter.xyz;
    float radial2=dot(perpendicular,perpendicular);
    // Behind the side ray's closest point, the nearest point on the cone is the apex.
    if(axial<0&&distance2>r*r&&axial*axial*cosine2>radial2*sine2)return -1;
    radial2*=cosine2;
    float cone=axial*sqrt(sine2);
    float outer=cone+r;
    if(outer<0||radial2>outer*outer)return -1;
    float inner=cone-r;
    return inner>=0&&radial2<=inner*inner ? 1 : 0;
}
)";
    inline constexpr const char* MediumSampling = R"(
#ifdef FOG_LIGHTING
layout(set=1,binding=4) uniform sampler3D densityNoise;
#else
layout(set=1,binding=2) uniform sampler3D densityNoise;
#endif
struct Volume { mat4 worldToLocal; vec4 albedoDensity; vec4 shapeFalloff; vec4 noise; vec4 scroll; };
#ifdef FOG_LIGHTING
layout(set=1,binding=5,std140)
#else
layout(set=1,binding=3,std140)
#endif
uniform FogVolumes { Volume volumes[32]; };
)"
#include "FogDensity.inl"
                                                  R"(
vec4 mediumAt(vec3 p) {
    float density=f.medium.x*exp(clamp(-f.medium.y*(p.y-f.medium.z),heightFloor,heightCeiling));
    float n=globalNoise(p);
    density*=n;
    vec3 scattering=f.albedoG.rgb*density;
    for(int i=0;i<int(f.noise.w);++i) {
        float d=volumeDensity(i,p,n);
        density+=d; scattering+=d*volumes[i].albedoDensity.rgb;
    }
    return min(vec4(scattering,density)*f.medium.w,vec4(60000));
}
)";
    inline constexpr const char* Media          = R"(
layout(local_size_x=4,local_size_y=4,local_size_z=4) in;
layout(set=1,binding=1,rgba16f) writeonly uniform image3D media;
void main() {
    ivec3 cell=ivec3(gl_GlobalInvocationID); if(any(greaterThanEqual(cell,ivec3(f.grid.xyz))))return;
    imageStore(media,cell,mediumAt(sampleWorld(cell)));
}
)";
    inline constexpr const char* LightSampling  = R"(
float phase(float c) { float g=f.albedoG.w,d=1+g*g-2*g*c; return (1-g*g)/(12.566370614359*d*sqrt(d)); }
float directionalShadow(vec3 p) {
    int c=KansShadowCascade(p); if(c<0)return 1;
    vec4 clip=u_Frame.CascadeViewProjection[c]*vec4(p,1); vec3 q=clip.xyz/clip.w; q.xy=q.xy*.5+.5;
    if(any(lessThan(q,vec3(0)))||any(greaterThan(q,vec3(1))))return 1;
    float a=textureLod(u_DirectionalShadow,vec3(KansShadowUV(c,q.xy),q.z-0.00001),0);
    float depth=dot(u_Frame.ShadowCameraDepth,vec4(p,1));
    float start=u_Frame.CascadeBlendStarts[c],end=u_Frame.CascadeSplits[c];
    if(end>start&&depth>start) {
        float b=1;
        if(c+1<int(u_Frame.ShadowInfo.x)) {
            clip=u_Frame.CascadeViewProjection[c+1]*vec4(p,1); q=clip.xyz/clip.w; q.xy=q.xy*.5+.5;
            b=textureLod(u_DirectionalShadow,vec3(KansShadowUV(c+1,q.xy),q.z-0.00001),0);
        }
        a=mix(a,b,smoothstep(start,end,depth));
    }
    return a;
}
float pointShadow(int i,vec3 p) {
    int s=KansPointShadowSlot(i); if(s<0)return 1;
    vec3 d=p-u_Frame.PointShadowPositionRange[s].xyz;
    float ref=length(d)/u_Frame.PointShadowPositionRange[s].w-u_Frame.PointShadowParams[s].z;
    if(ref>=1)return 1;
    if(s==0)return texture(u_PointShadow0,vec4(d,ref));
    if(s==1)return texture(u_PointShadow1,vec4(d,ref));
    if(s==2)return texture(u_PointShadow2,vec4(d,ref));
    return texture(u_PointShadow3,vec4(d,ref));
}
float spotShadow(int i,vec3 p) {
    vec4 r=u_Frame.SpotShadowRect[i]; if(r.z==0)return 1;
    vec4 clip=u_Frame.SpotViewProjection[i]*vec4(p,1); if(clip.w<=0)return 1;
    vec3 q=clip.xyz/clip.w; q.xy=q.xy*.5+.5;
    if(any(lessThan(q,vec3(0)))||any(greaterThan(q,vec3(1))))return 1;
    vec2 h=.5/vec2(textureSize(u_SpotShadowAtlas,0));
    return textureLod(u_SpotShadowAtlas,vec3(clamp(r.xy+q.xy*r.zw,r.xy+h,r.xy+r.zw-h),q.z-0.00001),0);
}
)";
    inline constexpr const char* Lighting         = R"(
layout(local_size_x=4,local_size_y=4,local_size_z=4) in;
layout(set=1,binding=1) uniform sampler3D media;
layout(set=1,binding=2,rgba16f) writeonly uniform image3D scattering;
layout(set=1,binding=3,std140) uniform FogLights { vec4 pointScale[KANS_CLUSTER_POINT_LIMIT/4]; vec4 spotScale[16]; vec4 areaScale[4]; vec4 directionalScale; };
vec3 spotContribution(int i,vec3 p,vec3 toCamera,vec3 radiance,float radius2) {
    vec3 d=u_Frame.SpotPositionRange[i].xyz-p;
    float a=KansSpotAttenuation(i,d);
    if(!(a>0))return vec3(0);
    // Cancel only the inverse-square term below the cell radius, keeping cone and range intact.
    float d2=max(dot(d,d),1e-4);
    a*=d2/max(d2,radius2);
    return radiance*a*KansSpotCookie(i,p)*phase(dot(-normalize(d),toCamera))*(spotScale[i/4][i%4]>0 ? spotShadow(i,p) : 1);
}
void main() {
    ivec3 cell=ivec3(gl_GlobalInvocationID); if(any(greaterThanEqual(cell,ivec3(f.grid.xyz))))return;
    vec4 m=texelFetch(media,cell,0);
    if(m.a<=0&&f.noise.w==0){imageStore(scattering,cell,vec4(0));return;}
    vec3 sampledSpots=vec3(0);
    vec3 j=jitter(cell);
    vec2 depths=cellDepths(cell);
    vec2 uv=(vec2(cell.xy)+j.xy)/f.grid.xy;
    float depth=mix(depths.x,depths.y,j.z);
    float projectionScale;
    vec3 p=(f.inverseView*vec4(viewAt(uv,depth,projectionScale),1)).xyz,cameraDelta=f.inverseView[3].xyz-p;
    vec3 toCamera=cameraDelta*inversesqrt(max(dot(cameraDelta,cameraDelta),1e-12));
    // Use the radius across the ray at the sample depth. Long logarithmic
    // slices would otherwise dim a lamp over many neighbouring columns.
    vec3 dx=f.inverseProjection[0].xyz*(projectionScale/f.grid.x);
    vec3 dy=f.inverseProjection[1].xyz*(projectionScale/f.grid.y);
    // Twice the squared half-diagonal gives one cell width for square cells.
    float radius2=2*(dot(dx,dx)+dot(dy,dy)+2*abs(dot(dx,dy)));
    vec3 light=vec3(0);
    if(u_Frame.EnvironmentInfo.x!=0||kansVolumes.header.x!=0) {
        // With no temporal accumulation every column needs the full six-direction mean.
        int pairs=f.temporal.x>0 ? 1 : 3;
        int axis=pairs==1 ? (cell.z+2*cell.x+cell.y+int(f.temporal.w))%3 : 0;
        for(int i=0;i<pairs;++i) {
            vec3 normal=vec3(0);
            normal[axis+i]=1;
            light+=KansVolumeIrradiance(p,normal,toCamera);
        }
        light/=float(pairs);
    }
    if(u_Frame.DirectionalDirection.w>0&&directionalScale.x!=0)
        light+=u_Frame.DirectionalRadiance.rgb*abs(directionalScale.x)*phase(dot(u_Frame.DirectionalDirection.xyz,toCamera))*(directionalScale.x>0 ? directionalShadow(p) : 1);
    int cluster=KansClusterCellAt(uv,depth);
    KansLightList points=KansClusterList(cluster,0,KansPointLightCount());
    for(int entry=0;entry<points.Count;++entry) {
        int i=KansLightIndex(points,entry);
        float scale=pointScale[i/4][i%4];
        if(scale==0)continue;
        vec3 d=KansPointLightPosition(i)-p; float d2=max(dot(d,d),.01);
        light+=KansPointLightRadiance(i)*abs(scale)*(KansRangeWindow(d2,KansPointRange(i))/max(d2,radius2))*phase(dot(-d*inversesqrt(d2),toCamera))*(scale>0 ? pointShadow(i,p) : 1);
    }
    KansLightList spots=KansClusterList(cluster,1,KansSpotLightCount());
    if(spots.Count>0) {
        FroxelSphere sphere;
        if(f.temporal.y==0)sphere=froxelSphere(cell,depths);
        for(int entry=0;entry<spots.Count;++entry) {
            int i=KansLightIndex(spots,entry);
            float scale=spotScale[i/4][i%4];
            if(scale==0)continue;
            vec3 radiance=u_Frame.SpotRadianceInner[i].rgb*abs(scale);
            if(f.temporal.y!=0) {
                light+=spotContribution(i,p,toCamera,radiance,radius2);
                continue;
            }
            // Only a cold grid needs extra quadrature at cone or shadow edges.
            int coverage=classifySpot(sphere,u_Frame.SpotPositionRange[i],u_Frame.SpotDirectionOuter[i]);
            if(coverage<0)continue;
            if(coverage>0 && (scale<0 || u_Frame.SpotShadowRect[i].z==0)) {
                light+=spotContribution(i,p,toCamera,radiance,radius2);
            } else {
                vec3 contribution=vec3(0);
                const int samples=16;
                for(int s=0;s<samples;++s) {
                    vec3 offset=(vec3(s<8?s:15-s,(s*3+1)&7,(s*5)&7)+.5)/8.;
                    vec3 q=worldAt((vec2(cell.xy)+offset.xy)/f.grid.xy,mix(depths.x,depths.y,offset.z));
                    vec3 v=f.inverseView[3].xyz-q;
                    contribution+=mediumAt(q).rgb*spotContribution(i,q,v*inversesqrt(max(dot(v,v),1e-12)),radiance,radius2);
                }
                sampledSpots+=contribution/float(samples);
                // Injection is evaluated only at the primary node.
                vec3 extra=max(m.rgb-mediumAt(p).rgb,vec3(0));
                sampledSpots+=extra*spotContribution(i,p,toCamera,radiance,radius2);
            }
        }
    }
    KansLightList areas=KansClusterList(cluster,2,int(u_Frame.LightingInfo.w));
    for(int entry=0;entry<areas.Count;++entry) {
        int i=KansLightIndex(areas,entry);
        if(areaScale[i/4][i%4]==0)continue;
        vec3 d=u_Frame.AreaPositionRange[i].xyz-p; float d2=max(dot(d,d),.01); vec3 l=d*inversesqrt(d2);
        vec3 n=-normalize(cross(u_Frame.AreaRightWidth[i].xyz,u_Frame.AreaUpHeight[i].xyz));
        float cosine=dot(n,-l); cosine=u_Frame.AreaScales[i].z>0 ? abs(cosine) : max(0,cosine);
        float area=u_Frame.AreaRightWidth[i].w*u_Frame.AreaUpHeight[i].w*(u_Frame.AreaRadiance[i].w>0 ? .78539816339 : 1);
        // Finite solid angle approximation avoids an inverse-square singularity within the emitter.
        float omega=area/max(max(d2,radius2),area);
        light+=u_Frame.AreaRadiance[i].rgb*abs(areaScale[i/4][i%4])*cosine*omega*KansRangeWindow(d2,u_Frame.AreaPositionRange[i].w)*phase(dot(-l,toCamera));
    }
    imageStore(scattering,cell,vec4(min(light*m.rgb+sampledSpots,vec3(60000)),m.a));
}
)";
    inline constexpr const char* ParticleLighting = R"(
layout(local_size_x=4,local_size_y=4,local_size_z=4) in;
layout(set=1,binding=1,rgba16f) writeonly uniform image3D diffuseGrid;
layout(set=1,binding=2,rgba16f) writeonly uniform image3D specularGrid;
layout(set=1,binding=3,rgba16f) writeonly uniform image3D directionGrid;
void accumulate(vec3 L,vec3 diffuse,vec3 specular,inout vec3 diffuseSum,inout vec3 specularSum,inout vec4 moment) {
    diffuseSum+=diffuse;
    specularSum+=specular;
    float weight=dot(diffuse+specular,vec3(.2126,.7152,.0722));
    moment+=weight*vec4(L,1);
}
void main() {
    ivec3 cell=ivec3(gl_GlobalInvocationID);
    if(any(greaterThanEqual(cell,ivec3(f.grid.xyz))))return;
    vec3 uv=(vec3(cell)+.5)/f.grid.xyz;
    vec3 p=worldAt(uv.xy,f.previousDepth.x+sliceDepth(float(cell.z)+.5));
    bool shadows=f.previousDepth.y>0;
    vec3 diffuse=vec3(0),specular=vec3(0);
    vec4 moment=vec4(0);
    int cluster=KansClusterCell(p);
    KansLightList points=KansClusterList(cluster,0,KansPointLightCount());
    for(int entry=0;entry<points.Count;++entry) {
        int i=KansLightIndex(points,entry);
        vec3 d=KansPointLightPosition(i)-p;
        float d2=dot(d,d);
        if(d2<=1e-8)continue;
        float a=KansPointAttenuation(i,d2);
        if(a<=0)continue;
        vec3 r=KansPointLightRadiance(i)*a*(shadows?pointShadow(i,p):1);
        accumulate(d*inversesqrt(d2),r*KansPointDiffuseScale(i),r*KansPointLightSpecular(i),diffuse,specular,moment);
    }
    KansLightList spots=KansClusterList(cluster,1,KansSpotLightCount());
    for(int entry=0;entry<spots.Count;++entry) {
        int i=KansLightIndex(spots,entry);
        vec3 d=u_Frame.SpotPositionRange[i].xyz-p;
        float a=KansSpotAttenuation(i,d);
        if(a<=0)continue;
        vec3 r=u_Frame.SpotRadianceInner[i].rgb*a*KansSpotCookie(i,p)*(shadows?spotShadow(i,p):1);
        accumulate(normalize(d),r*u_Frame.SpotScales[i].x,r*u_Frame.SpotScales[i].y,diffuse,specular,moment);
    }
    KansLightList areas=KansClusterList(cluster,2,KansAreaLightCount());
    for(int entry=0;entry<areas.Count;++entry) {
        int i=KansLightIndex(areas,entry);
        vec3 d=u_Frame.AreaPositionRange[i].xyz-p;
        if(dot(d,d)>1e-8)
            accumulate(normalize(d),KansAreaApproxRadiance(i,p),vec3(0),diffuse,specular,moment);
    }
    float visibility=shadows&&u_Frame.DirectionalDirection.w>0?directionalShadow(p):1;
    imageStore(diffuseGrid,cell,vec4(min(diffuse,vec3(60000)),visibility));
    imageStore(specularGrid,cell,vec4(min(specular,vec3(60000)),0));
    imageStore(directionGrid,cell,moment*min(1.0,60000.0/max(moment.w,1.0)));
}
)";
    inline constexpr const char* Temporal       = R"(
layout(local_size_x=4,local_size_y=4,local_size_z=4) in;
layout(set=1,binding=1) uniform sampler3D currentScattering;
layout(set=1,binding=2) uniform sampler3D history;
layout(set=1,binding=3,rgba16f) writeonly uniform image3D result;
struct Influence { vec4 positionRange; vec4 directionOuter; };
layout(set=1,binding=4,std430) readonly buffer ChangedLights { Influence changedLights[]; };
layout(set=1,binding=5,std430) readonly buffer ChangeLists { uint indices[]; };
// Fade over the cell radius at either end of a light edit. An unbounded
// non-spot has full influence everywhere, but still retains history.
float lightResponse(ivec3 cell) {
    int count=int(f.temporal.z);
    if(count==0)return 0;
    if(count<0)return 1;
    ivec3 size=ivec3(f.previousDepth.yzw);
    ivec3 tile=cell*size/ivec3(f.grid.xyz);
    int cluster=(tile.z*size.y+tile.y)*size.x+tile.x;
    uint first=indices[cluster],end=indices[cluster+1];
    if(first==end)return 0;
    FroxelSphere sphere=froxelSphere(cell,cellDepths(cell));
    float radius=max(sphere.radius,1e-6),response=0;
    for(uint i=first;i<end;++i) {
        Influence light=changedLights[indices[i]];
        vec3 d=sphere.center-light.positionRange.xyz;
        float edge=light.positionRange.w>0 ? length(d)-light.positionRange.w : -radius;
        if(light.directionOuter.w>0) {
            float axial=dot(d,light.directionOuter.xyz),c=light.directionOuter.w;
            float radial=length(d-axial*light.directionOuter.xyz);
            float sine=sqrt(max(0,1-c*c));
            float side=axial*c+radial*sine<0 ? length(d) : radial*c-axial*sine;
            edge=max(edge,side);
        }
        response=max(response,1-smoothstep(-radius,radius,edge));
        if(response>=1)break;
    }
    return response;
}
vec4 filterHistory(ivec3 cell,vec4 current) {
    if(f.temporal.y==0)return current;
    vec4 previous;
    if(f.temporal.y==2) {
        // An unchanged camera maps to the same froxel. Avoid resampling across logarithmic slices.
        previous=texelFetch(history,cell,0);
    } else {
        vec2 depths=cellDepths(cell);
        vec3 p=worldAt((vec2(cell.xy)+.5)/f.grid.xy,.5*(depths.x+depths.y));
        vec4 old=f.previousVP*vec4(p,1);
        float depth=-(f.previousView*vec4(p,1)).z;
        float slice=log(1+max(0,depth)/.1)/log(1+f.previousDepth.x/.1);
        vec3 uvw=vec3(old.xy/old.w*.5+.5,slice);
        if(!(old.w>0&&depth>0&&all(greaterThanEqual(uvw,vec3(0)))&&all(lessThanEqual(uvw,vec3(1)))))return current;
        previous=textureLod(history,uvw,0);
    }
    float weight=f.temporal.x;
    // A light edit changes radiance, never the medium's extinction.
    // With a stationary grid, integrate two samples' worth of time per
    // former update to resolve thin cones. Keep the authored extinction weight.
    float stable=f.temporal.y==2 ? 2*weight/(1+weight) : weight;
    float rgbWeight=mix(stable,min(weight*.75,.65),lightResponse(cell));
    if(current.a==previous.a)return mix(current,previous,rgbWeight);
    // History stores premultiplied scattering. A missing sample has no
    // lighting estimate. Carry the other one with its share of the medium.
    if(current.a==0)return previous*weight;
    if(previous.a==0)return current*(1-weight);
    float extinction=mix(current.a,previous.a,weight);
    vec3 incident=mix(current.rgb/current.a,previous.rgb/previous.a,rgbWeight);
    return vec4(min(incident*extinction,vec3(60000)),extinction);
}
void main() {
    ivec3 cell=ivec3(gl_GlobalInvocationID),size=ivec3(f.grid.xyz); if(any(greaterThanEqual(cell,size)))return;
    vec4 current=texelFetch(currentScattering,cell,0);
    imageStore(result,cell,filterHistory(cell,current));
}
)";
    inline constexpr const char* Integrate  = R"(
layout(local_size_x=8,local_size_y=8) in;
layout(set=1,binding=1) uniform sampler3D scattering;
layout(set=1,binding=2,rgba16f) writeonly uniform image3D integrated;
void main() {
    ivec2 xy=ivec2(gl_GlobalInvocationID.xy); if(any(greaterThanEqual(xy,ivec2(f.grid.xy))))return;
    vec3 sum=vec3(0); float transmittance=1;
    // Axial depth cells must be converted to physical length along this pixel's ray.
    vec2 uv=(vec2(xy)+.5)/f.grid.xy; float rayScale=length(viewAt(uv,1)-viewAt(uv,0));
    for(int z=0;z<int(f.grid.z);++z) {
        vec4 s=texelFetch(scattering,ivec3(xy,z),0);
        float ds=(sliceDepth(float(z+1))-sliceDepth(float(z)))*rayScale;
        float t=exp(-s.a*ds),weight=s.a>.000001 ? (1-t)/s.a : ds;
        sum+=transmittance*s.rgb*weight; transmittance*=t;
        imageStore(integrated,ivec3(xy,z),vec4(min(sum,vec3(60000)),transmittance));
    }
}
)";
} // namespace Kans::FogShaders
