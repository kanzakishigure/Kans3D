#include "kspch.h"
#include "MaterialShaderInterface.h"
#include <map>
#include <set>
#include "MaterialParameterCollection.h"

namespace Kans
{
    namespace
    {
        const std::map<std::string, std::string>& EngineIncludes()
        {
            static const std::map<std::string, std::string> includes = {
                {
                    "Kans3D/MSDF.glsl",
#include "KansMSDFInclude.h"
                },
                {
                    "Kans3D/ClusterLights.glsl",
#include "KansClusterLightsInclude.h"
                },
                {"Kans3D/RainExposure.glsl", R"(
#ifdef KANS_PATH
layout(set=0,binding=11,std430) readonly buffer CaptureDepth { uint atlas[]; } captureDepth;
#define KANS_DEPTH_BUFFER captureDepth.atlas
#else
#define KANS_DEPTH_BUFFER kansVolumes.atlas
#endif
float KansRainExposure(vec3 world) {
#ifdef KANS_PATH
    int size=int(sqrt(float(captureDepth.atlas.length()-16)));
    int base=0;
#else
    int size=kansVolumes.header.z>>1;
    int base=kansVolumes.header.y*(528+KansSkyWords());
#endif
    if(size<=0) return 1.;
    mat4 transform;
    for(int i=0;i<4;++i)
        for(int j=0;j<4;++j) transform[i][j]=uintBitsToFloat(KANS_DEPTH_BUFFER[base+i*4+j]);
    vec3 p=(transform*vec4(world,1)).xyz;
    if(any(lessThan(p,vec3(0)))||any(greaterThanEqual(p,vec3(1)))) return 1.;
    vec2 uv=p.xy*float(size)-.5, f=fract(uv);
    float exposed=0.;
    for(int k=0;k<4;++k) {
        ivec2 bit=ivec2(k&1,k>>1);
        ivec2 xy=clamp(ivec2(floor(uv))+bit,ivec2(0),ivec2(size-1));
        vec2 w=mix(1.-f,f,vec2(bit));
        float z=uintBitsToFloat(KANS_DEPTH_BUFFER[base+16+xy.y*size+xy.x]);
        exposed+=w.x*w.y*step(p.z,z+.003);
    }
    return exposed;
}
#undef KANS_DEPTH_BUFFER
)"},
                {
                    "Kans3D/IrradianceVolumes.glsl",
#include "KansIrradianceVolumesInclude.h"
                },
                {
                    "Kans3D/ReflectionProbes.glsl",
#include "KansReflectionProbesInclude.h"
                },
                {"Kans3D/RayQuery.glsl", R"(#ifndef KANS_RAY_QUERY_GLSL
#define KANS_RAY_QUERY_GLSL
#ifndef KANS_PIPELINE
#extension GL_EXT_ray_query : require
#endif
// Scene queries define KANS_RAY_ALPHA and bind the instance and geometry tables
// at set 0 slots 2 and 3, plus the standard material texture array at set 1.
#if defined(KANS_RAY_GEOMETRY) || defined(KANS_RAY_ALPHA)
#extension GL_EXT_buffer_reference2 : require
layout(buffer_reference,std430,buffer_reference_align=4) readonly buffer KansVertices { float values[]; };
layout(buffer_reference,std430,buffer_reference_align=4) readonly buffer KansIndices { uint ids[]; };
struct KansGeometry {
    KansIndices indices;
    KansVertices vertices;
    uint indexBytes, firstIndex, uvOffset, stride;
    uint alphaMaterial;
    float factor, cutoff;
    uint surfaceIndex;
    vec4 baseColor, emission;
    uint emissionTexture, normalStride;
    KansVertices normals, positions;
    float time, wetness;
    vec4 spriteRect, spriteColor, spriteRepeat, spriteNormal;
};
vec2 KansHitUV(KansGeometry g, vec2 uv) {
    if(g.spriteRepeat.z == 0.) return uv;
    vec2 repeat = g.spriteRepeat.xy;
    if(any(notEqual(repeat,vec2(1))))
        uv = fract(mix(uv,uv-1.,lessThan(repeat,vec2(0)))*repeat);
    return mix(g.spriteRect.xy,g.spriteRect.zw,uv);
}
layout(set=0,binding=2,std430) readonly buffer KansRecords { uvec4 records[]; };
layout(set=0,binding=3,std430) readonly buffer KansSections { KansGeometry sections[]; };
uint KansVertex(KansGeometry g, uint i) {
    uint index = g.firstIndex + i;
    if (g.indexBytes == 4u) return g.indices.ids[index];
    return (g.indices.ids[index >> 1] >> (16u * (index & 1u))) & 65535u;
}
#ifdef KANS_RAY_ALPHA
#extension GL_EXT_nonuniform_qualifier : require
#ifndef KANS_PATH
#define KANS_BINDLESS_STANDARD
#include <Kans3D/StandardMaterial.glsl>
#endif
vec2 KansUV(KansGeometry g, uint i) {
    uint base = (KansVertex(g, i) * g.stride + g.uvOffset) / 4u;
    return vec2(g.vertices.values[base], g.vertices.values[base+1]);
}
bool KansAlphaPass(uint instance, uint geometry, uint primitive, vec2 b) {
    KansGeometry g = sections[records[instance].z + geometry];
    if (g.alphaMaterial == 0xffffffffu) return true;
    uint i = primitive * 3u;
    vec2 uv = KansUV(g,i) * (1.0-b.x-b.y) + KansUV(g,i+1) * b.x + KansUV(g,i+2) * b.y;
    KansStandardMaterial material = kans_Materials[g.alphaMaterial];
    uv = KansStandardUV(KansHitUV(g,uv), material.Parameters.UVTiling, material.Parameters.UVOffset);
    float alpha = textureLod(kans_MaterialTextures[nonuniformEXT(material.Textures.x)], uv, 0.0).a;
#ifdef KANS_PATH
    if (g.cutoff < 0.) return random01() < alpha * g.factor;
#endif
    return alpha * g.factor >= g.cutoff;
}
#endif
#endif
struct KansRayHit {
    float t;
    uint customIndex;
    uint geometry;
    uint primitive;
    vec2 barycentrics;
    bool frontFace;
};
#ifndef KANS_PIPELINE
bool KansClosestHit(accelerationStructureEXT scene, uint mask, vec3 origin, float tMin,
                    vec3 direction, float tMax, uint flags, out KansRayHit hit) {
    rayQueryEXT query;
    rayQueryInitializeEXT(query, scene, flags, mask, origin, tMin, direction, tMax);
    while (rayQueryProceedEXT(query)) {
        if (rayQueryGetIntersectionTypeEXT(query, false) == gl_RayQueryCandidateIntersectionTriangleEXT
#ifdef KANS_RAY_ALPHA
            && KansAlphaPass(rayQueryGetIntersectionInstanceCustomIndexEXT(query, false),
                             rayQueryGetIntersectionGeometryIndexEXT(query, false),
                             rayQueryGetIntersectionPrimitiveIndexEXT(query, false),
                             rayQueryGetIntersectionBarycentricsEXT(query, false))
#endif
        ) rayQueryConfirmIntersectionEXT(query);
    }
    if (rayQueryGetIntersectionTypeEXT(query, true) != gl_RayQueryCommittedIntersectionTriangleEXT)
        return false;
    hit.t = rayQueryGetIntersectionTEXT(query, true);
    hit.customIndex = rayQueryGetIntersectionInstanceCustomIndexEXT(query, true);
    hit.geometry = rayQueryGetIntersectionGeometryIndexEXT(query, true);
    hit.primitive = rayQueryGetIntersectionPrimitiveIndexEXT(query, true);
    hit.barycentrics = rayQueryGetIntersectionBarycentricsEXT(query, true);
    hit.frontFace = rayQueryGetIntersectionFrontFaceEXT(query, true);
    return true;
}
bool KansAnyHit(accelerationStructureEXT scene, uint mask, vec3 origin, float tMin,
                vec3 direction, float tMax, out float distanceHit) {
    rayQueryEXT query;
    rayQueryInitializeEXT(query, scene, gl_RayFlagsTerminateOnFirstHitEXT, mask, origin, tMin, direction, tMax);
    while (rayQueryProceedEXT(query)) {
        if (rayQueryGetIntersectionTypeEXT(query, false) == gl_RayQueryCandidateIntersectionTriangleEXT
#ifdef KANS_RAY_GEOMETRY
            && (!rayQueryGetIntersectionFrontFaceEXT(query,false) ||
                sections[records[rayQueryGetIntersectionInstanceCustomIndexEXT(query,false)].z+
                         rayQueryGetIntersectionGeometryIndexEXT(query,false)].spriteRepeat.w==0.)
#endif
#ifdef KANS_RAY_ALPHA
            && KansAlphaPass(rayQueryGetIntersectionInstanceCustomIndexEXT(query, false),
                             rayQueryGetIntersectionGeometryIndexEXT(query, false),
                             rayQueryGetIntersectionPrimitiveIndexEXT(query, false),
                             rayQueryGetIntersectionBarycentricsEXT(query, false))
#endif
        ) rayQueryConfirmIntersectionEXT(query);
    }
    bool blocked = rayQueryGetIntersectionTypeEXT(query, true) == gl_RayQueryCommittedIntersectionTriangleEXT;
    distanceHit = blocked ? rayQueryGetIntersectionTEXT(query, true) : tMax;
    return blocked;
}
bool KansAnyHit(accelerationStructureEXT scene, uint mask, vec3 origin, float tMin,
                vec3 direction, float tMax) {
    float distanceHit;
    return KansAnyHit(scene, mask, origin, tMin, direction, tMax, distanceHit);
}
#endif
#endif
)"},
                {"Kans3D/MaterialInstance.glsl", R"(#ifndef KANS3D_MATERIAL_INSTANCE_GLSL
#define KANS3D_MATERIAL_INSTANCE_GLSL
#ifdef KANS_BINDLESS_STANDARD
layout(location = 8) in mat4 kans_InstanceTransform;
layout(location = 12) in mat4 kans_InstanceNormal;
layout(location = 5) flat out uint kans_MaterialIndex;
#define KANS_MATERIAL_TRANSFORM kans_InstanceTransform
#define KANS_MATERIAL_NORMAL_MATRIX kans_InstanceNormal
void KansSetMaterialIndex() { kans_MaterialIndex = uint(kans_InstanceNormal[3][3]); }
#else
#define KANS_MATERIAL_TRANSFORM u_Object.Transform
#define KANS_MATERIAL_NORMAL_MATRIX u_Object.NormalMatrix
void KansSetMaterialIndex() {}
#endif
#endif
)"},
                {"Kans3D/SpriteVertex.glsl", R"(layout(location=11) flat out vec4 kans_SpriteRect;
// Forward the two halves of the pick ID so the fragment stage never needs
// the per-instance normal matrix, even in the shared depth program.
layout(location=12) flat out vec3 kans_SpriteData;
layout(location=13) out vec3 kans_PreviousWorld;
void KansSpriteVertex(inout vec2 uv, inout vec4 color)
{
    mat4 data = KANS_MATERIAL_NORMAL_MATRIX;
    kans_SpriteData = vec3(data[3].w, data[2].w, data[3].z);
    kans_SpriteRect = vec4(0);
    kans_PreviousWorld = vec3(0);
    if (data[3].w < 0.0 && u_Object.MaterialRender.w == -2.0) {
        mat4 pose = KANS_MATERIAL_TRANSFORM;
        kans_PreviousWorld = pose[2].xyz * (uv.x-.5)
            + vec3(pose[0].w,pose[1].w,pose[2].w) * (uv.y-.5)
            + vec3(pose[3].w,data[2].w,data[3].z);
    }
    if (kans_SpriteData.x < 0.0) {
        color = data[0];
        if (all(equal(data[3].xy,vec2(1))))
            uv = mix(data[1].xy,data[1].zw,uv);
        else {
            uv = mix(uv,uv-1.0,lessThan(data[3].xy,vec2(0))) * data[3].xy;
            kans_SpriteRect = data[1];
        }
    }
}
)"},
                {"Kans3D/SpriteFragment.glsl", R"(layout(location=11) flat in vec4 kans_SpriteRect;
layout(location=12) flat in vec3 kans_SpriteData;
layout(location=13) in vec3 kans_PreviousWorld;
#define kans_SpriteMode kans_SpriteData.x
bool KansSpriteFlag(int flag) {
    // A fractional mode cannot alias a bindless material index.
    return (flag == 2 && kans_SpriteMode == 0.5) ||
        (kans_SpriteMode < 0.0 && (int(-kans_SpriteMode) & flag) != 0);
}
vec2 KansSpriteUV(vec2 uv)
{
    return kans_SpriteMode < 0.0 && any(notEqual(kans_SpriteRect,vec4(0))) ?
        mix(kans_SpriteRect.xy,kans_SpriteRect.zw,fract(uv)) : uv;
}
)"},
                {"Kans3D/Surface.glsl", R"(#ifndef KANS_SURFACE_GLSL
#define KANS_SURFACE_GLSL
// World space. ViewDirection points toward the viewer. TangentFrame columns are T,B,N.
// The mesh ABI has one UV set. A zero tangent denotes a degenerate UV mapping.
struct KansSurfaceInput {
    vec3 WorldPosition, GeometricNormal, Normal;
    mat3 TangentFrame;
    vec2 UV0;
    vec4 VertexColor;
    mat4 ObjectToWorld;
    uint InstanceIndex;
    float Time;
    vec3 ViewDirection;
    bool FrontFace;
};
struct KansSurface {
    vec3 BaseColor;
    float Opacity, AlphaClip;
    vec3 Normal;
    float Roughness, Metallic;
    vec3 F0;
    float AO;
    vec3 Emission;
    float Coat, CoatRoughness;
    vec3 CoatNormal, Sheen;
    float SheenRoughness;
    vec3 Transmission;
    float Wetness, Puddle;
    uint ShadingModel;
};
KansSurface KansDefaultSurface(KansSurfaceInput i) {
    return KansSurface(vec3(1),1,0,i.Normal,.5,0,vec3(.04),1,vec3(0),
                       0,0,i.Normal,vec3(0),0,vec3(0),0,0,0u);
}
vec3 KansRestoreNormalZ(vec3 mapped)
{
    // Sampling BC5 supplies zero for blue, which decodes to -1.
    if (mapped.z == -1.0)
        mapped.z = sqrt(max(0.0, 1.0 - dot(mapped.xy, mapped.xy)));
    return mapped;
}
vec3 KansUnpackNormal(sampler2D normalMap, vec2 uv)
{
#ifdef KANS_RAY_TRACING
    vec3 encoded = textureLod(normalMap, uv, 0.0).xyz;
#else
    vec3 encoded = texture(normalMap, uv).xyz;
#endif
    return normalize(KansRestoreNormalZ(encoded * 2.0 - 1.0));
}
// Four registers. Binary16 for finite material values and unit-vector
// components. The high half of the last word stores the model verbatim.
struct KansPackedSurface { uvec4 a, b, c, d; };
KansPackedSurface KansPackSurface(KansSurface s)
{
    return KansPackedSurface(
        uvec4(packHalf2x16(s.BaseColor.xy), packHalf2x16(vec2(s.BaseColor.z,s.Opacity)),
              packHalf2x16(vec2(s.AlphaClip,s.AO)), packHalf2x16(vec2(s.Roughness,s.Metallic))),
        uvec4(packHalf2x16(s.Normal.xy), packHalf2x16(vec2(s.Normal.z,s.Coat)),
              packHalf2x16(s.CoatNormal.xy), packHalf2x16(vec2(s.CoatNormal.z,s.CoatRoughness))),
        uvec4(packHalf2x16(s.F0.xy), packHalf2x16(vec2(s.F0.z,s.Wetness)),
              packHalf2x16(s.Sheen.xy), packHalf2x16(vec2(s.Sheen.z,s.SheenRoughness))),
        uvec4(packHalf2x16(s.Emission.xy), packHalf2x16(vec2(s.Emission.z,s.Puddle)),
              packHalf2x16(s.Transmission.xy), packHalf2x16(vec2(s.Transmission.z,0)) | (s.ShadingModel << 16)));
}
KansSurface KansUnpackSurface(KansPackedSurface p)
{
    KansSurface s;
    s.BaseColor.xy = unpackHalf2x16(p.a.x);
    vec2 v = unpackHalf2x16(p.a.y); s.BaseColor.z = v.x; s.Opacity = v.y;
    v = unpackHalf2x16(p.a.z); s.AlphaClip = v.x; s.AO = v.y;
    v = unpackHalf2x16(p.a.w); s.Roughness = v.x; s.Metallic = v.y;
    s.Normal.xy = unpackHalf2x16(p.b.x);
    v = unpackHalf2x16(p.b.y); s.Normal.z = v.x; s.Coat = v.y;
    s.CoatNormal.xy = unpackHalf2x16(p.b.z);
    v = unpackHalf2x16(p.b.w); s.CoatNormal.z = v.x; s.CoatRoughness = v.y;
    s.F0.xy = unpackHalf2x16(p.c.x);
    v = unpackHalf2x16(p.c.y); s.F0.z = v.x; s.Wetness = v.y;
    s.Sheen.xy = unpackHalf2x16(p.c.z);
    v = unpackHalf2x16(p.c.w); s.Sheen.z = v.x; s.SheenRoughness = v.y;
    s.Emission.xy = unpackHalf2x16(p.d.x);
    v = unpackHalf2x16(p.d.y); s.Emission.z = v.x; s.Puddle = v.y;
    s.Transmission = vec3(unpackHalf2x16(p.d.z),unpackHalf2x16(p.d.w).x);
    s.ShadingModel = p.d.w >> 16;
    return s;
}
struct KansLightingContext {
    KansSurfaceInput Input;
    vec3 ViewVector;
    vec3 ReferencePoint;
};
#endif
)"},
                {"Kans3D/SurfaceFrame.glsl", R"(mat3 KansSurfaceFrame(vec2 uv)
{
    vec3 N = normalize(v_Normal);
    vec3 T = v_Tangent.xyz - N * dot(N, v_Tangent.xyz);
    vec3 B;
#ifdef KANS_PLANE_LIGHTING
    // Joint translations and shape keys bend triangles without rotating a vertex tangent.
    bool bent = kans_SpriteMode <= -64. && (KansPlaneFlags(int(-kans_SpriteMode) >> 6) & 8) != 0;
#else
    const bool bent = false;
#endif
    if (!bent && dot(T, T) > 1e-8 && abs(v_Tangent.w) > 1e-8)
    {
        T = normalize(T);
        B = cross(N, T) * sign(v_Tangent.w);
    }
    else
    {
        vec3 q1 = dFdx(v_WorldPosition), q2 = dFdy(v_WorldPosition);
        vec2 st1 = dFdx(uv), st2 = dFdy(uv);
        float determinantUV = st1.x * st2.y - st1.y * st2.x;
        T = (q1 * st2.y - q2 * st1.y) * sign(determinantUV);
        // Measure a bent tangent per UV unit, independent of zoom and atlas size.
        if (bent && determinantUV != 0.) T /= abs(determinantUV);
        T -= N * dot(N, T);
        if (dot(T, T) < 1e-8 || (!bent && abs(determinantUV) < 1e-8))
            return mat3(vec3(0),vec3(0),N);
        T = normalize(T);
        // Recover +V in world space. The sign of the screen-space UV
        // determinant alone changes when framebuffer Y changes direction.
        vec3 derivativeB = (q2 * st1.x - q1 * st2.x) * sign(determinantUV);
        B = cross(N, T) * sign(dot(cross(N, T), derivativeB));
    }

    return mat3(T,B,N);
}

)"},
                {"Kans3D/SurfaceDetail.glsl", R"(#ifndef KANS3D_SURFACE_DETAIL
#define KANS3D_SURFACE_DETAIL
vec2 KansParallaxUV(sampler2D heights, vec2 uv, vec2 dx, vec2 dy, vec3 viewTS, float scale, float steps)
{
    // Fade from 32 to 16 pixels per UV repeat. Beyond this point skip even the first fetch.
    scale *= 1.0 - smoothstep(1.0/32, 1.0/16, max(length(dx), length(dy)));
    if (scale <= 0) return uv;
    float cosine = clamp(abs(viewTS.z), .05, 1.0);
    int count = int(round(mix(clamp(steps,4,64), 4.0, cosine)));
    vec2 delta = -viewTS.xy * scale / (cosine * count);
    float previous = 1.0 - textureGrad(heights,uv,dx,dy).r;
    if (previous <= 0) return uv;
    for (int i=1; i<=count; ++i) {
        vec2 sampleUV = uv + delta * i;
        float gap = 1.0 - textureGrad(heights,sampleUV,dx,dy).r - float(i)/count;
        if (gap <= 0) return sampleUV + delta * (gap / (previous-gap));
        previous = gap;
    }
    return uv;
}
vec3 KansBlendDetailNormal(vec3 base, vec3 detail)
{
    vec3 t = normalize(base) + vec3(0,0,1);
    vec3 u = normalize(detail) * vec3(-1,-1,1);
    return t * dot(t,u) / max(t.z,1e-6) - u;
}
void KansApplyWetness(float wet, float puddle, float metal, vec3 geometric,
                      inout vec3 albedo, inout float roughness, inout vec3 normal)
{
    if (wet <= 0) return;
    float porosity = smoothstep(.2,.9,roughness) * (1.0-metal);
    albedo = mix(albedo,albedo*albedo,wet*porosity);
    roughness = mix(mix(roughness,min(.18,roughness),wet),.02,puddle);
    if (puddle > 0) normal = normalize(mix(normal,geometric,puddle));
}
#endif
)"},
                {"Kans3D/StandardMaterial.glsl", R"(#ifndef KANS3D_STANDARD_MATERIAL_GLSL
#define KANS3D_STANDARD_MATERIAL_GLSL
#ifdef KANS_BINDLESS_STANDARD
#extension GL_EXT_nonuniform_qualifier : require
#ifndef KANS_RAY_ALPHA
layout(location = 5) flat in uint kans_MaterialIndex;
#endif
struct KansStandardParameters
#else
layout(set = 1, binding = 0, std140) uniform StandardParameters
#endif
{
    vec4 BaseColor;
    float Metallic;
    float Roughness;
    vec3 EmissiveColor;
    float EmissiveIntensity;
    float NormalStrength;
    float OcclusionStrength;
    vec2 UVTiling;
    vec2 UVOffset;
    float VertexColorStrength;
    float ClearcoatStrength;
    float ClearcoatRoughness;
    float SheenRoughness;
    vec3 SheenColor;
    float HeightScale;
    vec2 DetailUVTiling;
    float ParallaxSteps;
    float DetailNormalStrength;
    float Wetness;
    float ReceiveSceneWetness;
    float PuddleLevel;
    float TransmissionEnabled;
    vec3 TransmissionColor;
    float TransmissionStrength;
    vec3 SubsurfaceRadius;
    float SubsurfaceScale;
    float SubsurfaceWeight;
    float SubsurfaceAnisotropy;
#ifdef KANS_BINDLESS_STANDARD
};
// A 256-byte row keeps writes to independent live rows in separate non-coherent atoms.
struct KansStandardMaterial {
    KansStandardParameters Parameters;
    uvec4 Textures;
    uvec4 EmissiveTexture;
    uvec4 SurfaceTextures;
    uvec4 Coverage;

};
layout(set = 1, binding = 0, std140) readonly buffer KansMaterials { KansStandardMaterial kans_Materials[]; };
layout(set = 1, binding = 1) uniform sampler2D kans_MaterialTextures[];
#define KANS_STANDARD_PARAMETERS kans_Materials[kans_MaterialIndex].Parameters
#define KANS_MATERIAL_ALPHA_CUTOFF uintBitsToFloat(kans_Materials[kans_MaterialIndex].Coverage.y)
#define KANS_STANDARD_TEXTURE(slot) kans_MaterialTextures[nonuniformEXT(kans_Materials[kans_MaterialIndex].slot)]
#define BaseColorMap KANS_STANDARD_TEXTURE(Textures.x)
#define NormalMap KANS_STANDARD_TEXTURE(Textures.y)
#define MetallicRoughnessMap KANS_STANDARD_TEXTURE(Textures.z)
#define OcclusionMap KANS_STANDARD_TEXTURE(Textures.w)
#define EmissiveMap KANS_STANDARD_TEXTURE(EmissiveTexture.x)
#define ClearcoatMap KANS_STANDARD_TEXTURE(EmissiveTexture.y)
#define ClearcoatNormalMap KANS_STANDARD_TEXTURE(EmissiveTexture.z)
#define HeightMap KANS_STANDARD_TEXTURE(SurfaceTextures.x)
#define DetailNormalMap KANS_STANDARD_TEXTURE(SurfaceTextures.y)
#define PuddleMap KANS_STANDARD_TEXTURE(SurfaceTextures.z)
#define SubsurfaceMap KANS_STANDARD_TEXTURE(Coverage.x)
#define TransmissionMap KANS_STANDARD_TEXTURE(SurfaceTextures.w)
#define SheenMap KANS_STANDARD_TEXTURE(EmissiveTexture.w)
#else
} p;
#define KANS_STANDARD_PARAMETERS p
layout(set = 1, binding = 1) uniform sampler2D BaseColorMap;
#ifndef KANS_STANDARD_ALPHA_ONLY
layout(set = 1, binding = 2) uniform sampler2D NormalMap;
layout(set = 1, binding = 3) uniform sampler2D MetallicRoughnessMap;
layout(set = 1, binding = 4) uniform sampler2D OcclusionMap;
layout(set = 1, binding = 5) uniform sampler2D EmissiveMap;
layout(set = 1, binding = 6) uniform sampler2D ClearcoatMap;
layout(set = 1, binding = 7) uniform sampler2D ClearcoatNormalMap;
layout(set = 1, binding = 8) uniform sampler2D SheenMap;
layout(set = 1, binding = 9) uniform sampler2D HeightMap;
layout(set = 1, binding = 10) uniform sampler2D DetailNormalMap;
layout(set = 1, binding = 11) uniform sampler2D PuddleMap;
layout(set = 1, binding = 12) uniform sampler2D TransmissionMap;
layout(set = 1, binding = 13) uniform sampler2D SubsurfaceMap;
#endif
#endif
vec2 KansStandardUV(vec2 uv, vec2 tiling, vec2 offset) {
    return uv * tiling + offset;
}
vec4 KansStandardTint(vec4 color, float strength) {
    return mix(vec4(1), color, strength);
}
#endif
)"},
                {"Kans3D/Engine.glsl", R"(#ifndef KANS3D_ENGINE_GLSL
#define KANS3D_ENGINE_GLSL
// Optional fragment output: R reactivity, G content/composition change, each [0,1].
// Declare with KANS_TEMPORAL_RESPONSE; assign kans_TemporalResponse in main.
#define KANS_TEMPORAL_RESPONSE layout(location=3) out vec2 kans_TemporalResponse
#define KANS_LIGHT_COUNT 4
#define KANS_POINT_LIGHT_LIMIT 16
#define KANS_SPOT_LIGHT_LIMIT 64
#define KANS_AREA_LIGHT_LIMIT 16
// Engine data (descriptor set 0). Lighting positions and directions are in world space.
layout(set = 0, binding = 0, std140) uniform KansFrame
{
    mat4  ViewProjection;
    vec4  CameraPosition;
    vec4  LightPositions[KANS_LIGHT_COUNT];
    vec4  LightColors[KANS_LIGHT_COUNT];  // PBR radiance
    vec4  LightDiffuse[KANS_LIGHT_COUNT]; // diffuse intensity for non-PBR shading
    float Time;
    float DebugView;
    vec2 FramePadding;
    vec4 PointPositions[KANS_POINT_LIGHT_LIMIT];
    vec4 PointRadiance[KANS_POINT_LIGHT_LIMIT];
    vec4 PointSpecular[KANS_POINT_LIGHT_LIMIT];
    vec4 DirectionalDirection;
    vec4 DirectionalRadiance;
    vec4 DirectionalSpecular;
    vec4 DirectionalAmbient; // RGB ambient, W scene surface wetness
    vec4 LightingInfo;
    mat4 CascadeViewProjection[4];
    vec4 CascadeSplits;
    vec4 CascadeBlendStarts;
    vec4 CascadeTexel[4];
    vec4 ShadowInfo;
    vec4 ShadowCameraDepth;
    vec4 PointShadowIndices[4];
    vec4 PointShadowPositionRange[4];
    vec4 PointShadowParams[4];
    vec4 ShadowPass;
    vec4 ShadowPassPosition;
    vec4 PointShadowSourceRadius;
    vec4 EnvironmentInfo; // diffuse, specular, cos(rotation), sin(rotation).
    mat4 View; // World to view: right-handed, -Z forward, +Y up.
    mat4 Projection; // View to device clip (same correction as ViewProjection).
    mat4 InverseView;
    mat4 InverseProjection;
    mat4 ViewProjectionNoJitter;
    mat4 PreviousViewProjectionNoJitter;
    vec4 Jitter;
    vec4 SpotPositionRange[KANS_SPOT_LIGHT_LIMIT];
    vec4 SpotDirectionOuter[KANS_SPOT_LIGHT_LIMIT];
    vec4 SpotRadianceInner[KANS_SPOT_LIGHT_LIMIT];
    vec4 SpotScales[KANS_SPOT_LIGHT_LIMIT];
    vec4 PointDiffuseScales[4];
    vec4 DirectionalScales;
    vec4 PointRanges[4];
    mat4 SpotViewProjection[KANS_SPOT_LIGHT_LIMIT];
    vec4 SpotShadowRect[KANS_SPOT_LIGHT_LIMIT];
    vec4 SpotShadowParams[KANS_SPOT_LIGHT_LIMIT];
    vec4 SpotCookieTransform[KANS_SPOT_LIGHT_LIMIT];
    vec4 SpotCookieRect[KANS_SPOT_LIGHT_LIMIT];
    vec4 AreaPositionRange[KANS_AREA_LIGHT_LIMIT];
    vec4 AreaRightWidth[KANS_AREA_LIGHT_LIMIT];
    vec4 AreaUpHeight[KANS_AREA_LIGHT_LIMIT];
    vec4 AreaRadiance[KANS_AREA_LIGHT_LIMIT];
    vec4 AreaScales[KANS_AREA_LIGHT_LIMIT];
    vec4 AreaSourceSize[KANS_AREA_LIGHT_LIMIT];


} u_Frame;
// KANS_RENDER_TEXTURE is defined by the engine for the render-texture fragment variant.
// Use #ifdef KANS_RENDER_TEXTURE to select KansRenderTextureUV() instead of mesh-space UVs.
// UV origin is top-left; pixel centers cover (0,1). Material set-1 layouts must stay identical.
// u_Frame.Time is the ordinary frame time. FramePadding carries inverse target size for render textures and bent normals.
#ifdef KANS_FRAGMENT_STAGE
vec2 KansRenderTextureUV() { return gl_FragCoord.xy * u_Frame.FramePadding; }
#endif
int KansPointLightCount() { return clamp(int(u_Frame.LightingInfo.x), 0, KANS_POINT_LIGHT_LIMIT); }
float KansExposure() { return u_Frame.LightingInfo.y; }
vec3 KansPointLightPosition(int i) { return u_Frame.PointPositions[i].xyz; }
vec3 KansPointLightRadiance(int i) { return u_Frame.PointRadiance[i].rgb; }
vec3 KansPointLightSpecular(int i) { return u_Frame.PointSpecular[i].rgb; }
vec3 KansDirectionalToLight() { return -u_Frame.DirectionalDirection.xyz; }
vec3 KansDirectionalRadiance() { return u_Frame.DirectionalRadiance.rgb; }
vec3 KansDirectionalAmbient() { return u_Frame.DirectionalAmbient.rgb; }

layout(set = 0, binding = 1, std140) uniform KansObject
{
    mat4 Transform;
    mat4 NormalMatrix;
    vec4 MaterialRender; // x: alpha mode (0 opaque / 1 mask / 2 blend), y: cutoff, z: double-sided
} u_Object;
layout(set = 0, binding = 2) uniform samplerCube u_IrradianceMap;
layout(set = 0, binding = 3) uniform samplerCube u_PrefilterMap;
layout(set = 0, binding = 4) uniform sampler2D   u_BrdfLUT;

#endif
)"},
                {"Kans3D/PostProcess.glsl", R"(#ifndef KANS3D_POST_PROCESS_GLSL
#define KANS3D_POST_PROCESS_GLSL
#ifndef KANS_FRAGMENT_STAGE
#error PostProcess.glsl is fragment only
#endif
#include <Kans3D/Frame.glsl>
// Set 0: shared KansFrame=0, linear-clamp colour=11, point-clamp device depth=12,
// custom device depth=13, unsigned custom stencil=14. Set 1 is material-owned.
layout(set=0, binding=11) uniform sampler2D kans_PostColor;
layout(set=0, binding=12) uniform sampler2D kans_PostDepth;
layout(set=0, binding=13) uniform sampler2D kans_CustomDepth;
layout(set=0, binding=14) uniform usampler2D kans_CustomStencil;
layout(set=0, binding=15) uniform sampler2D kans_RenderLayers;
vec2 KansViewportSize() { return vec2(textureSize(kans_PostColor, 0)); }
vec2 KansTexelSize() { return 1.0 / KansViewportSize(); }
vec2 KansPostUV() { return gl_FragCoord.xy * KansTexelSize(); }
vec4 KansSceneColor(vec2 uv) { return texture(kans_PostColor, uv); }
float KansSceneDepth(vec2 uv) { return texture(kans_PostDepth, uv).r; }
vec3 KansViewPosition(vec2 uv)
{
    vec4 p = u_Frame.InverseProjection * vec4(uv * 2.0 - 1.0, KansSceneDepth(uv), 1.0);
    return p.xyz / p.w;
}
float KansLinearDepth(vec2 uv) { return -KansViewPosition(uv).z; }
vec3 KansWorldPosition(vec2 uv) { return (u_Frame.InverseView * vec4(KansViewPosition(uv), 1)).xyz; }
vec3 KansSceneNormal(vec2 uv)
{
    // Geometric world normal reconstructed from depth; normal maps are not included.
    vec2 t = KansTexelSize();
    vec2 lo = t * 0.5, hi = vec2(1) - lo;
    vec3 p = KansViewPosition(uv);
    vec3 l = KansViewPosition(clamp(uv - vec2(t.x,0), lo, hi));
    vec3 r = KansViewPosition(clamp(uv + vec2(t.x,0), lo, hi));
    vec3 u = KansViewPosition(clamp(uv - vec2(0,t.y), lo, hi));
    vec3 d = KansViewPosition(clamp(uv + vec2(0,t.y), lo, hi));
    vec3 dx = abs(p.z-l.z) < abs(r.z-p.z) ? p-l : r-p;
    vec3 dy = abs(p.z-u.z) < abs(d.z-p.z) ? p-u : d-p;
    vec3 n = cross(dy, dx);
    if (dot(n,n) < 1e-20) n = vec3(0,0,1);
    if (dot(n,-p) < 0.0) n = -n;
    return normalize(transpose(mat3(u_Frame.View)) * normalize(n));
}
vec3 KansWorldNormal(vec2 uv) { return KansSceneNormal(uv); }
uint KansRenderLayers(vec2 uv)
{
    return packUnorm4x8(texture(kans_RenderLayers,uv));
}
float KansCustomDepth(vec2 uv) { return texture(kans_CustomDepth, uv).r; }
uint KansCustomStencil(ivec2 pixel)
{
    return texelFetch(kans_CustomStencil, clamp(pixel, ivec2(0), textureSize(kans_CustomStencil,0)-1), 0).r;
}
#endif
)"},
                {"Kans3D/Alpha.glsl", R"(#ifndef KANS3D_ALPHA_GLSL
#define KANS3D_ALPHA_GLSL
#include <Kans3D/Engine.glsl>
#ifndef KANS_MATERIAL_ALPHA_CUTOFF
#define KANS_MATERIAL_ALPHA_CUTOFF u_Object.MaterialRender.y
#endif
// Fragment-stage helpers. Call with the final base colour alpha, before any debug-view return.
void KansAlphaClip(float alpha)
{
    if (u_Object.MaterialRender.x == 1.0 && alpha < KANS_MATERIAL_ALPHA_CUTOFF)
        discard;
    if (u_Object.MaterialRender.x == 3.0)
    {
        // Fixed 4x4 Bayer pattern at pixel centres, independent of submission and time.
        const int bayer[16] = int[](0,8,2,10,12,4,14,6,3,11,1,9,15,7,13,5);
        ivec2 p = ivec2(floor(gl_FragCoord.xy)) & 3;
        if (alpha <= (float(bayer[p.y*4+p.x])+0.5)/16.0) discard;
    }
}
float KansOutputAlpha(float alpha)
{
    if (u_Object.MaterialRender.x == 4.0)
        return clamp((alpha-KANS_MATERIAL_ALPHA_CUTOFF)/max(fwidth(alpha), 1e-4)+0.5, 0.0, 1.0);
    return (u_Object.MaterialRender.x == 2.0 || u_Object.MaterialRender.x == 5.0 || u_Object.MaterialRender.x == 6.0 || u_Object.MaterialRender.x == 7.0) ? alpha : 1.0;
}
#endif
)"},
                {"Kans3D/SpriteCoverage.glsl",
                 R"(// Run after the Surface has applied its own clipping and material alpha test.
// Negative object flags select picking and motion draws.
bool KansSpriteCoverage(vec3 world, float opacity, out vec4 result)
{
    if (u_Object.MaterialRender.w == -1.0) {
        if ((u_Object.MaterialRender.x == 2.0 || u_Object.MaterialRender.x >= 6.0) && opacity <= 0.0) discard;
        uint id = uint(kans_SpriteData.y) | (uint(kans_SpriteData.z) << 16);
        result = unpackUnorm4x8(id);
        return true;
    }
    if (u_Object.MaterialRender.w == -2.0) {
        vec4 current = u_Frame.ViewProjectionNoJitter * vec4(world,1);
        vec4 previous = u_Frame.PreviousViewProjectionNoJitter * vec4(kans_PreviousWorld,1);
        result = vec4((previous.xy/previous.w-current.xy/current.w)*.5,0,0);
        return true;
    }
    return false;
}
)"},
                {"Kans3D/DepthNormals.glsl", R"(#ifndef KANS3D_DEPTH_NORMALS_GLSL
#define KANS3D_DEPTH_NORMALS_GLSL
// DepthNormals passes must match Main's vertex positions and alpha coverage.
// Location 0 is RG octahedral world normal [0,1], B perceptual roughness, A flag 1.
vec2 KansEncodeNormal(vec3 normal)
{
    normal /= abs(normal.x) + abs(normal.y) + abs(normal.z);
    vec2 oct = normal.xy;
    if (normal.z < 0.0)
        oct = (1.0 - abs(oct.yx)) * mix(vec2(-1), vec2(1), greaterThanEqual(oct, vec2(0)));
    return oct * 0.5 + 0.5;
}
vec4 KansNormalRoughness(vec3 worldNormal, float perceptualRoughness)
{
    return vec4(KansEncodeNormal(normalize(worldNormal)), clamp(perceptualRoughness, 0.0, 1.0), 1.0);
}
#endif
)"},
                {"Kans3D/ShadowCaster.glsl", R"(#ifndef KANS3D_SHADOW_CASTER_GLSL
#define KANS3D_SHADOW_CASTER_GLSL
#include <Kans3D/Alpha.glsl>
#include <Kans3D/ShadowDepth.glsl>
#endif
)"},
                {"Kans3D/ShadowDepth.glsl", R"(#ifndef KANS3D_SHADOW_DEPTH_GLSL
#define KANS3D_SHADOW_DEPTH_GLSL
// ShadowCaster fragments call this after KansAlphaClip, including for point cubes.
void KansWriteShadowDepth(vec3 worldPos)
{
    if (u_Frame.ShadowPass.x == 2.0)
    {
        float depth = length(worldPos - u_Frame.ShadowPassPosition.xyz) / u_Frame.ShadowPassPosition.w;
        float slope = max(abs(dFdx(depth)), abs(dFdy(depth)));
        gl_FragDepth = clamp(depth + u_Frame.ShadowPass.y * 1e-6 + u_Frame.ShadowPass.z * slope, 0.0, 1.0);
    }
    else gl_FragDepth = gl_FragCoord.z;
}
#endif
)"},
                {"Kans3D/SmoothNormal.glsl", R"(#ifndef KANS3D_SMOOTH_NORMAL_GLSL
#define KANS3D_SMOOTH_NORMAL_GLSL
layout(location = 7) in vec3 a_SmoothNormal;
// Mesh-space normal, rotated by the engine skinning prologue; morphs leave it unchanged.
vec3 KansSmoothNormal() { return a_SmoothNormal; }
#endif
)"},
                {"Kans3D/VertexSource.glsl", R"(#ifndef KANS3D_VERTEX_SOURCE_GLSL
#define KANS3D_VERTEX_SOURCE_GLSL
// Generic values supplied by a procedural vertex source; defaults support ordinary meshes.
vec4 KansVertexColor = vec4(1);
vec4 KansVertexDynamicMaterialParameter = vec4(0);
vec3 KansVertexSubUV = vec3(0);
vec2 KansVertexUV1 = vec2(0);
#endif
)"},
                {"Kans3D/VertexInput.glsl", R"(#ifndef KANS3D_VERTEX_INPUT_GLSL
#define KANS3D_VERTEX_INPUT_GLSL
// Engine mesh vertex layout.
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_UV;
layout(location = 3) in vec4 a_Color;
layout(location = 4) in vec4 a_Tangent;
// A private copy makes this independent of the deformation prologue's position alias.
vec3 kans_RestPosition = a_Position;
vec3 KansRestPosition() { return kans_RestPosition; }
#endif
)"},
                {"Kans3D/ParticleLighting.glsl", R"(#ifndef KANS3D_PARTICLE_LIGHTING_GLSL
#define KANS3D_PARTICLE_LIGHTING_GLSL
// Shader programs have no shading-model enum. This opt-in extends their lit path;
// ordinary meshes keep PBR, and procedural particle sources select diffuse vertex evaluation.
#ifndef KANS_PARTICLE_PIXEL_ONLY
#ifdef KANS_FRAGMENT_STAGE
layout(location = 15) in vec3 kans_ParticleDiffuse;
#ifndef KANS_PARTICLE_DIFFUSE_ONLY
layout(location = 16) in vec3 kans_ParticleAmbient;
layout(location = 17) in vec3 kans_ParticlePositiveX;
layout(location = 18) in vec3 kans_ParticlePositiveY;
layout(location = 19) in vec3 kans_ParticlePositiveZ;
layout(location = 20) in vec3 kans_ParticleNegativeX;
layout(location = 21) in vec3 kans_ParticleNegativeY;
layout(location = 22) in vec3 kans_ParticleNegativeZ;
#endif
layout(location = 23) flat in float kans_ParticleLightingMode;
layout(location = 24) flat in float kans_DirectionalTransmittance;
#else
float KansParticleEvaluation = 0.0;
float KansParticleTransmittance = 1.0;
layout(location = 15) out vec3 kans_ParticleDiffuse;
#ifndef KANS_PARTICLE_DIFFUSE_ONLY
layout(location = 16) out vec3 kans_ParticleAmbient;
layout(location = 17) out vec3 kans_ParticlePositiveX;
layout(location = 18) out vec3 kans_ParticlePositiveY;
layout(location = 19) out vec3 kans_ParticlePositiveZ;
layout(location = 20) out vec3 kans_ParticleNegativeX;
layout(location = 21) out vec3 kans_ParticleNegativeY;
layout(location = 22) out vec3 kans_ParticleNegativeZ;
#endif
layout(location = 23) flat out float kans_ParticleLightingMode;
layout(location = 24) flat out float kans_DirectionalTransmittance;
#endif
#endif
#ifndef KANS_PARTICLE_PIXEL_ONLY
#ifdef KANS_FRAGMENT_STAGE
#define KANS_DIRECTIONAL_TRANSMITTANCE clamp(kans_DirectionalTransmittance, 0.0, 1.0)
#else
#define KANS_DIRECTIONAL_TRANSMITTANCE clamp(KansParticleTransmittance, 0.0, 1.0)
#endif
#endif
#include <Kans3D/Lighting.glsl>
#ifdef KANS_PARTICLE_VOLUME
layout(set = 2, binding = 4) uniform sampler3D kans_VolumeDiffuse;
layout(set = 2, binding = 5) uniform sampler3D kans_VolumeSpecular;
layout(set = 2, binding = 6) uniform sampler3D kans_VolumeDirection;
vec3 KansParticleVolumeUV(vec3 worldPos)
{
    vec4 viewPos = u_Frame.View * vec4(worldPos, 1);
    vec4 clip = u_Frame.Projection * viewPos;
    vec4 front = u_Frame.InverseProjection[3];
    vec4 back = front + u_Frame.InverseProjection[2];
    float start = min(0.0, -front.z / front.w);
    float end = -back.z / back.w;
    float z = log(1.0 + 10.0 * max(-viewPos.z - start, 0.0)) / log(1.0 + 10.0 * max(end - start, 0.1));
    return vec3(clip.xy / clip.w * .5 + .5, z);
}
vec4 KansParticleVolumeLobe(vec3 uv)
{
    vec4 moment = textureLod(kans_VolumeDirection, uv, 0);
    float magnitude = length(moment.xyz);
    return vec4(magnitude > 1e-6 ? moment.xyz / magnitude : vec3(0, 0, 1),
                clamp(magnitude / max(moment.w, 1e-6), 0.0, 1.0));
}
vec3 KansShadeVolumePbr(vec3 albedo, float metallic, float roughness, float ao, vec3 N, vec3 worldPos, KansStandardLayers layers)
{
    roughness = clamp(roughness, 0.04, 1.0);
    metallic = clamp(metallic, 0.0, 1.0);
    vec3 V = normalize(u_Frame.CameraPosition.xyz - worldPos);
    float NdotV = max(dot(N, V), 0.0);
    vec3 F0 = mix(vec3(0.04), albedo, metallic);
    vec3 F = F0 + (max(vec3(1.0 - roughness), F0) - F0) * pow(1.0 - NdotV, 5.0);
    vec3 kD = (1.0 - F) * (1.0 - metallic);
    KansEnergy energy = KansGgxEnergy(F0,F,NdotV,roughness);
    vec3 specularIrradiance;
    vec3 irradiance = KansMaterialIrradiance(worldPos,N,V,specularIrradiance);
    vec3 kdIBL = (1-energy.singleScatter-energy.multiScatter)*(1-metallic);
    vec3 ambient = (kdIBL*irradiance+KansDirectionalAmbient())*albedo*ao;
    ambient += KansIndirectSpecular(energy,worldPos,N,V,roughness,ao,specularIrradiance,vec4(0));
    vec3 uv = KansParticleVolumeUV(worldPos);
    vec4 diffuse = textureLod(kans_VolumeDiffuse, uv, 0);
    vec3 specular = textureLod(kans_VolumeSpecular, uv, 0).rgb;
    vec4 lobe = KansParticleVolumeLobe(uv);
    vec3 direction = KansDirectPbr(albedo, metallic, roughness, N, V, lobe.xyz, diffuse.rgb, vec3(0), 1.0) +
                     KansDirectPbr(albedo, metallic, roughness, N, V, lobe.xyz, specular, energy.direct, 0.0);
    vec3 direct = mix(kD * albedo * diffuse.rgb * (.25 / KANS_PI), direction, lobe.w);
    if (u_Frame.DirectionalDirection.w != 0.0)
        direct += KansDirectPbr(albedo, metallic, roughness, N, V, KansDirectionalToLight(), KansDirectionalRadiance(),
                                u_Frame.DirectionalSpecular.rgb*energy.direct, u_Frame.DirectionalScales.x) *
                  (diffuse.a * KANS_DIRECTIONAL_TRANSMITTANCE);
    return ambient + direct;
}
vec3 KansShadeVolumePbr(vec3 albedo, float metallic, float roughness, float ao, vec3 N, vec3 worldPos)
{
    return KansShadeVolumePbr(albedo,metallic,roughness,ao,N,worldPos,KansNoLayers(N));
}
#endif
mat3 KansParticleFrame(vec3 normal, vec3 tangent)
{
    vec3 N = normalize(normal);
    vec3 T = tangent - N * dot(N, tangent);
    if (dot(T, T) < 1e-10)
        T = cross(abs(N.y) < .99 ? vec3(0, 1, 0) : vec3(1, 0, 0), N);
    T = normalize(T);
    return mat3(T, cross(N, T), N);
}
void KansParticleAddLight(vec3 L, vec3 radiance, mat3 frame, inout vec3 diffuse, inout vec3 axes[6])
{
    diffuse += radiance * max(dot(frame[2], L), 0.0);
#ifndef KANS_PARTICLE_DIFFUSE_ONLY
    vec3 local = transpose(frame) * L;
    for (int i = 0; i < 3; ++i)
    {
        axes[i] += radiance * max(local[i], 0.0);
        axes[i + 3] += radiance * max(-local[i], 0.0);
    }
#endif
}
void KansEvaluateParticleLighting(vec3     worldPos,
                                  vec3     normal,
                                  vec3     tangent,
                                  out vec3 diffuse,
                                  out vec3 ambient,
                                  out vec3 axes[6])
{
    mat3 frame = KansParticleFrame(normal, tangent);
    ambient    = KansEnvironmentDiffuse(worldPos,frame[2],normalize(u_Frame.CameraPosition.xyz-worldPos)) + KansDirectionalAmbient();
    diffuse    = ambient;
    for (int i = 0; i < 6; ++i)
        axes[i] = vec3(0);
    if (u_Frame.DirectionalDirection.w != 0.0)
        KansParticleAddLight(
            KansDirectionalToLight(), KansDirectionalRadiance() * u_Frame.DirectionalScales.x * KansShadow(worldPos, frame[2])
#ifdef KANS_DIRECTIONAL_TRANSMITTANCE
            * KANS_DIRECTIONAL_TRANSMITTANCE
#endif
            , frame, diffuse, axes);
    int cell = KansClusterCell(worldPos);
    KansLightList points = KansClusterList(cell, 0, KansPointLightCount());
    for (int entry = 0; entry < points.Count; ++entry)
    {
        int i = KansLightIndex(points, entry);
        vec3  delta = KansPointLightPosition(i) - worldPos;
        float d2    = dot(delta, delta);
        if (d2 <= 1e-8)
            continue;
        float shadow = 1.0;
#ifdef KANS_FRAGMENT_STAGE
        shadow = KansPointShadow(i, worldPos, frame[2]);
#endif
        // Vertex mode omits point PCF: each cube receiver requires 9 or 25 taps.
        KansParticleAddLight(
            delta * inversesqrt(d2), KansPointLightRadiance(i) * KansPointDiffuseScale(i) * shadow * KansPointAttenuation(i,d2), frame, diffuse, axes);
    }
    // Particles/VFX: untextured centre direction and finite solid-angle diffuse only, no specular or shadows.
    KansLightList areas = KansClusterList(cell, 2, KansAreaLightCount());
    for (int entry=0; entry<areas.Count; ++entry) {
        int i = KansLightIndex(areas, entry);
        vec3 delta = u_Frame.AreaPositionRange[i].xyz-worldPos;
        if (dot(delta,delta)>1e-8)
            KansParticleAddLight(normalize(delta),KansAreaApproxRadiance(i,worldPos),frame,diffuse,axes);
    }
    KansLightList spots = KansClusterList(cell, 1, KansSpotLightCount());
    for (int entry=0; entry<spots.Count; ++entry) {
        int i = KansLightIndex(spots, entry);
        vec3 delta=u_Frame.SpotPositionRange[i].xyz-worldPos;
        float attenuation=KansSpotAttenuation(i,delta);
        if (attenuation>0.0) KansParticleAddLight(normalize(delta),u_Frame.SpotRadianceInner[i].rgb*u_Frame.SpotScales[i].x*attenuation*KansSpotCookie(i,worldPos)*KansSpotShadow(i,worldPos,frame[2]),frame,diffuse,axes);
    }
}
#if !defined(KANS_FRAGMENT_STAGE) && !defined(KANS_PARTICLE_PIXEL_ONLY)
void KansBuildParticleLighting(vec3 worldPos, vec3 normal, vec3 tangent)
{
    kans_ParticleLightingMode = KansParticleEvaluation;
    kans_DirectionalTransmittance = KansParticleTransmittance;
    kans_ParticleDiffuse      = vec3(0);
#ifndef KANS_PARTICLE_DIFFUSE_ONLY
    kans_ParticleAmbient      = vec3(0);
    kans_ParticlePositiveX = kans_ParticlePositiveY = kans_ParticlePositiveZ = kans_ParticleNegativeX =
        kans_ParticleNegativeY = kans_ParticleNegativeZ = vec3(0);
#endif
    // Sample directional shadows at each actual vertex, with the geometric normal
    // as the receiver plane. Interpolation smooths the result over the two triangles.
    if (KansParticleEvaluation > 0.5)
    {
        vec3 axes[6];
#ifdef KANS_PARTICLE_DIFFUSE_ONLY
        vec3 ambient;
        KansEvaluateParticleLighting(worldPos, normal, tangent, kans_ParticleDiffuse, ambient, axes);
#else
        KansEvaluateParticleLighting(worldPos, normal, tangent, kans_ParticleDiffuse, kans_ParticleAmbient, axes);
        kans_ParticlePositiveX = axes[0];
        kans_ParticlePositiveY = axes[1];
        kans_ParticlePositiveZ = axes[2];
        kans_ParticleNegativeX = axes[3];
        kans_ParticleNegativeY = axes[4];
        kans_ParticleNegativeZ = axes[5];
#endif
    }
}
#endif
#if defined(KANS_FRAGMENT_STAGE) && !defined(KANS_PARTICLE_DIFFUSE_ONLY)
vec3 KansSixWayLighting(vec4 positiveAxes,
                        vec4 negativeAxes,
                        vec3 absorptionTint,
                        vec3 normal,
                        vec3 tangent,
                        vec3 worldPos)
{
    vec3 diffuse, ambient, axes[6];
#ifdef KANS_PARTICLE_VOLUME
    mat3 frame = KansParticleFrame(normal, tangent);
    ambient = KansEnvironmentDiffuse(worldPos,frame[2],normalize(u_Frame.CameraPosition.xyz-worldPos)) + KansDirectionalAmbient();
    diffuse = vec3(0);
    vec3 uv = KansParticleVolumeUV(worldPos);
    vec4 incident = textureLod(kans_VolumeDiffuse, uv, 0);
    vec4 lobe = KansParticleVolumeLobe(uv);
    for (int i = 0; i < 6; ++i)
        axes[i] = incident.rgb * (.25 * (1.0 - lobe.w));
    KansParticleAddLight(lobe.xyz, incident.rgb * lobe.w, frame, diffuse, axes);
    if (u_Frame.DirectionalDirection.w != 0.0)
        KansParticleAddLight(KansDirectionalToLight(), KansDirectionalRadiance() * u_Frame.DirectionalScales.x *
                             (incident.a * KANS_DIRECTIONAL_TRANSMITTANCE), frame, diffuse, axes);
#else
#ifndef KANS_PARTICLE_PIXEL_ONLY
    if (kans_ParticleLightingMode > 0.5)
    {
        ambient = kans_ParticleAmbient;
        axes[0] = kans_ParticlePositiveX;
        axes[1] = kans_ParticlePositiveY;
        axes[2] = kans_ParticlePositiveZ;
        axes[3] = kans_ParticleNegativeX;
        axes[4] = kans_ParticleNegativeY;
        axes[5] = kans_ParticleNegativeZ;
    }
    else
#endif
        KansEvaluateParticleLighting(worldPos, normal, tangent, diffuse, ambient, axes);
#endif
    vec3 result =
        ambient *
        (positiveAxes.r + positiveAxes.g + positiveAxes.b + negativeAxes.r + negativeAxes.g + negativeAxes.b) / 6.0;
    for (int i = 0; i < 3; ++i)
        result += axes[i] * positiveAxes[i] + axes[i + 3] * negativeAxes[i];
    return result * absorptionTint;
}
#endif
#endif
)"},
                {
                    "Kans3D/PlaneLighting.glsl",
#include "KansPlaneLightingInclude.h"
                },
                {
                    "Kans3D/AreaLighting.glsl",
#include "KansAreaLightingInclude.h"
                },
                {"Kans3D/LightAccess.glsl",
                 R"(#ifndef KANS3D_LIGHT_ACCESS_GLSL
#define KANS3D_LIGHT_ACCESS_GLSL
#include <Kans3D/Engine.glsl>
#include <Kans3D/ClusterLights.glsl>
// The frame-only include provides the published uniform prefix. Lighting extends
// the same accessors with point records from the view's storage buffer.
int KansVisiblePointLightCount() {
    return max(KansPointLightCount(), kans_ClusterLights.Counts.x);
}
vec3 KansVisiblePointLightPosition(int i) { return i < KANS_POINT_LIGHT_LIMIT ?
    KansPointLightPosition(i) : kans_ClusterLights.Extra[i-KANS_POINT_LIGHT_LIMIT].PositionRange.xyz; }
bool KansExtraPointVisible(int i) {
    if (u_Frame.DirectionalScales.y >= 0.0) return true;
    uvec2 receiver = uvec2(u_Frame.DirectionalScales.zw);
    uvec2 layers = uvec2(kans_ClusterLights.Extra[i-KANS_POINT_LIGHT_LIMIT].Scales.zw);
    return any(notEqual(layers & receiver, uvec2(0)));
}
vec4 KansPointRadianceContact(int i) { return i < KANS_POINT_LIGHT_LIMIT ?
    u_Frame.PointRadiance[i] : KansExtraPointVisible(i) ? kans_ClusterLights.Extra[i-KANS_POINT_LIGHT_LIMIT].Radiance : vec4(0); }
vec4 KansPointSpecularContact(int i) { return i < KANS_POINT_LIGHT_LIMIT ?
    u_Frame.PointSpecular[i] : KansExtraPointVisible(i) ? kans_ClusterLights.Extra[i-KANS_POINT_LIGHT_LIMIT].Specular : vec4(0); }
vec3 KansVisiblePointLightRadiance(int i) { return KansPointRadianceContact(i).rgb; }
vec3 KansVisiblePointLightSpecular(int i) { return KansPointSpecularContact(i).rgb; }
#define KansPointLightCount KansVisiblePointLightCount
#define KansPointLightPosition KansVisiblePointLightPosition
#define KansPointLightRadiance KansVisiblePointLightRadiance
#define KansPointLightSpecular KansVisiblePointLightSpecular

// Read-only forward lighting for a material main pass. Pass a world position
// in metres and a unit world-space normal. Indices are zero-based and only
// valid for the current frame's selected lights: points first, then spots.
const int KANS_PUNCTUAL_POINT = 0;
const int KANS_PUNCTUAL_SPOT = 1;
struct KansPunctualLight
{
    int Type;
    vec3 Position;
    vec3 Direction;    // Unit direction of emission; zero for a point light.
    vec3 Radiance;     // Linear RGB times source intensity (converted to candela).
    float Range;       // Metres; zero means unbounded.
    float InnerCos;    // Cone half-angle cosine; both cosines are 1 for a point.
    float OuterCos;
    int ShadowIndex;   // Point cubemap slot or spot atlas entry (spot-local index); -1 if absent.
};
struct KansLightSample
{
    vec3 ToLight;      // Unit direction toward the emitter, or zero at a degenerate sample.
    float Distance;    // Metres; 0 for the directional light (no finite distance).
    vec3 Radiance;     // Incident linear RGB before exposure and any material/BRDF response.
    float Visibility;  // [0,1]; already multiplied into the public sample's Radiance.
    float DiffuseScale; // Forward light's artistic diffuse multiplier, separate from Radiance.
};
#if defined(KANS_FRAGMENT_STAGE) && !defined(KANS_PARTICLE_DIFFUSE_ONLY)
layout(set = 0, binding = 37) uniform sampler2D u_ContactDepth;
layout(set=0,binding=52) uniform sampler2DArray kans_ShadowMask;
layout(set=0,binding=53,std430) readonly buffer KansShadowSlices { uint activeSlices; int slices[]; };
#endif
int KansMaskSlice(int index) {
#if defined(KANS_FRAGMENT_STAGE) && !defined(KANS_PARTICLE_DIFFUSE_ONLY)
    if(activeSlices != 0u) return slices[index];
#endif
    return -1;
}
float KansMaskVisibility(int slice) {
#if defined(KANS_FRAGMENT_STAGE) && !defined(KANS_PARTICLE_DIFFUSE_ONLY)
    if(slice >= 0 && u_Object.MaterialRender.w == 0.0)
        return texelFetch(kans_ShadowMask,ivec3(ivec2(gl_FragCoord.xy),slice),0).r;
#endif
    return 1.0;
}
layout(set = 0, binding = 5) uniform sampler2DShadow u_DirectionalShadow;
layout(set = 0, binding = 6) uniform sampler2D u_DirectionalShadowRaw;
layout(set = 0, binding = 7) uniform samplerCubeShadow u_PointShadow0;
layout(set = 0, binding = 8) uniform samplerCubeShadow u_PointShadow1;
layout(set = 0, binding = 9) uniform samplerCubeShadow u_PointShadow2;
layout(set = 0, binding = 10) uniform samplerCubeShadow u_PointShadow3;
layout(set = 0, binding = 15) uniform sampler2DShadow u_SpotShadowAtlas;
layout(set = 0, binding = 16) uniform sampler2D u_SpotCookieAtlas;
layout(set = 0, binding = 17) uniform sampler2D u_SpotShadowRaw;

float KansRangeWindow(float d2, float range) {
    if (range <= 0.0) return 1.0;
    float x2 = d2 / (range * range);
    float w = max(0.0, 1.0 - x2*x2); return w*w;
}
float KansPointDiffuseScale(int i) { return i < KANS_POINT_LIGHT_LIMIT ?
    u_Frame.PointDiffuseScales[i/4][i%4] : kans_ClusterLights.Extra[i-KANS_POINT_LIGHT_LIMIT].Scales.x; }
float KansPointRange(int i) { return i < KANS_POINT_LIGHT_LIMIT ?
    u_Frame.PointRanges[i/4][i%4] : kans_ClusterLights.Extra[i-KANS_POINT_LIGHT_LIMIT].PositionRange.w; }
int KansPointShadowSlot(int i) { return int(i < KANS_POINT_LIGHT_LIMIT ?
    u_Frame.PointShadowIndices[i/4][i%4] : kans_ClusterLights.Extra[i-KANS_POINT_LIGHT_LIMIT].Scales.y); }
float KansPointAttenuation(int i, float d2) { return KansRangeWindow(d2,KansPointRange(i))/max(d2,1e-4); }
#include <Kans3D/AreaLighting.glsl>
int KansSpotLightCount() { return clamp(int(u_Frame.LightingInfo.z),0,KANS_SPOT_LIGHT_LIMIT); }
float KansSpotAttenuation(int i, vec3 toLight) {
    float d2=dot(toLight,toLight);
    if (d2<=1e-8) return 0.0;
    float c=dot(-toLight*inversesqrt(d2),u_Frame.SpotDirectionOuter[i].xyz);
    float inner=u_Frame.SpotRadianceInner[i].w, outer=u_Frame.SpotDirectionOuter[i].w;
    float t=inner==outer ? step(outer,c) : clamp((c-outer)/(inner-outer),0.0,1.0);
    return t*t*(3.0-2.0*t)*KansRangeWindow(d2,u_Frame.SpotPositionRange[i].w)/max(d2,1e-4);
}

vec3 KansSpotCookie(int light, vec3 worldPos)
{
    vec4 rect = u_Frame.SpotCookieRect[light];
    if (rect.z == 0.0) return vec3(1);
    vec4 clip = u_Frame.SpotViewProjection[light] * vec4(worldPos,1);
    if (clip.w <= 0.0) return vec3(0);
    vec2 p = clip.xy / clip.w * 0.5;
    vec4 transform = u_Frame.SpotCookieTransform[light];
    vec2 uv = vec2(dot(transform.xy,p), dot(transform.zw,p)) + 0.5;
    if (any(lessThan(uv,vec2(0))) || any(greaterThan(uv,vec2(1)))) return vec3(0);
    vec2 halfTexel = 0.5 / vec2(textureSize(u_SpotCookieAtlas,0));
    uv = clamp(rect.xy + uv*rect.zw,rect.xy+halfTexel,rect.xy+rect.zw-halfTexel);
    return textureLod(u_SpotCookieAtlas,uv,0).rgb;
}

// Inverse world rotation: the same lookup transform is used by the skybox.
vec3 KansEnvironmentDirection(vec3 direction)
{
    vec2 cs = u_Frame.EnvironmentInfo.zw;
    if (cs == vec2(1.0, 0.0)) return direction;
    return vec3(cs.x * direction.x - cs.y * direction.z, direction.y,
                cs.y * direction.x + cs.x * direction.z);
}
#ifdef KANS_FRAGMENT_STAGE
layout(set = 0, binding = 36) uniform sampler2D u_AmbientOcclusion;
#endif
bool KansBentNormal(vec3 normal, out vec3 direction)
{
#ifdef KANS_FRAGMENT_STAGE
    if(u_Frame.FramePadding.x>0 && textureSize(u_AmbientOcclusion,0).x>1) {
        vec2 uv=gl_FragCoord.xy*u_Frame.FramePadding;
        vec4 ao=textureLod(u_AmbientOcclusion,uv,0);
        vec4 view=u_Frame.InverseProjection*vec4(uv*2-1,gl_FragCoord.z,1);
        float depth=-view.z/view.w;
        if(ao.g>0 && abs(ao.g-depth)<=max(.01,depth*.01)) {
            vec3 n=vec3(ao.ba,1-dot(abs(ao.ba),vec2(1)));
            n.xy-=sign(n.xy)*max(-n.z,0);
            vec3 bent=mat3(u_Frame.InverseView)*n;
            if(dot(bent,normal)>0) { direction=normalize(bent); return true; }
        }
    }
#endif
    return false;
}
vec3 KansDiffuseNormal(vec3 normal)
{
    vec3 bent;
    return KansBentNormal(normal,bent) ? bent : normal;
}
vec3 KansEnvironmentDiffuse(vec3 normal)
{
    normal=KansDiffuseNormal(normal);
    vec3 value = textureLod(u_IrradianceMap, KansEnvironmentDirection(normal), 0.0).rgb;
    return u_Frame.EnvironmentInfo.x == 1.0 ? value : value * u_Frame.EnvironmentInfo.x;
}

#ifdef KANS_FRAGMENT_STAGE
#include <Kans3D/IrradianceVolumes.glsl>
#endif
vec3 KansEnvironmentDiffuse(vec3 position,vec3 normal,vec3 viewDir)
{
#ifdef KANS_IRRADIANCE_VOLUMES
    return KansVolumeIrradiance(position,KansDiffuseNormal(normal),viewDir);
#else
    return KansEnvironmentDiffuse(normal);
#endif
}
vec3 KansMaterialIrradiance(vec3 position,vec3 normal,vec3 viewDir,out vec3 specular)
{
#ifdef KANS_IRRADIANCE_VOLUMES
    vec2 intensity=u_Frame.EnvironmentInfo.xy;
    if(kansVolumes.header.y==0 || kansVolumes.header.w<0) intensity.y=intensity.x;
    return KansVolumeIrradiance(position,KansDiffuseNormal(normal),viewDir,intensity,specular);
#else
    specular=KansEnvironmentDiffuse(normal);
    return specular;
#endif
}
// The atlas has four independent tiles, including the half-texel bilinear footprint.
vec2 KansShadowUV(int cascade, vec2 localUV)
{
    vec2 tile = vec2(cascade & 1, cascade >> 1) * 0.5;
    float h = 0.25 / u_Frame.CascadeTexel[cascade].z;
    return clamp(tile + localUV * 0.5, tile + vec2(h), tile + vec2(0.5 - h));
}
// Use the geometric receiver plane, including on meshes with interpolated shading normals.
vec3 KansReceiverNormal(vec3 worldPos, vec3 normal)
{
    #ifndef KANS_FRAGMENT_STAGE
    return normalize(normal); // Vertex receivers have no derivatives.
    #else
    vec3 n = cross(dFdx(worldPos), dFdy(worldPos));
    return dot(n,n) > 1e-16 ? normalize(n) : normalize(normal);
    #endif
}
vec2 KansReceiverGradient(int cascade, vec3 normal)
{
    // Orthographic cascade rows are perpendicular. Transform the plane covector
    // into local shadow UV/depth coordinates; dz/duv = -plane.xy / plane.z.
    mat3 rows = transpose(mat3(u_Frame.CascadeViewProjection[cascade]));
    vec3 u = rows[0] * 0.5, v = rows[1] * 0.5, z = rows[2];
    vec3 plane = vec3(dot(normal,u)/max(dot(u,u),1e-20),
                      dot(normal,v)/max(dot(v,v),1e-20),
                      dot(normal,z)/max(dot(z,z),1e-20));
    return abs(plane.z) > 1e-8 ? -plane.xy / plane.z : vec2(0);
}
vec2 KansShadowLocalUV(int cascade, vec2 uv)
{
    return (uv - vec2(cascade & 1, cascade >> 1) * 0.5) * 2.0;
}
float KansCascadeCompare(int cascade, vec3 p, vec2 offset, vec2 gradient)
{
    float resolution = u_Frame.CascadeTexel[cascade].z;
    vec2 uv = KansShadowUV(cascade, p.xy + offset / resolution);
    // Correct each tap at its clamped location. The extra half-texel term bounds
    // all four bilinear comparison texels, rather than displacing the whole kernel.
    float receiver = p.z + dot(gradient, KansShadowLocalUV(cascade, uv) - p.xy);
    float footprint = 0.5 * dot(abs(gradient), vec2(1.0 / resolution));
    // Wide grazing kernels can extrapolate beyond the cascade depth interval.
    // Clear depth (1) remains lit there, rather than becoming a false occluder.
    return texture(u_DirectionalShadow, vec3(uv, clamp(receiver - footprint - 2e-7, 0.0, 1.0)));
}
const vec2 KANS_POISSON[32] = vec2[](
    vec2(-.613,.617),vec2(.170,-.040),vec2(-.299,-.791),vec2(.645,.493),
    vec2(-.652,-.302),vec2(.421,-.712),vec2(-.817,.090),vec2(.329,.875),
    vec2(.849,-.222),vec2(-.112,.329),vec2(.015,-.956),vec2(-.456,.004),
    vec2(.259,.303),vec2(-.274,-.374),vec2(.741,.072),vec2(-.084,.740),
    vec2(-.900,-.400),vec2(.528,.714),vec2(.540,-.390),vec2(-.460,.846),
    vec2(.903,.405),vec2(-.091,-.182),vec2(-.501,-.587),vec2(.282,-.453),
    vec2(-.737,.411),vec2(.002,.012),vec2(.655,-.718),vec2(-.350,.499),
    vec2(.131,.606),vec2(-.236,-.967),vec2(.974,-.030),vec2(-.018,-.570));
vec2 KansSpotAtlasUV(int light, vec2 localUV)
{
    vec4 rect = u_Frame.SpotShadowRect[light];
    vec2 halfTexel = 0.5 / vec2(textureSize(u_SpotShadowAtlas,0));
    return clamp(rect.xy + localUV * rect.zw, rect.xy+halfTexel, rect.xy+rect.zw-halfTexel);
}
float KansSpotCompare(int light, vec3 p, vec2 offset, vec2 gradient)
{
    vec4 rect = u_Frame.SpotShadowRect[light];
    vec2 uv = KansSpotAtlasUV(light,p.xy+offset);
    vec2 actual = (uv-rect.xy)/rect.zw-p.xy;
    float footprint = 0.5 * dot(abs(gradient),vec2(u_Frame.SpotShadowParams[light].y));
    float depth = clamp(p.z+dot(gradient,actual)-footprint-2e-7,0.0,1.0);
    return texture(u_SpotShadowAtlas,vec3(uv,depth));
}
float KansSpotLinearDepth(int light, float depth)
{
    // Perspective depth = A + B/distance. Derive A/B from the world-space
    // matrix so legacy unbounded Range=0 also uses the actual shadow far plane.
    mat4 matrix = u_Frame.SpotViewProjection[light];
    float a = (matrix*vec4(u_Frame.SpotDirectionOuter[light].xyz,0)).z;
    float b = (matrix*vec4(u_Frame.SpotPositionRange[light].xyz,1)).z;
    return b/min(depth-a,-1e-8);
}
float KansSpotShadow(int light, vec3 worldPos, vec3 normal)
{
    int slice = KansMaskSlice(257+light);
    if(slice >= 0) return KansMaskVisibility(slice);
    if (u_Frame.SpotShadowRect[light].z == 0.0 || u_Object.MaterialRender.w != 0.0) return 1.0;
    vec4 params = u_Frame.SpotShadowParams[light];
    vec3 L = normalize(u_Frame.SpotPositionRange[light].xyz-worldPos);
    vec3 q = worldPos + normal * params.x * (1.0-clamp(dot(normal,L),0.0,1.0));
    vec4 clip = u_Frame.SpotViewProjection[light] * vec4(q,1);
    if (clip.w <= 0.0) return 1.0;
    vec3 p = clip.xyz/clip.w;
    p.xy = p.xy*0.5+0.5;
    if (any(lessThan(p,vec3(0))) || any(greaterThan(p,vec3(1)))) return 1.0;
    vec2 gradient = vec2(0);
    #ifdef KANS_FRAGMENT_STAGE
    vec3 dx = dFdx(p), dy = dFdy(p);
    float determinant = dx.x*dy.y-dx.y*dy.x;
    if (abs(determinant)>1e-12)
        gradient = vec2(dx.z*dy.y-dy.z*dx.y,dx.x*dy.z-dy.x*dx.z)/determinant;
    #endif
    float sum = 0.0, total = 0.0;
    int filterMode = int(params.z);
    if (filterMode < 2) {
        int radius = filterMode == 0 ? 1 : 2;
        for (int y=-radius;y<=radius;++y) for (int x=-radius;x<=radius;++x) {
            float weight = radius == 1 ? 1.0 : float((3-abs(x))*(3-abs(y)));
            sum += weight*KansSpotCompare(light,p,vec2(x,y)*params.y,gradient);
            total += weight;
        }
        return sum/total;
    }
    float outer = u_Frame.SpotDirectionOuter[light].w;
    float tangent = sqrt(max(0.0,1.0-outer*outer))/max(outer,1e-4);
    float receiverDistance = KansSpotLinearDepth(light,p.z);
    float sourceUV = params.w / max(2.0*tangent*receiverDistance,1e-5);
    float searchRadius = clamp(sourceUV,params.y,64.0*params.y);
    float blockers = 0.0, distanceSum = 0.0;
    vec4 rect = u_Frame.SpotShadowRect[light];
    for (int i=0;i<32;++i) {
        vec2 uv = KansSpotAtlasUV(light,p.xy+KANS_POISSON[i]*searchRadius);
        vec2 size = vec2(textureSize(u_SpotShadowRaw,0));
        uv = (floor(uv*size)+0.5)/size;
        float d = textureLod(u_SpotShadowRaw,uv,0).r;
        float receiver = p.z+dot(gradient,(uv-rect.xy)/rect.zw-p.xy);
        if (d < 1.0 && d < receiver-0.00001) { blockers += 1.0; distanceSum += KansSpotLinearDepth(light,d); }
    }
    if (blockers == 0.0) return 1.0;
    float blockerDistance = distanceSum/blockers;
    float radius = clamp(sourceUV*(receiverDistance-blockerDistance)/max(blockerDistance,1e-5),0.0,64.0*params.y);
    for (int i=0;i<32;++i) sum += KansSpotCompare(light,p,KANS_POISSON[i]*radius,gradient);
    return sum/32.0;
}
)"
                 // MSVC caps one string literal at 16380 characters (C2026); adjacent literals concatenate.
                 R"(float KansCascadeShadow(int cascade, vec3 worldPos, vec3 normal, bool referenceSample)
{
    vec2 gradient = KansReceiverGradient(cascade, KansReceiverNormal(worldPos, normal));
    vec3 q = worldPos + normal * u_Frame.ShadowInfo.z *
        (1.0 - clamp(dot(normal, KansDirectionalToLight()), 0.0, 1.0));
    vec4 clip = u_Frame.CascadeViewProjection[cascade] * vec4(q, 1);
    vec3 p = clip.xyz / clip.w;
    p.xy = p.xy * 0.5 + 0.5;
    if (any(lessThan(p, vec3(0))) || any(greaterThan(p, vec3(1)))) return 1.0;
    int shadowFilter = int(u_Frame.ShadowInfo.y);
    float result = 0.0;
    if (shadowFilter < 2)
    {
        int r = shadowFilter == 0 ? 1 : 2;
        float total = 0.0;
        for (int y = -r; y <= r; ++y)
            for (int x = -r; x <= r; ++x)
            {
                float weight = shadowFilter == 0 ? 1.0 : float((3 - abs(x)) * (3 - abs(y)));
                result += weight * KansCascadeCompare(cascade, p, vec2(x,y), gradient);
                total += weight;
            }
        return result / total;
    }
    #ifndef KANS_FRAGMENT_STAGE
    // Stable world-space rotation; no screen-space noise on translucent vertex receivers.
    float angle = 0.0;
    #else
    float angle = referenceSample ? 0.0 :
        6.28318530718 * fract(52.9829189 * fract(dot(floor(gl_FragCoord.xy), vec2(.06711056,.00583715))));
    #endif
    mat2 rotation = mat2(cos(angle), sin(angle), -sin(angle), cos(angle));
    vec4 texel = u_Frame.CascadeTexel[cascade];
    // The depth range includes a snapping guard of half the max distance plus one texel.
    // Exclude it from the search radius and retain the blocker threshold in world units.
    float fittedDepthRange = (texel.y + texel.w - texel.x) * (2.0 / 3.0);
    float searchRadius = clamp(fittedDepthRange * u_Frame.ShadowInfo.w / texel.x, 1.0, 64.0);
    float blockers = 0.0, depthSum = 0.0;
    // A dense inner disk prevents thin casters from disappearing between wide search samples.
    // Both radii are independent of the camera-relative light depth, preserving the stabilized grid.
    for (int disk = 0; disk < 2; ++disk)
        for (int i = 0; i < 32; ++i)
        {
            float radius = disk == 0 ? searchRadius : max(1.0, searchRadius * 0.125);
            vec2 uv = KansShadowUV(cascade, p.xy + rotation * KANS_POISSON[i] * radius / texel.z);
            // Nearest raw depth belongs to the texel centre, not to the search UV.
            vec2 size = vec2(textureSize(u_DirectionalShadowRaw, 0));
            uv = (floor(uv * size) + 0.5) / size;
            float depth = textureLod(u_DirectionalShadowRaw, uv, 0.0).r;
            float receiver = p.z + dot(gradient, KansShadowLocalUV(cascade, uv) - p.xy);
            float separation = receiver - depth;
            if (depth < 1.0 && separation * texel.y > 0.00001 * fittedDepthRange)
            {
                depthSum += p.z - separation;
                blockers += 1.0;
            }
        }
    if (blockers == 0.0) return 1.0;
    float penumbra = clamp((p.z - depthSum / blockers) * texel.y * u_Frame.ShadowInfo.w / texel.x, 0.0, 64.0);
    for (int i = 0; i < 32; ++i)
        result += KansCascadeCompare(cascade, p, rotation * KANS_POISSON[i] * penumbra, gradient);
    return result / 32.0;
}
int KansShadowCascade(vec3 worldPos)
{
    float depth = dot(u_Frame.ShadowCameraDepth, vec4(worldPos, 1));
    for (int i = 0; i < int(u_Frame.ShadowInfo.x); ++i)
        if (depth <= u_Frame.CascadeSplits[i]) return i;
    return -1;
}
float KansShadow(vec3 worldPos, vec3 normal, bool referenceSample)
{
    int slice = KansMaskSlice(0);
    if(slice >= 0) return KansMaskVisibility(slice);
    if (u_Frame.ShadowInfo.x == 0.0 || u_Object.MaterialRender.w != 0.0) return 1.0;
    int cascade = KansShadowCascade(worldPos);
    if (cascade < 0) return 1.0;
    float result = KansCascadeShadow(cascade, worldPos, normal, referenceSample);
    float depth = dot(u_Frame.ShadowCameraDepth, vec4(worldPos, 1));
    float start = u_Frame.CascadeBlendStarts[cascade], end = u_Frame.CascadeSplits[cascade];
    if (end > start && depth > start)
    {
        float next = cascade + 1 < int(u_Frame.ShadowInfo.x) ?
            KansCascadeShadow(cascade + 1, worldPos, normal, referenceSample) : 1.0;
        result = mix(result, next, smoothstep(start, end, depth));
    }
    return result;
}
float KansShadow(vec3 worldPos, vec3 normal) { return KansShadow(worldPos, normal, false); }
float KansCubeCompare(int shadow, vec3 direction, float depth)
{
    if (shadow == 0) return texture(u_PointShadow0, vec4(direction, depth));
    if (shadow == 1) return texture(u_PointShadow1, vec4(direction, depth));
    if (shadow == 2) return texture(u_PointShadow2, vec4(direction, depth));
    return texture(u_PointShadow3, vec4(direction, depth));
}
float KansPointShadow(int light, vec3 worldPos, vec3 normal)
{
    if (light < 0 || light >= KansPointLightCount() || u_Object.MaterialRender.w != 0.0) return 1.0;
    int slice = KansMaskSlice(1+light);
    if(slice >= 0) return KansMaskVisibility(slice);
    int shadow = KansPointShadowSlot(light);
    if (shadow < 0) return 1.0;
    vec4 positionRange = u_Frame.PointShadowPositionRange[shadow];
    vec4 params = u_Frame.PointShadowParams[shadow];
    vec3 delta = worldPos - positionRange.xyz;
    float distanceToLight = length(delta);
    if (distanceToLight >= positionRange.w || distanceToLight < 0.001) return 1.0;
    vec3 L = -delta / distanceToLight;
    delta += normal * params.y * (1.0 - clamp(dot(normal,L),0.0,1.0));
    vec3 receiverNormal = KansReceiverNormal(worldPos, normal);
    float planeDistance = abs(dot(receiverNormal, delta));
    vec3 direction = normalize(delta);
    vec3 T = normalize(cross(abs(direction.y) < .99 ? vec3(0,1,0) : vec3(1,0,0), direction));
    vec3 B = cross(direction,T);
    float sum = 0.0, total = 0.0;
    int r = params.w == 1.0 ? 2 : 1;
    float angularStep = max(params.x * 2.0, u_Frame.PointShadowSourceRadius[shadow] / (distanceToLight * float(r)));
    for (int y = -r; y <= r; ++y)
        for (int x = -r; x <= r; ++x)
        {
            float weight = r == 1 ? 1.0 : float((3-abs(x))*(3-abs(y)));
            vec3 tap = normalize(direction + (T * x + B * y) * angularStep);
            // Intersect each PCF ray with the receiver plane. This radial correction
            // scales with distance * angularStep * kernel radius (world footprint).
            float cosine = abs(dot(receiverNormal, tap));
            // A cube texel spans <=2/res radians. Bound the half-texel bilinear
            // footprint on both axes, including the radial slope at grazing angles.
            float halfFootprint = 1.414214 * params.x;
            float closest = planeDistance / max(cosine + halfFootprint * sqrt(max(0.0,1.0-cosine*cosine)), 1e-6);
            float depth = clamp(closest / positionRange.w - params.z - 2e-7, 0.0, 1.0);
            sum += weight * KansCubeCompare(shadow, tap, depth);
            total += weight;
        }
    return sum / total;
}

// Fixed-cost world-space ray, sampled at render resolution. Only visible prepass occluders participate.
float KansContactShadow(vec3 worldPos, vec3 normal, vec3 toLight, vec2 settings)
{
#if defined(KANS_FRAGMENT_STAGE) && !defined(KANS_PARTICLE_DIFFUSE_ONLY)
    if (settings.x <= 0.0 || u_Object.MaterialRender.w > 0.5 ||
        u_Object.MaterialRender.x == 2.0 || u_Object.MaterialRender.x >= 6.0) return 1.0;
    float distanceToLight = length(toLight);
    if (distanceToLight < 1e-6) return 1.0;
    vec3 L = toLight / distanceToLight;
    if (dot(normal, L) <= 0.0) return 1.0;
    float rayLength = min(settings.x, distanceToLight);
    vec3 origin = (u_Frame.View * vec4(worldPos + normal * .002, 1)).xyz;
    vec3 direction = mat3(u_Frame.View) * L;
    const int steps = 24;
    for (int step = 0; step < steps; ++step) {
        float t = (float(step) + 1.0) / float(steps);
        vec3 ray = origin + direction * (rayLength * t);
        vec4 clip = u_Frame.Projection * vec4(ray, 1);
        if (clip.w <= 0.0) break;
        vec3 ndc = clip.xyz / clip.w;
        vec2 uv = ndc.xy * .5 + .5;
        if (any(lessThan(uv,vec2(0))) || any(greaterThanEqual(uv,vec2(1))) || ndc.z < 0.0 || ndc.z >= 1.0) break;
        ivec2 size = textureSize(u_ContactDepth, 0);
        ivec2 pixel = ivec2(uv * vec2(size));
        float depth = texelFetch(u_ContactDepth, pixel, 0).r;
        if (depth >= 1.0) continue;
        vec2 sampleUV = (vec2(pixel) + .5) / vec2(size);
        vec4 surface = u_Frame.InverseProjection * vec4(sampleUV * 2.0 - 1.0, depth, 1);
        float difference = -ray.z + surface.z / surface.w;
        // The pixel footprint gives a receiver-plane bias, avoiding grazing-angle self shadows.
        vec3 surfacePosition = surface.xyz / surface.w;
        vec3 viewNormal = mat3(u_Frame.View) * normal;
        float planeSeparation = dot(surfacePosition - origin, viewNormal);
        if (difference > .001 && difference < settings.y && planeSeparation > .002)
            return smoothstep(.8, 1.0, t); // Fade hits at the maximum length to avoid a hard cutoff.
    }
#endif
    return 1.0;
}

// Each visibility is min(shadow-map visibility, contact visibility). Contact
// shadows use the forward screen-depth ray and the same material receive rules;
// outside that fragment path only the shadow map contributes. The directional
// visibility includes cascade blending. A reference sample uses a draw-constant
// position, a plane facing the light and no screen-space contact or PCSS dither.
KansLightSample KansPointIncident(int i, vec3 worldPos, vec3 normal, bool referenceSample)
{
    vec3 toLight = KansPointLightPosition(i) - worldPos;
    float d2 = dot(toLight, toLight);
    if (d2 <= 1e-8)
        return KansLightSample(vec3(0), sqrt(d2), vec3(0), 1.0, KansPointDiffuseScale(i));

    vec3 L = normalize(toLight);
    vec3 radiance = KansPointLightRadiance(i) * KansPointAttenuation(i, d2);
    float visibility = KansPointShadow(i, worldPos, referenceSample ? L : normal);
    if (!referenceSample && KansMaskSlice(1+i)<0)
        visibility = min(visibility,
            KansContactShadow(worldPos, normal, toLight, vec2(KansPointRadianceContact(i).w, KansPointSpecularContact(i).w)));
    return KansLightSample(L, sqrt(d2), radiance, visibility, KansPointDiffuseScale(i));
}
KansLightSample KansSpotIncident(int i, vec3 worldPos, vec3 normal, bool referenceSample)
{
    vec3 toLight = u_Frame.SpotPositionRange[i].xyz - worldPos;
    float d2 = dot(toLight, toLight);
    vec3 L = d2 > 1e-8 ? normalize(toLight) : vec3(0);
    float attenuation = KansSpotAttenuation(i, toLight);
    if (attenuation <= 0.0)
        return KansLightSample(L, sqrt(d2), vec3(0), 1.0, u_Frame.SpotScales[i].x);

    vec3 radiance = u_Frame.SpotRadianceInner[i].rgb * attenuation * KansSpotCookie(i, worldPos);
    float visibility = KansSpotShadow(i, worldPos, referenceSample ? L : normal);
    if (!referenceSample && KansMaskSlice(257+i)<0)
        visibility = min(visibility, KansContactShadow(worldPos, normal, toLight, u_Frame.SpotScales[i].zw));
    return KansLightSample(L, sqrt(d2), radiance, visibility, u_Frame.SpotScales[i].x);
}
KansLightSample KansDirectionalIncident(vec3 worldPos, vec3 normal, bool referenceSample)
{
    if (u_Frame.DirectionalDirection.w == 0.0)
        return KansLightSample(vec3(0), 0.0, vec3(0), 1.0, 0.0);

    vec3 L = KansDirectionalToLight();
    float visibility = KansShadow(worldPos, referenceSample ? L : normal, referenceSample);
    if (!referenceSample && KansMaskSlice(0)<0)
        visibility = min(visibility, KansContactShadow(worldPos, normal, L * 1e6,
            vec2(u_Frame.DirectionalRadiance.w, u_Frame.DirectionalSpecular.w)));
    return KansLightSample(L, 0.0, KansDirectionalRadiance(), visibility, u_Frame.DirectionalScales.x);
}
KansLightSample KansPointIncident(int i, vec3 worldPos, vec3 normal)
{
    return KansPointIncident(i, worldPos, normal, false);
}
KansLightSample KansSpotIncident(int i, vec3 worldPos, vec3 normal)
{
    return KansSpotIncident(i, worldPos, normal, false);
}
KansLightSample KansDirectionalIncident(vec3 worldPos, vec3 normal)
{
    return KansDirectionalIncident(worldPos, normal, false);
}

int KansPunctualLightCount() { return KansPointLightCount() + KansSpotLightCount(); }

// Read source properties before attenuation, cookie, visibility or exposure.
KansPunctualLight KansGetPunctualLight(int i)
{
    int points = KansPointLightCount();
    if (i < points)
        return KansPunctualLight(KANS_PUNCTUAL_POINT, KansPointLightPosition(i), vec3(0),
            KansPointLightRadiance(i), KansPointRange(i), 1.0, 1.0, KansPointShadowSlot(i));

    int spot = i - points;
    return KansPunctualLight(KANS_PUNCTUAL_SPOT, u_Frame.SpotPositionRange[spot].xyz,
        u_Frame.SpotDirectionOuter[spot].xyz, u_Frame.SpotRadianceInner[spot].rgb, u_Frame.SpotPositionRange[spot].w,
        u_Frame.SpotRadianceInner[spot].w, u_Frame.SpotDirectionOuter[spot].w,
        u_Frame.SpotShadowRect[spot].z > 0.0 ? spot : -1);
}

// Samples include the same inverse-square/range attenuation, spot cone and
// cookie, and visibility as Lit. The caller supplies its own angular response.
KansLightSample KansSamplePunctualLight(int i, vec3 worldPos, vec3 normal)
{
    int points = KansPointLightCount();
    KansLightSample sampleLight = i < points ? KansPointIncident(i, worldPos, normal) :
        KansSpotIncident(i - points, worldPos, normal);
    sampleLight.Radiance *= sampleLight.Visibility;
    return sampleLight;
}

// A missing directional light returns zero radiance and full visibility.
KansLightSample KansSampleDirectionalLight(vec3 worldPos, vec3 normal)
{
    KansLightSample sampleLight = KansDirectionalIncident(worldPos, normal);
    sampleLight.Radiance *= sampleLight.Visibility;
    return sampleLight;
}

// KansAreaLightCount() enumerates the selected area emitters. The diffuse
// result includes the LTC cosine integral (irradiance / pi), emitter sidedness,
// range, filtered source RGB and diffuse scale. Opaque receivers share the forward shadow mask.
vec3 KansAreaLightDiffuseIrradiance(int i, vec3 worldPos, vec3 normal)
{
    float window = KansAreaRangeWindow(i, worldPos);
    if (window <= 0.0) return vec3(0);
    vec3 V = normalize(u_Frame.CameraPosition.xyz - worldPos);
    return KansMaskVisibility(KansMaskSlice(321+i)) * KansAreaDiffuseForm(i, worldPos, KansAreaFrame(normal, V)) * u_Frame.AreaRadiance[i].rgb * window;
}

// Unit world-space direction to the area emitter centre, or zero at its centre.
vec3 KansAreaLightToLight(int i, vec3 worldPos)
{
    vec3 delta = u_Frame.AreaPositionRange[i].xyz - worldPos;
    return dot(delta, delta) > 1e-8 ? normalize(delta) : vec3(0);
}

// Diffuse environment lighting in linear RGB before exposure, including the
// environment's rotation and diffuse intensity. Lit adds legacy directional
// ambient (KansDirectionalAmbient) and applies material and screen AO separately.
vec3 KansAmbientIrradiance(vec3 position,vec3 normal,vec3 viewDir)
{ return KansEnvironmentDiffuse(position,normal,viewDir); }
vec3 KansAmbientIrradiance(vec3 normal) { return KansEnvironmentDiffuse(normal); }
#endif
)"},
                {"Kans3D/Lighting.glsl",
                 R"(#ifndef KANS3D_LIGHTING_GLSL
#define KANS3D_LIGHTING_GLSL
#include <Kans3D/LightAccess.glsl>
#if defined(KANS_FRAGMENT_STAGE) && !defined(KANS_PARTICLE_DIFFUSE_ONLY)
layout(set = 0, binding = 38) uniform sampler2D u_ScreenSpaceReflections;
#endif
const float KANS_PI = 3.14159265359;

vec3 KansEnvironmentSpecular(vec3 reflection, float roughness)
{
    vec3 value = textureLod(u_PrefilterMap, KansEnvironmentDirection(reflection), (roughness * 4.0 + float(max(textureQueryLevels(u_PrefilterMap)-8,0)) * smoothstep(.04,.25,roughness))).rgb;
    return u_Frame.EnvironmentInfo.y == 1.0 ? value : value * u_Frame.EnvironmentInfo.y;
}

#if defined(KANS_FRAGMENT_STAGE) && !defined(KANS_PARTICLE_DIFFUSE_ONLY)
#include <Kans3D/ReflectionProbes.glsl>
#endif
vec3 KansEnvironmentSpecular(vec3 position, vec3 reflection, float roughness)
{
    vec3 sky = KansEnvironmentSpecular(reflection,roughness);
#if defined(KANS_FRAGMENT_STAGE) && !defined(KANS_PARTICLE_DIFFUSE_ONLY)
    return KansProbeResolve(position,reflection,roughness,sky);
#else
    return sky;
#endif
}

float KansDistributionGGX(vec3 N, vec3 H, float roughness)
{
    float a     = roughness * roughness;
    float a2    = a * a;
    float NdotH = max(dot(N, H), 0.0);
    float denom = NdotH * NdotH * (a2 - 1.0) + 1.0;
    return a2 / (KANS_PI * denom * denom);
}

float KansGeometrySchlickGGX(float NdotV, float roughness)
{
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return NdotV / (NdotV * (1.0 - k) + k);
}

vec3 KansDirectPbr(vec3 albedo, float metallic, float roughness, vec3 N, vec3 V,
                   vec3 L, vec3 radiance, vec3 specularScale, float diffuseScale, float puddle)
{
    if (dot(N, L) <= 0.0) return vec3(0);
    vec3 H = normalize(V + L);
    vec3 F0 = mix(mix(vec3(0.04), albedo, metallic),vec3(.02),puddle);
    float NdotV = max(dot(N, V), 0.0), NdotL = max(dot(N, L), 0.0);
    float G = KansGeometrySchlickGGX(NdotV, roughness) * KansGeometrySchlickGGX(NdotL, roughness);
    vec3 F = F0 + (1.0 - F0) * pow(clamp(1.0 - max(dot(H, V), 0.0), 0.0, 1.0), 5.0);
    vec3 specular = KansDistributionGGX(N, H, roughness) * G * F / (4.0 * NdotV * NdotL + 0.001);
    vec3 kD = (1.0 - F) * (1.0 - metallic);
    return (kD * albedo / KANS_PI * diffuseScale + specular * specularScale) * radiance * NdotL;
}
vec3 KansDirectPbr(vec3 albedo, float metallic, float roughness, vec3 N, vec3 V,
                   vec3 L, vec3 radiance, vec3 specularScale, float diffuseScale) {
    return KansDirectPbr(albedo,metallic,roughness,N,V,L,radiance,specularScale,diffuseScale,0.0);
}
vec3 KansDirectPbr(vec3 albedo, float metallic, float roughness, vec3 N, vec3 V,
                   vec3 L, vec3 radiance, vec3 specularScale) {
    return KansDirectPbr(albedo,metallic,roughness,N,V,L,radiance,specularScale,1.0);
}

)"
                 R"(struct KansStandardLayers {
    float coat;
    float coatRoughness;
    vec3 coatNormal;
    vec3 sheen;
    float sheenRoughness;
    float puddle;
    vec3 backlight;
};
KansStandardLayers KansNoLayers(vec3 N) {
    return KansStandardLayers(0,0,N,vec3(0),0,0,vec3(0));
}

struct KansEnergy {
    vec3 direct;
    vec3 singleScatter;
    vec3 multiScatter;
};
KansEnergy KansGgxEnergy(vec3 f0, vec3 F, float nv, float roughness) {
    vec2 ab = textureLod(u_BrdfLUT,vec2(nv,roughness),0).rg;
    vec3 singleScatter = F*ab.x + ab.y;
    float ess = ab.x+ab.y;
    // A missing environment binds a black fallback, with no directional albedo data.
    if (ess <= 0.0) return KansEnergy(vec3(1),singleScatter,vec3(0));
    float ems = 1.0-ess;
    vec3 avg = f0+(1.0-f0)/21.0;
    vec3 fms = ess*avg/(1.0-ems*avg);
    return KansEnergy(1.0+f0*(1.0/ess-1.0),singleScatter,fms*ems);
}

float KansSpecularAO(vec3 N, vec3 V, float roughness, float visibility) {
    if (visibility>=1) return 1;
    float nv = max(dot(N,V),0.0);
    float lagarde = clamp(pow(nv+visibility,exp2(-16.0*roughness-1.0))-1.0+visibility,0.0,1.0);
    vec3 bent;
    if (!KansBentNormal(N,bent)) return lagarde;
    // Jimenez spherical cap intersection, normalized by the specular cap area.
    float cv = sqrt(1.0-visibility);
    float cs = exp2(-3.321928*roughness*roughness);
    float av = acos(cv), aspec = acos(cs);
    float separation = acos(clamp(dot(bent,reflect(-V,N)),-1.0,1.0));
    float overlap = 1.0-smoothstep(abs(av-aspec),max(abs(av-aspec)+1e-5,av+aspec),separation);
    return lagarde*overlap*(1.0-max(cv,cs))/max(1.0-cs,1e-6);
}

vec3 KansIndirectSpecular(KansEnergy energy, vec3 P, vec3 N, vec3 V, float roughness,
                          float visibility, vec3 irradiance, vec4 hit) {
    vec3 sky = KansEnvironmentSpecular(P,reflect(-V,N),roughness);
#ifdef KANS_IRRADIANCE_VOLUMES
    if(kansVolumes.header.y>0 && kansVolumes.header.w>=0) {
        float cutoff=intBitsToFloat(kansVolumes.header.w);
        hit.a*=KansReflectionWeight(roughness,cutoff);
        if(hit.a<1.) sky=KansRoughGI(P,N,V,reflect(-V,N),sky);
    }
#endif
    vec3 probes = sky*energy.singleScatter + irradiance*energy.multiScatter;
    float occlusion = KansSpecularAO(N,V,roughness,visibility);
    return mix(probes * occlusion, hit.rgb * energy.singleScatter, hit.a);
}

float KansCharlie(vec3 N, vec3 V, vec3 L, float roughness) {
    float nl = dot(N,L), nv = max(dot(N,V),0.0);
    if (nl<=0) return 0;
    float nh = max(dot(N,normalize(V+L)),0.0);
    float invAlpha = 1.0/max(roughness*roughness,.001);
    float D = (2+invAlpha)*pow(max(0.0,1.0-nh*nh),.5*invAlpha)/(2*KANS_PI);
    return nl*D/(4*(nl+nv-nl*nv));
}

struct KansDirectLayers {
    KansStandardLayers layers;
    vec3 compensation;
    vec3 coatCompensation;
    float sheenTransmission;
};
#ifdef KANS_SCATTER
vec3 kans_Diffusion = vec3(0);
vec3 kans_DirectDiffuse;
vec3 kans_TransportRadius, kans_Escape;
vec3 kans_Absorption;
vec3 kans_Through = vec3(0);
layout(set=0,binding=54) uniform sampler2DArray kans_Thickness;
// Compare the visible receiver with the first surface facing the light.
// A missing shadow projection gives no evidence of a thin wall.
float KansWall(int kind, int i, vec3 p, vec3 L, float limit) {
    if (u_Object.MaterialRender.w!=0.) return 0.;
    int slice=KansMaskSlice(kind==0 ? 0 : kind==1 ? 1+i : kind==2 ? 257+i : 321+i);
    if(slice>=0){
        ivec2 pixel=ivec2(gl_FragCoord.xy);
        ivec3 dimensions=textureSize(kans_Thickness,0);
        if(slice>=dimensions.z || any(notEqual(dimensions.xy,textureSize(kans_ShadowMask,0).xy))) return 0.;
        float transmission=texelFetch(kans_Thickness,ivec3(pixel,slice),0).r;
        return transmission>0. ? .005*(1./transmission-1.) : 0.;
    }
    if(kind==3) return 0.;
    if (kind==0) {
        if (u_Frame.ShadowInfo.x==0.) return 0.;
        int c=KansShadowCascade(p);
        if(c<0) return 0.;
        vec4 clip=u_Frame.CascadeViewProjection[c]*vec4(p,1);
        vec3 q=clip.xyz/clip.w;
        if(any(greaterThan(abs(q.xy),vec2(1)))) return 0.;
        vec4 texel=u_Frame.CascadeTexel[c];
        vec2 local=q.xy*.5+.5;
        float sum=0.;
        // Average transmittance, not depth, across the footprint of the slab.
        float radius=clamp(limit/(16.*texel.x),.5,12.)/texel.z;
        for(int j=0;j<8;++j){
            vec2 uv=KansShadowUV(c,local+radius*KANS_POISSON[j]);
            float z=texelFetch(u_DirectionalShadowRaw,ivec2(uv*textureSize(u_DirectionalShadowRaw,0)),0).r;
            float t=(q.z-z)*texel.y;
            if(t>0. && t<limit) sum+=.005/(.005+t);
        }
        return sum>0. ? .005*(8./sum-1.) : 0.;
    }
    if(kind==2) {
        if(u_Frame.SpotShadowRect[i].z==0.) return 0.;
        vec4 clip=u_Frame.SpotViewProjection[i]*vec4(p,1);
        vec3 q=clip.xyz/clip.w;
        if(clip.w<=0. || any(greaterThan(abs(q.xy),vec2(1)))) return 0.;
        vec2 uv=KansSpotAtlasUV(i,q.xy*.5+.5);
        float z=texelFetch(u_SpotShadowRaw,ivec2(uv*textureSize(u_SpotShadowRaw,0)),0).r;
        return (clip.w-KansSpotLinearDepth(i,z))/max(.01,dot(-L,u_Frame.SpotDirectionOuter[i].xyz));
    }
    int slot=KansPointShadowSlot(i);
    if(slot<0 || slot>=4) return 0.;
    vec4 light=u_Frame.PointShadowPositionRange[slot];
    float dist=length(p-light.xyz);
    if(dist>=light.w || KansCubeCompare(slot,-L,dist/light.w)>.5) return 0.;
    float a=0., b=min(limit,dist);
    if(KansCubeCompare(slot,-L,(dist-b)/light.w)<.5) return 0.;
    for(int j=0;j<7;++j){
        float t=.5*(a+b);
        if(KansCubeCompare(slot,-L,(dist-t)/light.w)>.5) b=t;
        else a=t;
    }
    return b;
}
void KansBacklight(int kind,int i,vec3 p,vec3 N,KansLightSample light) {
    float cosine=-dot(N,light.ToLight);
    float limit=16.*max(kans_TransportRadius.x,max(kans_TransportRadius.y,kans_TransportRadius.z));
    if(cosine<=0. || limit<1e-6) return;
    float t=KansWall(kind,i,p,light.ToLight,limit);
    if(t>1e-6 && t<limit){
        // Conservative slab transmission falls approximately as 1 / (1 + d/2).
        // Fit absorption separately, in transport mean free paths.
        vec3 d=min(vec3(16),t/max(kans_TransportRadius,vec3(1e-7)));
        vec3 attenuation=exp(-kans_Absorption*d*d/(d+2.))/(1.+.52*d);
        // Long paths can escape a curved feature laterally. Preserve the
        // thin slab response for paths shorter than two transport lengths.
        attenuation*=1.-kans_Escape*smoothstep(2.,4.,16.*t/limit);
        kans_Through+=light.Radiance*(cosine*light.DiffuseScale/KANS_PI)*attenuation*
                      (1.-smoothstep(vec3(12),vec3(16),d));
    }
}
#endif
vec3 KansLayerLight(KansDirectLayers d, vec3 albedo, float metallic, float roughness, vec3 N, vec3 V,
                    vec3 L, vec3 radiance, vec3 specularScale, float diffuseScale) {
    vec3 base = KansDirectPbr(albedo,metallic,roughness,N,V,L,radiance,specularScale*d.compensation,diffuseScale,d.layers.puddle);
    KansStandardLayers l = d.layers;
#ifdef KANS_SCATTER
    kans_DirectDiffuse = KansDirectPbr(albedo,metallic,roughness,N,V,L,radiance,vec3(0),diffuseScale,l.puddle)
                         * d.sheenTransmission;
#endif
    if (dot(N,L)<0. && any(greaterThan(l.backlight,vec3(0))))
        return l.backlight*radiance*(diffuseScale*max(0.,-dot(N,L))*.318309886);
    if (any(greaterThan(l.sheen,vec3(0))))
        base = base*d.sheenTransmission + l.sheen*KansCharlie(N,V,L,l.sheenRoughness)*radiance*specularScale;
    if (l.coat>0) {
        float fc = .04+.96*pow(clamp(1-dot(V,normalize(V+L)),0.0,1.0),5.0);
        vec3 coat = KansDirectPbr(vec3(0),0,l.coatRoughness,l.coatNormal,V,L,radiance,specularScale*d.coatCompensation,0);
#ifdef KANS_SCATTER
        kans_DirectDiffuse *= 1.0-fc*l.coat;
#endif
        base = base*(1.0-fc*l.coat) + l.coat*coat;
    }
    return base;
}
)"
                 R"(vec3 KansShadePbr(vec3 albedo, float metallic, float roughness, float ao, vec3 N, vec3 worldPos, KansStandardLayers layers)
{
    roughness = clamp(roughness, 0.04, 1.0);
    metallic = clamp(metallic, 0.0, 1.0);
    vec3 V = normalize(u_Frame.CameraPosition.xyz - worldPos);
    vec3 R = reflect(-V, N);
#ifdef KANS_SURFACE_DIELECTRIC
    vec3 F0 = mix(KANS_SURFACE_DIELECTRIC, albedo, metallic);
#else
    vec3 F0 = mix(vec3(0.04), albedo, metallic);
#endif
    F0 = mix(F0,vec3(.02),layers.puddle);
    float NdotV = max(dot(N, V), 0.0);
    vec3 F = F0 + (max(vec3(1.0-roughness),F0)-F0)*pow(clamp(1.0-NdotV,0.0,1.0),5.0);
    KansEnergy energy = KansGgxEnergy(F0,F,NdotV,roughness);
#ifdef KANS_TEST_SINGLE_SCATTER
    energy.direct = vec3(1);
#endif
    // Bias shadow lookups toward the incident side of a thin sheet.
    bool thin=any(greaterThan(layers.backlight,vec3(0)));
    KansDirectLayers d = KansDirectLayers(layers,energy.direct,vec3(1),1);
    float fc = 0, sheenE = 0;
    KansEnergy coatEnergy;
    if (layers.coat>0) {
        layers.coatRoughness = clamp(layers.coatRoughness,.04,1.0);
        d.layers = layers;
        float nv = clamp(dot(layers.coatNormal,V),0.0,1.0);
        fc = .04+.96*pow(1.0-nv,5.0);
        coatEnergy = KansGgxEnergy(vec3(.04),vec3(fc),nv,layers.coatRoughness);
        d.coatCompensation = coatEnergy.direct;
    }
    float sheenPeak = max(max(layers.sheen.r,layers.sheen.g),layers.sheen.b);
    bool sheenEnabled = sheenPeak>0;
    if (sheenEnabled) {
        sheenE = textureLod(u_BrdfLUT,vec2(NdotV,layers.sheenRoughness),0).b;
        d.sheenTransmission = 1-sheenPeak*sheenE;
    }
#ifdef KANS_SCATTER
    vec3 loss=1.-clamp(albedo,0.,1.);
    kans_Absorption=1.18*loss*loss;
#endif
    vec3 Lo = vec3(0.0);
    int cell = KansClusterCell(worldPos);
    KansLightList points = KansClusterList(cell, 0, KansPointLightCount());
    for (int entry = 0; entry < points.Count; ++entry)
    {
        int i = KansLightIndex(points, entry);
        if (all(lessThanEqual(KansPointLightRadiance(i), vec3(0)))) continue;
        KansLightSample light = KansPointIncident(i, worldPos,
            thin && dot(N,KansPointLightPosition(i)-worldPos)<0. ? -N : N);
        Lo += KansLayerLight(d, albedo, metallic, roughness, N, V, light.ToLight,
                            light.Radiance, KansPointLightSpecular(i), light.DiffuseScale) * light.Visibility;
#ifdef KANS_SCATTER
        kans_Diffusion += kans_DirectDiffuse * light.Visibility;
        KansBacklight(1,i,worldPos,N,light);
#endif
    }
    if (u_Frame.DirectionalDirection.w != 0.0)
    {
        KansLightSample light = KansDirectionalIncident(worldPos,
            thin && dot(N,KansDirectionalToLight())<0. ? -N : N);
        Lo += KansLayerLight(d, albedo, metallic, roughness, N, V, light.ToLight,
                            light.Radiance, u_Frame.DirectionalSpecular.rgb, light.DiffuseScale) * light.Visibility
#ifdef KANS_DIRECTIONAL_TRANSMITTANCE
            * KANS_DIRECTIONAL_TRANSMITTANCE
#endif
            ;
#ifdef KANS_SCATTER
        kans_Diffusion += kans_DirectDiffuse * light.Visibility;
        KansBacklight(0,0,worldPos,N,light);
#endif
    }
    KansLightList spots = KansClusterList(cell, 1, KansSpotLightCount());
    for (int entry = 0; entry < spots.Count; ++entry)
    {
        int i = KansLightIndex(spots, entry);
        KansLightSample light = KansSpotIncident(i, worldPos,
            thin && dot(N,u_Frame.SpotPositionRange[i].xyz-worldPos)<0. ? -N : N);
        if (any(notEqual(light.Radiance, vec3(0))))
            Lo += KansLayerLight(d, albedo, metallic, roughness, N, V, light.ToLight,
                                light.Radiance, vec3(u_Frame.SpotScales[i].y), light.DiffuseScale) * light.Visibility;
#ifdef KANS_SCATTER
        if (any(notEqual(light.Radiance, vec3(0))))
            kans_Diffusion += kans_DirectDiffuse * light.Visibility;
        KansBacklight(2,i,worldPos,N,light);
#endif
    }
    KansLightList areas = KansClusterList(cell, 2, KansAreaLightCount());
    for (int entry=0; entry<areas.Count; ++entry) {
        int i = KansLightIndex(areas, entry);
#ifdef KANS_PARTICLE_DIFFUSE_ONLY
        // Standard particle pixel mode uses the same diffuse approximation as its vertex mode.
        vec3 delta=u_Frame.AreaPositionRange[i].xyz-worldPos;
        if(dot(delta,delta)>1e-8)
            Lo += albedo*KansAreaApproxRadiance(i,worldPos)*max(dot(N,normalize(delta)),0.0);
#else
        vec3 area = KansAreaPbr(i,albedo,metallic,roughness,N,V,worldPos,d.compensation);
        if (sheenEnabled) {
            vec3 L = KansAreaLightToLight(i,worldPos);
            area = area*d.sheenTransmission + layers.sheen*KansCharlie(N,V,L,layers.sheenRoughness)*
                   KansAreaApproxRadiance(i,worldPos)*u_Frame.AreaScales[i].y;
        }
        if (layers.coat>0) {
            vec3 coat = KansAreaPbr(i,vec3(0),0,layers.coatRoughness,layers.coatNormal,V,worldPos,d.coatCompensation);
            area = area*(1-fc*layers.coat) + coat*layers.coat;
        }
        if (any(greaterThan(layers.backlight,vec3(0))))
            Lo += layers.backlight*KansAreaLightDiffuseIrradiance(i,worldPos,-N);
        Lo += KansMaskVisibility(KansMaskSlice(321+i))*area;
#ifdef KANS_SCATTER
        vec3 toArea=KansAreaLightToLight(i,worldPos);
        KansBacklight(3,i,worldPos,N,KansLightSample(toArea,0.,KansAreaApproxRadiance(i,worldPos),1.,1.));
        kans_Diffusion += (1.-F0)*(1.-metallic)*albedo*KansAreaLightDiffuseIrradiance(i,worldPos,N)
                          *d.sheenTransmission*(1.-fc*layers.coat);
#endif
#endif
    }
    vec4 hit = vec4(0);
    float screenAO = 1.0;
#if defined(KANS_FRAGMENT_STAGE) && !defined(KANS_PARTICLE_DIFFUSE_ONLY)
    if (u_Object.MaterialRender.x != 2.0 && u_Object.MaterialRender.x < 6.0) {
        vec4 clip = u_Frame.ViewProjection * vec4(worldPos,1);
        screenAO = textureLod(u_AmbientOcclusion, clip.xy / clip.w * .5 + .5, 0).r;
    }
#endif
#if defined(KANS_FRAGMENT_STAGE) && !defined(KANS_PARTICLE_DIFFUSE_ONLY)
    if (u_Object.MaterialRender.x != 2.0 && u_Object.MaterialRender.x < 6.0 &&
        textureSize(u_ScreenSpaceReflections,0).x > 1) {
        vec4 clip = u_Frame.ViewProjection * vec4(worldPos,1);
        hit = textureLod(u_ScreenSpaceReflections, clip.xy / clip.w * .5 + .5, 0);
        hit.a = clamp(hit.a,0.0,1.0);
    }
#endif

    float visibility = min(ao,screenAO);
    vec3 specularIrradiance;
    vec3 irradiance = KansMaterialIrradiance(worldPos,N,V,specularIrradiance);
#ifdef KANS_TEST_SINGLE_SCATTER
    vec3 legacyDiffuse = irradiance*albedo;
    vec3 legacySky = mix(KansEnvironmentSpecular(worldPos,R,roughness),hit.rgb,hit.a);
    float legacyAO = clamp(pow(NdotV+screenAO,exp2(-16.0*roughness-1.0))-1.0+screenAO,0.0,1.0);
    return (((1.0-F)*(1.0-metallic)*legacyDiffuse+KansDirectionalAmbient()*albedo)*screenAO+
            legacySky*energy.singleScatter*legacyAO)*ao+Lo;
#endif
    vec3 kD = (1-energy.singleScatter-energy.multiScatter)*(1-metallic);
    vec3 ambient = (kD*irradiance+KansDirectionalAmbient())*albedo*screenAO*ao;
#ifdef KANS_SCATTER
    kans_Diffusion += ambient*d.sheenTransmission*(1.-fc*layers.coat);
    kans_Through *= (1.-metallic)*d.sheenTransmission*(1.-fc*layers.coat)*(1.-F0);
#endif
    // Thin sheets collect diffuse irradiance on the opposite hemisphere too.
    if (thin)
        ambient += layers.backlight * KansAmbientIrradiance(worldPos,-N,-V);
    ambient += KansIndirectSpecular(energy,worldPos,N,V,roughness,visibility,specularIrradiance,
                                    layers.coat>=.5 ? vec4(0) : hit);
    if (sheenEnabled)
        ambient = ambient*d.sheenTransmission + layers.sheen*sheenE*
                  KansEnvironmentSpecular(worldPos,R,layers.sheenRoughness)*
                  KansSpecularAO(N,V,layers.sheenRoughness,visibility);
    if (layers.coat>0) {
        vec3 coatIrradiance;
        KansMaterialIrradiance(worldPos,layers.coatNormal,V,coatIrradiance);
        vec3 coat = KansIndirectSpecular(coatEnergy,worldPos,layers.coatNormal,V,layers.coatRoughness,
                        visibility,coatIrradiance,layers.coat>=.5 ? hit : vec4(0));
        ambient = ambient*(1-fc*layers.coat) + coat*layers.coat;
    }
    return ambient + Lo;
}
vec3 KansShadePbr(vec3 albedo, float metallic, float roughness, float ao, vec3 N, vec3 worldPos)
{
    return KansShadePbr(albedo,metallic,roughness,ao,N,worldPos,KansNoLayers(N));
}
// Legacy display-referred helper. Retained for published/custom sources; HDR shaders return linear colour.
vec4 KansToneMap(vec3 color)
{
    color = color / (color + vec3(1.0));
    return vec4(pow(color, vec3(1.0 / 2.2)), 1.0);
}
#endif
)"},
            };
            return includes;
        }

        struct ExpectedMember
        {
            const char* Name;
            uint64_t    Offset;
            uint32_t    Components, Columns, ArrayCount;
        };
        struct ExpectedBinding
        {
            ShaderBindingKind           Kind;
            ShaderImageDimension        Dimension;
            uint64_t                    BlockBytes;
            std::vector<ExpectedMember> Members;
        };

        const ExpectedBinding& Expected(EngineBinding binding)
        {
            static const ExpectedBinding table[EngineBindingCount] = {
                {ShaderBindingKind::UniformBuffer,
                 ShaderImageDimension::Texture2D,
                 sizeof(EngineFrameUniforms),
                 {{"ViewProjection", 0, 4, 4, 1},
                  {"CameraPosition", 64, 4, 1, 1},
                  {"LightPositions", 80, 4, 1, EngineLightCount},
                  {"LightColors", 144, 4, 1, EngineLightCount},
                  {"LightDiffuse", 208, 4, 1, EngineLightCount},
                  {"Time", 272, 1, 1, 1},
                  {"DebugView", 276, 1, 1, 1},
                  {"FramePadding", 280, 2, 1, 1},
                  {"PointPositions", 288, 4, 1, EnginePointUniformLimit},
                  {"PointRadiance", 544, 4, 1, EnginePointUniformLimit},
                  {"PointSpecular", 800, 4, 1, EnginePointUniformLimit},
                  {"DirectionalDirection", 1056, 4, 1, 1},
                  {"DirectionalRadiance", 1072, 4, 1, 1},
                  {"DirectionalSpecular", 1088, 4, 1, 1},
                  {"DirectionalAmbient", 1104, 4, 1, 1},
                  {"LightingInfo", 1120, 4, 1, 1},
                  {"CascadeViewProjection", 1136, 4, 4, 4},
                  {"CascadeSplits", 1392, 4, 1, 1},
                  {"CascadeBlendStarts", 1408, 4, 1, 1},
                  {"CascadeTexel", 1424, 4, 1, 4},
                  {"ShadowInfo", 1488, 4, 1, 1},
                  {"ShadowCameraDepth", 1504, 4, 1, 1},
                  {"PointShadowIndices", 1520, 4, 1, 4},
                  {"PointShadowPositionRange", 1584, 4, 1, 4},
                  {"PointShadowParams", 1648, 4, 1, 4},
                  {"ShadowPass", 1712, 4, 1, 1},
                  {"ShadowPassPosition", 1728, 4, 1, 1},
                  {"PointShadowSourceRadius", 1744, 4, 1, 1},
                  {"EnvironmentInfo", 1760, 4, 1, 1},
                  {"View", 1776, 4, 4, 1},
                  {"Projection", 1840, 4, 4, 1},
                  {"InverseView", 1904, 4, 4, 1},
                  {"InverseProjection", 1968, 4, 4, 1},
                  {"ViewProjectionNoJitter", 2032, 4, 4, 1},
                  {"PreviousViewProjectionNoJitter", 2096, 4, 4, 1},
                  {"Jitter", 2160, 4, 1, 1},
                  {"SpotPositionRange", 2176, 4, 1, EngineSpotLightLimit},
                  {"SpotDirectionOuter", 3200, 4, 1, EngineSpotLightLimit},
                  {"SpotRadianceInner", 4224, 4, 1, EngineSpotLightLimit},
                  {"SpotScales", 5248, 4, 1, EngineSpotLightLimit},
                  {"PointDiffuseScales", 6272, 4, 1, 4},
                  {"DirectionalScales", 6336, 4, 1, 1},
                  {"PointRanges", 6352, 4, 1, 4},
                  {"SpotViewProjection", 6416, 4, 4, EngineSpotLightLimit},
                  {"SpotShadowRect", 10512, 4, 1, EngineSpotLightLimit},
                  {"SpotShadowParams", 11536, 4, 1, EngineSpotLightLimit},
                  {"SpotCookieTransform", 12560, 4, 1, EngineSpotLightLimit},
                  {"SpotCookieRect", 13584, 4, 1, EngineSpotLightLimit},
                  {"AreaPositionRange", 14608, 4, 1, EngineAreaLightLimit},
                  {"AreaRightWidth", 14864, 4, 1, EngineAreaLightLimit},
                  {"AreaUpHeight", 15120, 4, 1, EngineAreaLightLimit},
                  {"AreaRadiance", 15376, 4, 1, EngineAreaLightLimit},
                  {"AreaScales", 15632, 4, 1, EngineAreaLightLimit},
                  {"AreaSourceSize", 15888, 4, 1, EngineAreaLightLimit}}},
                {ShaderBindingKind::UniformBuffer,
                 ShaderImageDimension::Texture2D,
                 sizeof(EngineObjectUniforms),
                 {{"Transform", 0, 4, 4, 1}, {"NormalMatrix", 64, 4, 4, 1}, {"MaterialRender", 128, 4, 1, 1}}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Cube, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Cube, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Cube, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Cube, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Cube, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Cube, 0, {}},
                {},
                {},
                {},
                {}, // Reserved post-process bindings 11..14.
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
                {ShaderBindingKind::CombinedImageSampler, ShaderImageDimension::Texture2D, 0, {}},
            };
            return table[static_cast<uint32_t>(binding)];
        }

        AssetError Contract(const std::string& message)
        {
            return AssetError {AssetErrorCode::InvalidData, "Material Shader contract: " + message};
        }

        // Published shaders before DebugView contain only the original KansFrame members.
        constexpr size_t LegacyFrameMemberCount  = 6;
        constexpr size_t LegacyObjectMemberCount = 2;

        std::optional<AssetError> CheckEngineBinding(const ShaderResourceBinding& binding)
        {
            if (binding.Binding >= EngineBindingCount || (binding.Binding >= 11 && binding.Binding <= 14))
                return Contract("set 0 binding " + std::to_string(binding.Binding) +
                                " is not engine data; declare engine data with #include <Kans3D/Engine.glsl>");
            if (binding.Binding == uint32_t(EngineBinding::IrradianceVolumes))
            {
                if (binding.Kind == ShaderBindingKind::ReadOnlyStorageBuffer && binding.Count == 1 &&
                    binding.Name == "KansIrradianceVolumes" && (binding.BlockBytes == 16 || binding.BlockBytes == 16 + 12 * 192))
                    return std::nullopt;
                return Contract("Invalid irradiance volume list");
            }
            if (binding.Binding == uint32_t(EngineBinding::ShadowMask))
            {
                if (binding.Kind == ShaderBindingKind::CombinedImageSampler && binding.Count == 1 &&
                    binding.Dimension == ShaderImageDimension::Texture2DArray)
                    return std::nullopt;
                return Contract("Invalid shadow mask");
            }
            if (binding.Binding == uint32_t(EngineBinding::ShadowSlices))
            {
                if (binding.Kind == ShaderBindingKind::ReadOnlyStorageBuffer && binding.Name == "KansShadowSlices" &&
                    binding.Count == 1 && binding.BlockBytes == 4)
                    return std::nullopt;
                return Contract("Invalid shadow slices");
            }
            if (binding.Binding >= uint32_t(EngineBinding::VolumeTextures))
            {
                if (binding.Kind == ShaderBindingKind::CombinedImageSampler && binding.Count == 1 &&
                    binding.Dimension == ShaderImageDimension::Texture3D)
                    return std::nullopt;
                return Contract("Invalid irradiance volume texture");
            }
            if (binding.Binding == uint32_t(EngineBinding::ReflectionProbes))
            {
                if (binding.Kind == ShaderBindingKind::ReadOnlyStorageBuffer && binding.Count == 1 &&
                    binding.Name == "KansReflectionProbes" && binding.BlockBytes == 16)
                    return std::nullopt;
                return Contract("Invalid reflection probe list");
            }
            if (binding.Binding == uint32_t(EngineBinding::ProbeAtlas))
            {
                if (binding.Kind == ShaderBindingKind::CombinedImageSampler && binding.Count == 1 &&
                    binding.Dimension == ShaderImageDimension::CubeArray)
                    return std::nullopt;
                return Contract("Invalid reflection probe atlas");
            }
            if (binding.Binding == uint32_t(EngineBinding::ClusterLights))
            {
                if (binding.Kind == ShaderBindingKind::ReadOnlyStorageBuffer && binding.Count == 1 &&
                    binding.Name == "KansClusterLights" && binding.BlockBytes == EngineClusterLightHeaderBytes)
                    return std::nullopt;
                return Contract("set 0 binding 40 requires the engine cluster-light layout");
            }
            if (binding.Binding == uint32_t(EngineBinding::MaterialParameters))
            {
                const auto& members = binding.Members;
                if (binding.Kind == ShaderBindingKind::UniformBuffer && binding.Count == 1 &&
                    binding.Name == "KansMaterialParameters" &&
                    binding.BlockBytes == sizeof(MaterialParameterUniforms) && members.size() == 3)
                {
                    const auto memberMatches = [](const auto&       member,
                                                  const char*       name,
                                                  size_t            offset,
                                                  ShaderUniformType type,
                                                  uint32_t          count,
                                                  uint32_t          stride) {
                        return member.Name == name && member.Offset == offset && member.Type == type &&
                               member.Components == 4 && member.Columns == 1 && member.ArrayCount == count &&
                               member.ArrayStride == stride;
                    };
                    if (memberMatches(members[0], "Count", 0, ShaderUniformType::Unsigned, 1, 0) &&
                        memberMatches(members[1],
                                      "Keys",
                                      offsetof(MaterialParameterUniforms, Keys),
                                      ShaderUniformType::Unsigned,
                                      MaterialParameterSceneLimit / 2,
                                      16) &&
                        memberMatches(members[2],
                                      "Values",
                                      offsetof(MaterialParameterUniforms, Values),
                                      ShaderUniformType::Float,
                                      MaterialParameterSceneLimit,
                                      16))
                        return std::nullopt;
                }
                return Contract("set 0 binding 39 requires the generated material parameter collection layout");
            }
            const auto& expected = Expected(static_cast<EngineBinding>(binding.Binding));
            // Block sizes are reflected without tail padding; members pin the layout.
            bool matches =
                binding.Kind == expected.Kind && binding.Count == 1 && binding.BlockBytes <= expected.BlockBytes &&
                (binding.Kind != ShaderBindingKind::CombinedImageSampler || binding.Dimension == expected.Dimension) &&
                (binding.Members.size() == expected.Members.size() ||
                 (binding.Binding == uint32_t(EngineBinding::Frame) &&
                  (binding.Members.size() == LegacyFrameMemberCount || binding.Members.size() == 7 ||
                   binding.Members.size() == 17 || binding.Members.size() == 28 || binding.Members.size() == 29 ||
                   binding.Members.size() == 43)) ||
                 (binding.Binding == uint32_t(EngineBinding::Object) &&
                  binding.Members.size() == LegacyObjectMemberCount));
            for (size_t i = 0; matches && i < binding.Members.size(); ++i)
            {
                const auto& member = binding.Members[i];
                const auto& want   = expected.Members[i];
                matches            = member.Name == want.Name && member.Offset == want.Offset &&
                                     member.Type == ShaderUniformType::Float && member.Components == want.Components &&
                                     member.Columns == want.Columns && member.ArrayCount == want.ArrayCount;
            }
            if (!matches)
                return Contract("engine binding '" + binding.Name +
                                "' does not match the engine layout; use #include <Kans3D/Engine.glsl>");
            return std::nullopt;
        }
    } // namespace

    const std::map<std::string, std::string>& GetEngineShaderIncludes()
    {
        static const auto includes = [] {
            auto        result = EngineIncludes();
            const auto& engine = result.at("Kans3D/Engine.glsl");
            const auto  begin  = engine.find("#define KANS_LIGHT_COUNT");
            const auto  end    = engine.find("layout(set = 0, binding = 1, std140)");
            result.emplace("Kans3D/Frame.glsl",
                           "#ifndef KANS3D_FRAME_GLSL\n#define KANS3D_FRAME_GLSL\n" +
                               engine.substr(begin, end - begin) + "#endif\n");
            return result;
        }();
        return includes;
    }

    const std::string* FindEngineShaderInclude(const std::string& name)
    {
        const auto& includes = GetEngineShaderIncludes();
        const auto  found    = includes.find(name);
        return found == includes.end() ? nullptr : &found->second;
    }

    std::optional<AssetError> CheckEngineShaderContract(const ShaderData& shader)
    {
        const auto check = [](const auto& reflection, ShaderDomain domain, bool main) -> std::optional<AssetError> {
            bool usesEngine = domain == ShaderDomain::UI;
            for (const auto& stage : reflection)
                for (const auto& binding : stage.Bindings)
                    usesEngine |= binding.Set == EngineDescriptorSet &&
                                  (binding.Name == "KansFrame" || binding.Name == "KansObject");
            if (!usesEngine)
                return std::nullopt; // Generic RHI shaders do not promise the engine material ABI.
            if (main && (domain == ShaderDomain::UI || reflection.size() == 2))
            {
                auto contract = ValidateMaterialShaderInterface(reflection, domain);
                if (auto* error = std::get_if<AssetError>(&contract))
                    return AssetError {AssetErrorCode::StaleShaderContract, error->Message};
            }
            else
                for (const auto& stage : reflection)
                    for (const auto& binding : stage.Bindings)
                        // Standalone stage products have no material domain yet (a post-process
                        // fragment can also be imported separately). Check their engine buffers only.
                        if (binding.Set == EngineDescriptorSet &&
                            (!main || binding.Name == "KansFrame" || binding.Name == "KansObject" ||
                             binding.Binding == uint32_t(EngineBinding::MaterialParameters)))
                            if (auto error = CheckEngineBinding(binding))
                                return AssetError {AssetErrorCode::StaleShaderContract, error->Message};
            return std::nullopt;
        };
        if (auto error = check(shader.Reflection, shader.Domain, true))
            return error;
        for (const auto& pass : shader.Passes)
            if (auto error = check(pass.Reflection, ShaderDomain::Surface, false))
                return error;
        return std::nullopt;
    }

    static std::variant<std::monostate, AssetError>
    ValidateMaterialInterface(const std::vector<ShaderStageReflection>& reflection,
                              bool                                      depthOnly,
                              ShaderDomain                              domain       = ShaderDomain::Surface,
                              bool                                      depthNormals = false)
    {
        const ShaderStageReflection* vertex   = nullptr;
        const ShaderStageReflection* fragment = nullptr;
        for (const auto& stage : reflection)
        {
            if (stage.Stage == ShaderProductStage::Vertex)
                vertex = &stage;
            else if (stage.Stage == ShaderProductStage::Fragment)
                fragment = &stage;
        }
        if (!vertex || !fragment || reflection.size() != 2)
            return Contract("a vertex and a fragment stage are required");

        if (domain == ShaderDomain::PostProcess && !vertex->Inputs.empty())
            return Contract("post-process vertex stage must have no inputs");
        // Engine mesh layout: position, normal, uv, color, tangent.
        constexpr uint32_t vertexComponents[] = {3, 3, 2, 4, 4};
        if (domain == ShaderDomain::UI)
        {
            constexpr uint32_t widths[] = {2, 2, 4, 4, 4, 4, 4, 4, 4, 1};
            if (vertex->Inputs.size() != std::size(widths) || vertex->Outputs.size() != 12 ||
                fragment->Inputs.size() != 12 || vertex->PushConstantBytes || fragment->PushConstantBytes)
                return Contract("invalid UI stages or push constants");
            for (const auto& input : vertex->Inputs)
                if (input.Location >= std::size(widths) || input.Components != widths[input.Location] ||
                    input.Scalar != ShaderInterfaceScalar::Float || input.Columns != 1)
                    return Contract("invalid UI vertex input");
            constexpr uint32_t varyings[] = {2, 4, 4, 4, 4, 4, 4, 2, 2, 2, 4, 1};
            for (const auto* values : {&vertex->Outputs, &fragment->Inputs})
                for (const auto& value : *values)
                    if (value.Location >= std::size(varyings) || value.Components != varyings[value.Location] ||
                        value.Scalar != ShaderInterfaceScalar::Float || value.Columns != 1)
                        return Contract("invalid UI stage linkage");
            for (const auto* stage : {vertex, fragment})
            {
                bool draw = false, picture = false;
                for (const auto& b : stage->Bindings)
                {
                    const bool sampler = b.Kind == ShaderBindingKind::CombinedImageSampler && b.FloatSampler2D &&
                                         b.Dimension == ShaderImageDimension::Texture2D;
                    if (b.Count != 1 || (!sampler && b.Kind != ShaderBindingKind::UniformBuffer))
                        return Contract("UI permits only uniform blocks and sampler2D: " + b.Name);
                    if (b.Set == 0)
                    {
                        if (b.Binding == 0 && !sampler && b.BlockBytes == 96 && b.Members.size() == 3 &&
                            b.Members[0].Columns == 4 && b.Members[0].Offset == 0 && b.Members[0].MatrixStride == 16 &&
                            !b.Members[0].RowMajor && b.Members[1].Offset == 64 && b.Members[2].Offset == 80 &&
                            std::all_of(b.Members.begin(), b.Members.end(), [](const auto& member) {
                                return member.Type == ShaderUniformType::Float && member.Components == 4 &&
                                       !member.ArrayStride && member.ArrayCount == 1;
                            }))
                            draw = true;
                        else if (b.Binding == 1 && sampler && stage == fragment)
                            picture = true;
                        else
                            return Contract("invalid UI engine binding: " + b.Name);
                    }
                    else
                    {
                        if (stage != fragment || b.Set != 1)
                            return Contract("UI parameters require set 1");
                        for (const auto& member : b.Members)
                            if (member.Type != ShaderUniformType::Float || member.Columns != 1 || member.ArrayStride ||
                                member.ArrayCount != 1 || member.Components > 4)
                                return Contract("UI requires float or vector: " + member.Name);
                    }
                }
                if (!draw || (stage == fragment && !picture))
                    return Contract("missing UI engine binding");
            }
        }
        else
            for (const auto& input : vertex->Inputs)
                if ((input.Location >= 5 && input.Location != 7 && !(input.Location == 6 && input.Name == "a_UV1")) ||
                    input.Columns != 1 || input.Scalar != ShaderInterfaceScalar::Float ||
                    input.Components != (input.Location == 7 ? 3 :
                                         input.Location == 6 ? 2 :
                                                               vertexComponents[input.Location]))
                    return Contract("vertex input '" + input.Name + "' does not match the engine vertex layout");
        auto colorOutputs = fragment->Outputs;
        if (domain == ShaderDomain::Surface && !depthOnly && !depthNormals)
            colorOutputs.erase(std::remove_if(colorOutputs.begin(),
                                              colorOutputs.end(),
                                              [](const auto& output) {
                                                  return output.Name == "kans_TemporalResponse" &&
                                                         output.Location == 3 && output.Components == 2 &&
                                                         output.Columns == 1 &&
                                                         output.Scalar == ShaderInterfaceScalar::Float;
                                              }),
                               colorOutputs.end());
        if (!(depthOnly && colorOutputs.empty()) &&
            (colorOutputs.size() != 1 || colorOutputs[0].Location != 0 || colorOutputs[0].Components != 4 ||
             colorOutputs[0].Columns != 1 || colorOutputs[0].Scalar != ShaderInterfaceScalar::Float))
            return Contract(depthNormals ?
                                "DepthNormals fragment stage must write one vec4 normal/roughness at location 0" :
                                "the fragment stage must write one vec4 color at location 0");

        if (domain == ShaderDomain::UI)
            return std::monostate {};
        for (const auto& stage : reflection)
            for (const auto& binding : stage.Bindings)
            {
                if (binding.Set == EngineDescriptorSet)
                {
                    if (domain == ShaderDomain::PostProcess && binding.Binding != 0 &&
                        binding.Binding != uint32_t(EngineBinding::MaterialParameters))
                    {
                        if (stage.Stage != ShaderProductStage::Fragment || binding.Binding < 11 ||
                            binding.Binding > 15 || binding.Kind != ShaderBindingKind::CombinedImageSampler ||
                            binding.Count != 1 || binding.Dimension != ShaderImageDimension::Texture2D)
                            return Contract("invalid post-process engine binding");
                    }
                    else if (auto error = CheckEngineBinding(binding))
                        return *error;
                }
                else if (binding.Set == MaterialDescriptorSet)
                {
                    if (binding.Kind == ShaderBindingKind::CombinedImageSampler &&
                        binding.Dimension != ShaderImageDimension::Texture2D)
                        return Contract("material sampler '" + binding.Name + "' must be a sampler2D");
                }
                else
                    return Contract("'" + binding.Name + "' uses descriptor set " + std::to_string(binding.Set) +
                                    "; only set 0 (engine) and set 1 (material) are available");
            }
        return std::monostate {};
    }

    std::variant<std::monostate, AssetError>
    ValidateMaterialShaderInterface(const std::vector<ShaderStageReflection>& reflection, ShaderDomain domain)
    {
        return ValidateMaterialInterface(reflection, false, domain);
    }

    namespace
    {
        bool MemberSubset(const ShaderUniformMember& a, const ShaderUniformMember& b)
        {
            if (a.Name != b.Name || a.Offset != b.Offset || a.Type != b.Type || a.Components != b.Components ||
                a.Columns != b.Columns || a.ArrayCount != b.ArrayCount || a.ArrayStride != b.ArrayStride ||
                a.MatrixStride != b.MatrixStride || a.RowMajor != b.RowMajor || a.Bytes > b.Bytes)
                return false;
            if (a.Type != ShaderUniformType::Struct && a.Bytes != b.Bytes)
                return false;
            for (const auto& member : a.Members)
            {
                auto found = std::find_if(
                    b.Members.begin(), b.Members.end(), [&](const auto& want) { return want.Name == member.Name; });
                if (found == b.Members.end() || !MemberSubset(member, *found))
                    return false;
            }
            return true;
        }
        bool BindingSubset(const ShaderResourceBinding& a, const ShaderResourceBinding& b)
        {
            if (a.Kind != b.Kind || a.Set != b.Set || a.Binding != b.Binding || a.Count != b.Count ||
                a.Dimension != b.Dimension || a.Name != b.Name || a.BlockBytes > b.BlockBytes)
                return false;
            for (const auto& member : a.Members)
            {
                auto found = std::find_if(
                    b.Members.begin(), b.Members.end(), [&](const auto& want) { return want.Name == member.Name; });
                if (found == b.Members.end() || !MemberSubset(member, *found))
                    return false;
            }
            return true;
        }
    } // namespace
    std::variant<std::monostate, AssetError> ValidateRenderTextureVariant(const ShaderProgramCode& main,
                                                                          const ShaderProgramCode& variant)
    {
        if (variant.Modules.empty())
            return std::monostate {};
        if (variant.Modules.size() != 1 || variant.Modules[0].Stage != ShaderProductStage::Fragment)
            return Contract("RenderTexture variant must contain one fragment stage");
        auto original = InspectShaderProgram(main), inspected = InspectShaderProgram(variant);
        if (auto* e = std::get_if<AssetError>(&original))
            return *e;
        if (auto* e = std::get_if<AssetError>(&inspected))
            return *e;
        const auto bindings = MaterialShaderResources(std::get<std::vector<ShaderStageReflection>>(original));
        for (const auto& binding : MaterialShaderResources(std::get<std::vector<ShaderStageReflection>>(inspected)))
        {
            const auto found = std::find_if(
                bindings.begin(), bindings.end(), [&](const auto& b) { return b.Binding == binding.Binding; });
            if (found == bindings.end() || !BindingSubset(binding, *found))
                return Contract("RenderTexture variant changes material binding " + std::to_string(binding.Binding));
        }
        return std::monostate {};
    }

    std::variant<std::monostate, AssetError> ValidateMaterialShaderPasses(const ShaderProgramCode&       main,
                                                                          const std::vector<ShaderPass>& passes)
    {
        if (passes.empty())
            return std::monostate {}; // Generic single-stage products retain their existing contract.
        auto inspected = InspectShaderProgram(main);
        if (auto* error = std::get_if<AssetError>(&inspected))
            return *error;
        const auto& reflection = std::get<std::vector<ShaderStageReflection>>(inspected);
        auto        valid      = ValidateMaterialShaderInterface(reflection);
        if (auto* error = std::get_if<AssetError>(&valid))
            return *error;
        std::map<std::pair<uint32_t, uint32_t>, ShaderResourceBinding> bindings;
        for (const auto& stage : reflection)
            for (const auto& binding : stage.Bindings)
            {
                auto [found, inserted] = bindings.emplace(std::make_pair(binding.Set, binding.Binding), binding);
                if (!inserted && (!BindingSubset(binding, found->second) || !BindingSubset(found->second, binding)))
                    return Contract("main pass has inconsistent resource names/layouts across stages");
            }
        std::set<std::string> names;
        if (passes.size() > 32)
            return Contract("too many additional passes");
        for (const auto& pass : passes)
        {
            const auto fail = [&](const std::string& message) {
                return Contract("pass '" + pass.Name + "': " + message);
            };
            const auto token = [](const std::string& value) {
                return !value.empty() && value.size() <= 256 &&
                       std::all_of(
                           value.begin(), value.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; });
            };
            const auto& state = pass.State;
            if (!token(pass.Name) || pass.Name == "Main" || !token(pass.Tag) || !names.insert(pass.Name).second)
                return fail("invalid/duplicate name or tag");
            if (uint32_t(state.Cull) > 2 || uint32_t(state.DepthCompare) > 7 || state.ColorWriteMask > 15 ||
                uint32_t(state.SourceColor) > 9 || uint32_t(state.DestinationColor) > 9 ||
                uint32_t(state.SourceAlpha) > 9 || uint32_t(state.DestinationAlpha) > 9)
                return fail("invalid render state");
            auto extra = InspectShaderProgram(pass.Code);
            if (auto* error = std::get_if<AssetError>(&extra))
                return fail(error->Message);
            const auto& stages   = std::get<std::vector<ShaderStageReflection>>(extra);
            auto        contract = ValidateMaterialInterface(stages,
                                                             pass.Tag == "ShadowCaster" || pass.Tag == "DepthOnly",
                                                             ShaderDomain::Surface,
                                                             pass.Tag == "DepthNormals");
            if (auto* error = std::get_if<AssetError>(&contract))
                return fail(error->Message);
            std::set<uint32_t> engine;
            for (const auto& stage : stages)
                for (const auto& binding : stage.Bindings)
                {
                    auto found = bindings.find({binding.Set, binding.Binding});
                    if (found == bindings.end() || !BindingSubset(binding, found->second))
                        return fail("set " + std::to_string(binding.Set) + " binding " +
                                    std::to_string(binding.Binding) + " ('" + binding.Name +
                                    "') is not a subset of the main pass layout");
                    if (binding.Set == 0)
                    {
                        if (!BindingSubset(found->second, binding))
                            return fail("set 0 contract differs from main pass");
                        engine.insert(binding.Binding);
                    }
                }
            for (const auto& [key, binding] : bindings)
                if (key.first == 0 && key.second < uint32_t(EngineBinding::DirectionalShadow) &&
                    !engine.count(key.second))
                    return fail("set 0 contract omits main pass binding " + std::to_string(key.second));
        }
        return std::monostate {};
    }

    std::vector<ShaderResourceBinding> MaterialShaderResources(const std::vector<ShaderStageReflection>& reflection)
    {
        std::map<uint32_t, ShaderResourceBinding> merged;
        for (const auto& stage : reflection)
            for (const auto& binding : stage.Bindings)
                if (binding.Set == MaterialDescriptorSet)
                    merged.emplace(binding.Binding, binding);
        std::vector<ShaderResourceBinding> result;
        for (auto& entry : merged)
            result.push_back(std::move(entry.second));
        return result;
    }
    std::variant<std::monostate, AssetError>
    ValidateMaterialParameterGroups(const std::vector<MaterialParameterGroup>& groups,
                                    const std::vector<ShaderStageReflection>&  reflection)
    {
        std::set<std::string> names, used, groupNames;
        for (const auto& resource : MaterialShaderResources(reflection))
            if (resource.Kind == ShaderBindingKind::CombinedImageSampler)
                names.insert(resource.Name);
            else
                for (const auto& member : resource.Members)
                    if (member.Type != ShaderUniformType::Struct)
                        names.insert(member.Name);
        if (groups.size() > 4096)
            return AssetError {AssetErrorCode::InvalidData, "Too many Shader groups"};
        for (const auto& group : groups)
        {
            if (group.Name.empty() || group.Name.size() > 256 || group.Members.empty() || group.Members.size() > 4096 ||
                !groupNames.insert(group.Name).second || group.Name.front() == ' ' || group.Name.back() == ' ' ||
                std::any_of(group.Name.begin(), group.Name.end(), [](unsigned char c) { return c < 32 || c == 127; }))
                return AssetError {AssetErrorCode::InvalidData, "Invalid or duplicate Shader group name"};
            for (const auto& member : group.Members)
                if (!names.count(member) || !used.insert(member).second)
                    return AssetError {AssetErrorCode::InvalidData,
                                       "Unknown or repeated Shader group member '" + member + "'"};
        }
        return std::monostate {};
    }
} // namespace Kans
