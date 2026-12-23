R"glsl(#ifndef KANS_REFLECTION_PROBES
#define KANS_REFLECTION_PROBES
// Compute callers supply set 0 frame (0), sky (3), visible list (41), cube array (42).
#ifndef KANS3D_ENGINE_GLSL
#include <Kans3D/Frame.glsl>
layout(set=0,binding=3) uniform samplerCube u_PrefilterMap;
#endif
struct KansProbe {
    mat4 localToWorld, worldToLocal;
    vec4 extentRadius, projectionEnabled, offsetBlend, captureIntensity;
    ivec4 slicePriority;
};
layout(set=0,binding=41,std430) readonly buffer KansReflectionProbes {
    ivec4 header; // count, highest mip, weight visualization
    KansProbe records[];
} kansProbes;
layout(set=0,binding=42) uniform samplerCubeArray kansProbeAtlas;

vec3 KansProbeResolve(vec3 position, vec3 direction, float roughness, vec3 sky) {
    if (kansProbes.header.x == 0) return kansProbes.header.z != 0 ? vec3(128./255.) : sky;
    vec3 radiance = vec3(0), dominant = vec3(0);
    float accumulated = 0., strongest = 0.;
    for (int i=0; i<kansProbes.header.x && accumulated<1.; ++i) {
        KansProbe p = kansProbes.records[i];
        vec3 x = (p.worldToLocal * vec4(position,1)).xyz;
        vec3 edge = p.extentRadius.xyz - abs(x);
        if (any(lessThanEqual(edge, vec3(0)))) continue;
        float radius = p.extentRadius.w;
        float depth = radius>0. ? radius-length(x) : min(edge.x,min(edge.y,edge.z));
        if (depth<=0.) continue;
        float fade = p.offsetBlend.w>0. ? clamp(depth/p.offsetBlend.w,0.,1.) : 1.;
        float weight = fade*(1.-accumulated);
        vec3 ray = direction;
        if (p.projectionEnabled.w>0.) {
            vec3 d = mat3(p.worldToLocal)*direction;
            float t;
            if (radius>0.) {
                float b = dot(x,d);
                t = sqrt(max(0.,b*b + radius*radius-dot(x,x)))-b;
            } else {
                vec3 o = x-p.offsetBlend.xyz;
                vec3 s = mix(vec3(-1.),vec3(1.),greaterThanEqual(d,vec3(0)));
                vec3 dist = (p.projectionEnabled.xyz-s*o)/max(abs(d),vec3(1e-8));
                t = min(dist.x,min(dist.y,dist.z));
                vec3 entry = (-p.projectionEnabled.xyz-s*o)/max(abs(d),vec3(1e-8));
                if (max(entry.x,max(entry.y,entry.z))>t) t=-1.;
            }
            if (t>0.) ray = position + t*direction - p.captureIntensity.xyz;
        }
        // Linear perceptual roughness across the full probe chain, independent of sky's five levels.
        float lod = clamp(roughness,0.,1.)*float(kansProbes.header.y);
        radiance += textureLod(kansProbeAtlas,vec4(ray,float(p.slicePriority.x)),lod).rgb
                    * (weight*p.captureIntensity.w);
        if (weight>strongest) {
            strongest = weight;
            dominant = unpackUnorm4x8(uint(p.slicePriority.z)).rgb*weight;
        }
        accumulated += weight;
    }
    if (kansProbes.header.z!=0) return strongest>0. ? dominant : vec3(128./255.);
    return radiance + sky*(1.-accumulated);
}
vec3 KansProbeSpecular(vec3 position, vec3 direction, float roughness) {
    vec2 cs = u_Frame.EnvironmentInfo.zw;
    vec3 rotated = vec3(cs.x*direction.x-cs.y*direction.z,direction.y,cs.y*direction.x+cs.x*direction.z);
    vec3 sky = textureLod(u_PrefilterMap,rotated,(roughness * 4.0 + float(max(textureQueryLevels(u_PrefilterMap)-8,0)) * smoothstep(.04,.25,roughness))).rgb*u_Frame.EnvironmentInfo.y;
    return KansProbeResolve(position,direction,roughness,sky);
}
#endif
)glsl"
