// Included inside namespace Kans.
namespace
{
    void ReplaceRayText(std::string& code, const std::string& key, const std::string& replacement)
    {
        for (size_t pos = 0; (pos = code.find(key, pos)) != std::string::npos; pos += replacement.size())
            code.replace(pos, key.size(), replacement);
    }

    std::string ExpandRayIncludes(std::string code)
    {
        for (size_t pos = 0; (pos = code.find("#include <Kans3D/", pos)) != std::string::npos;)
        {
            auto end     = code.find('>', pos);
            auto name    = code.substr(pos + 10, end - pos - 10);
            auto include = FindEngineShaderInclude(name);
            if (!include)
                throw std::runtime_error("Missing ray include " + name);
            code.replace(pos, end - pos + 1, *include);
        }
        return code;
    }

    constexpr char RayHeader[] = R"(#version 460
#extension GL_EXT_ray_tracing : require
#define KANS_PIPELINE
#define KANS_RAY_GEOMETRY
#include <Kans3D/RayQuery.glsl>
#include <Kans3D/Surface.glsl>
struct HitPayload {
#ifdef PROBE_PAYLOAD
    uint baseXY, baseZnx, normalYZ, emissionXY, emissionZtx, transmissionYZ;
    float distanceFace;
#else
#ifdef PATH_PAYLOAD
    // Any-hit reads the same first word for surface and visibility rays.
    uint randomState;
#endif
    KansPackedSurface value;
    float t;
#ifdef PATH_PAYLOAD
    uint section, primitive;
#else
    uint front;
#endif
#endif
#ifndef PATH_PAYLOAD
    uint renderLayers;
#endif
};
)";
    constexpr char RayCalls[]  = R"(
layout(location=0) rayPayloadEXT float blocker;
#ifdef PATH_PAYLOAD
uint pathBounce, rayOrdinal;
uint raySeed(){
    uint pixel=gl_LaunchIDEXT.x+gl_LaunchSizeEXT.x*gl_LaunchIDEXT.y;
    // A positive finite float denotes an accepted blocker. Only miss writes -1.
    return 0x3f800000u | (pcg(pixel ^ pcg(pathBounce) ^ pcg(rng+rayOrdinal++)) & 0x007fffffu);
}
#endif
#ifdef KANS_HIT_LIGHTING
layout(location=1) rayPayloadEXT HitPayload kansPayload;
#endif
bool KansAnyHit(accelerationStructureEXT top,uint mask,vec3 o,float lo,vec3 d,float hi) {
#ifdef PATH_PAYLOAD
    blocker=uintBitsToFloat(raySeed());
#else
    blocker=1.;
#endif
#ifdef REORDER_RAYS
#ifdef PROBE_PAYLOAD
    // Regroup the surviving lanes after per-light rejection.
    reorderThreadNV(0u,0u);
#endif
    hitObjectNV shadow;
    hitObjectTraceRayNV(shadow,top,gl_RayFlagsTerminateOnFirstHitEXT|gl_RayFlagsSkipClosestHitShaderEXT,mask,0,1,0,o,lo,d,hi,0);
    return hitObjectIsHitNV(shadow);
#else
    traceRayEXT(top,gl_RayFlagsTerminateOnFirstHitEXT|gl_RayFlagsSkipClosestHitShaderEXT,mask,0,1,0,o,lo,d,hi,0);
    return blocker>=0.;
#endif
}
bool KansAnyHit(accelerationStructureEXT top,uint mask,vec3 o,float lo,vec3 d,float hi,out float t) {
    // Soft shadows need the first accepted blocker's distance for penumbra filtering.
    traceRayEXT(top,gl_RayFlagsTerminateOnFirstHitEXT,mask,0,1,0,o,lo,d,hi,0);
    t=blocker;
    return t>=0.;
}
bool KansClosestHit(accelerationStructureEXT top,uint mask,vec3 o,float lo,vec3 d,float hi,uint flags,out KansRayHit h) {
#ifdef KANS_HIT_LIGHTING
#ifdef PATH_PAYLOAD
    kansPayload.randomState=rng;
    kansPayload.t=-1.;
#endif
#ifdef REORDER_RAYS
    hitObjectNV object;
    hitObjectTraceRayNV(object,top,flags,mask,0,1,1,o,lo,d,hi,1);
#ifdef PROBE_PAYLOAD
    reorderThreadNV(object);
#else
    uint hint=0;
    if(hitObjectIsHitNV(object)){
        uint section=records[hitObjectGetInstanceCustomIndexNV(object)].z+hitObjectGetGeometryIndexNV(object);
        hint=sections[section].surfaceIndex;
    }
    reorderThreadNV(object,hint,8);
#endif
    hitObjectExecuteShaderNV(object,1);
#else
    traceRayEXT(top,flags,mask,0,1,1,o,lo,d,hi,1);
#endif
#ifdef PROBE_PAYLOAD
    h.frontFace=kansPayload.distanceFace>0.;
    h.t=abs(kansPayload.distanceFace);
    return h.t>0.;
#else
#ifdef PATH_PAYLOAD
    rng=kansPayload.randomState;
    h.geometry=kansPayload.section;
    h.primitive=kansPayload.primitive;
#else
    h.frontFace=kansPayload.front!=0;
#endif
    h.t=kansPayload.t;
#endif
#else
    // AO weights the nearest committed intersection, not the first traversal candidate.
    traceRayEXT(top,flags,mask,0,1,0,o,lo,d,hi,0);
    h.t=blocker;
#endif
    return h.t>=0.;
}
)";
    constexpr char HitInput[]  = R"(
layout(shaderRecordEXT,std430) buffer Record { uint materialIndex; uint dither; };
hitAttributeEXT vec2 bary;
vec3 readVector(KansVertices stream,uint offset) {
    return vec3(stream.values[offset],stream.values[offset+1],stream.values[offset+2]);
}
KansSurfaceInput reconstruct(KansGeometry g) {
    vec3 weights=vec3(1.-bary.x-bary.y,bary);
    vec3 n=vec3(0), positions[3];
    vec4 color=vec4(0), tangent=vec4(0);
    vec2 uv=vec2(0);
    for(uint j=0;j<3;j++) {
        uint ix=KansVertex(g,3u*gl_PrimitiveID+j);
        uint start=ix*g.stride/4;
        positions[j]=readVector(g.positions,ix*g.normalStride/4);
        n+=weights[j]*readVector(g.normals,ix*g.normalStride/4);
        uint u=start+g.uvOffset/4;
        uv+=weights[j]*vec2(g.vertices.values[u],g.vertices.values[u+1]);
        if(g.stride>=64) {
            color+=weights[j]*vec4(readVector(g.vertices,start+8),g.vertices.values[start+11]);
            tangent+=weights[j]*vec4(readVector(g.vertices,start+12),g.vertices.values[start+15]);
        }
    }
    mat3 normalMatrix=transpose(mat3(gl_WorldToObjectEXT));
    vec3 geom=normalize(normalMatrix*cross(positions[1]-positions[0],positions[2]-positions[0]));
    n=normalize(normalMatrix*n);
    if(g.spriteRepeat.z!=0.) {
        color=vec4(1);
        uv=KansHitUV(g,uv);
        vec2 flip=sign((g.spriteRect.zw-g.spriteRect.xy)*g.spriteRepeat.xy);
        tangent.xyz*=flip.x;
        tangent.w*=flip.x*flip.y;
        if(g.spriteNormal.w>0.) n=normalize(g.spriteNormal.xyz);
    }
    if(dot(n,gl_WorldRayDirectionEXT)>0.) n=-n;
    vec3 t=mat3(gl_ObjectToWorldEXT)*tangent.xyz;
    t-=n*dot(n,t);
    t=length(t)>1e-5?normalize(t):vec3(0);
    return KansSurfaceInput(gl_WorldRayOriginEXT+gl_HitTEXT*gl_WorldRayDirectionEXT,geom,n,
        mat3(t,cross(n,t)*sign(tangent.w),n),uv,color,mat4(gl_ObjectToWorldEXT),
        gl_InstanceCustomIndexEXT,g.time,-gl_WorldRayDirectionEXT,gl_HitKindEXT==gl_HitKindFrontFacingTriangleEXT);
}
)";
    constexpr char HitMain[]   = R"(
#if defined(ANY_HIT) && defined(PATH_PAYLOAD) && !defined(NON_CASTER)
layout(location=0) rayPayloadInEXT uint seedIn;
#elif !defined(ANY_HIT) || defined(PATH_PAYLOAD)
layout(location=1) rayPayloadInEXT HitPayload result;
#endif
void main(){
    KansGeometry g=sections[records[gl_InstanceCustomIndexEXT].z+gl_GeometryIndexEXT];
#ifdef ANY_HIT
    if(g.spriteRepeat.w!=0. && (gl_IncomingRayFlagsEXT & gl_RayFlagsTerminateOnFirstHitEXT)!=0u &&
       gl_HitKindEXT==gl_HitKindFrontFacingTriangleEXT) ignoreIntersectionEXT;
#endif
#if defined(ANY_HIT) && defined(PATH_PAYLOAD)
#ifdef NON_CASTER
    #define seedIn result.randomState
#endif
    // Hit-object traversal defers closest-hit execution, so SkipClosestHit
    // need not reach any-hit. Only visibility rays terminate on first hit.
    bool visibilityRay=(gl_IncomingRayFlagsEXT & gl_RayFlagsTerminateOnFirstHitEXT)!=0u;
    if(!visibilityRay) rng=seedIn;
    else rng=pcg(seedIn ^ pcg(gl_InstanceCustomIndexEXT) ^ pcg(gl_PrimitiveID) ^ gl_GeometryIndexEXT);
#endif
#ifdef FAST_ALPHA
#ifdef PATH_PAYLOAD
    bool passed=KansAlphaPass(gl_InstanceCustomIndexEXT,gl_GeometryIndexEXT,gl_PrimitiveID,bary);
    if(!visibilityRay) seedIn=rng;
    if(!passed) ignoreIntersectionEXT;
#elif defined(DITHER_ALPHA)
    if(g.alphaMaterial!=0xffffffffu) {
        uint first=3u*gl_PrimitiveID;
        vec2 uv=KansUV(g,first)*(1.-bary.x-bary.y)+KansUV(g,first+1)*bary.x+KansUV(g,first+2)*bary.y;
        KansStandardMaterial row=kans_Materials[g.alphaMaterial];
        uv=KansStandardUV(KansHitUV(g,uv),row.Parameters.UVTiling,row.Parameters.UVOffset);
        float alpha=g.factor*textureLod(kans_MaterialTextures[nonuniformEXT(row.Textures.x)],uv,0.).a;
        float threshold=fract(52.982*fract(dot(vec2(gl_LaunchIDEXT.xy),vec2(.06711,.00583))+g.time));
        if(alpha<threshold) ignoreIntersectionEXT;
    }
#else
    if(!KansAlphaPass(gl_InstanceCustomIndexEXT,gl_GeometryIndexEXT,gl_PrimitiveID,bary)) ignoreIntersectionEXT;
#endif
#else
#ifdef NON_CASTER
#ifdef STANDARD_ALPHA
    bool passed=KansAlphaPass(gl_InstanceCustomIndexEXT,gl_GeometryIndexEXT,gl_PrimitiveID,bary);
    seedIn=rng;
    if(!passed) ignoreIntersectionEXT;
#endif
    if(result.t>=0. && result.t<=gl_HitTEXT) ignoreIntersectionEXT;
#elif defined(PATH_PAYLOAD) && !defined(ANY_HIT)
    // Alpha clip and AO are dead after acceptance. Their word carries
    // nearest caster distance even when a closer non-caster won.
    if(result.t>=0. && result.t<=gl_HitTEXT) {
        result.value.a.z=floatBitsToUint(gl_HitTEXT);
        return;
    }
#endif
    KansSurfaceInput i=reconstruct(g);
#ifdef KANS_EVALUATE
    KansSurface s=KANS_EVALUATE(i);
#ifdef KANS_CUSTOM_SURFACE
    if(g.spriteRepeat.z!=0.) {
        vec4 tint=g.spriteColor;
#ifdef KANS_SPRITE_TEXTURES
        if(g.alphaMaterial!=0xffffffffu) {
            uint image=kans_Materials[g.alphaMaterial].Textures.x;
            tint*=textureLod(kans_MaterialTextures[nonuniformEXT(image)],i.UV0,0.);
        }
#endif
        s.BaseColor*=tint.rgb;
        s.Opacity*=tint.a;
        s.AlphaClip=max(s.AlphaClip,g.cutoff);
    }
#endif
#else
    KansSurface s=KansDefaultSurface(i);
    s.BaseColor=g.baseColor.rgb;
#ifdef PATH_PAYLOAD
    s.Metallic=-1.;
#endif
    s.Emission=g.emission.rgb*g.emission.a;
#endif
#ifdef ANY_HIT
    float threshold=s.AlphaClip;
#ifdef PATH_PAYLOAD
    if(dither!=0u) {
        threshold=random01();
        if(!visibilityRay) seedIn=rng;
    }
#else
    if(dither!=0u) threshold=fract(52.982*fract(dot(vec2(gl_LaunchIDEXT.xy),vec2(.06711,.00583))+g.time));
#endif
    if(s.Opacity<threshold) ignoreIntersectionEXT;
#endif
#if !defined(ANY_HIT) || defined(NON_CASTER)
#ifndef PATH_PAYLOAD
    result.renderLayers=records[gl_InstanceCustomIndexEXT].w;
#endif
#ifdef PROBE_PAYLOAD
    result.baseXY=packHalf2x16(s.BaseColor.xy);
    result.baseZnx=packHalf2x16(vec2(s.BaseColor.z,s.Normal.x));
    result.normalYZ=packHalf2x16(s.Normal.yz);
    result.emissionXY=packHalf2x16(s.Emission.xy);
    result.emissionZtx=packHalf2x16(vec2(s.Emission.z,s.Transmission.x));
    result.transmissionYZ=packHalf2x16(s.Transmission.yz);
    result.distanceFace=i.FrontFace?gl_HitTEXT:-gl_HitTEXT;
#else
    result.value=KansPackSurface(s);
#if defined(PATH_PAYLOAD) && !defined(NON_CASTER)
    result.value.a.z=floatBitsToUint(gl_HitTEXT);
#endif
    result.t=gl_HitTEXT;
#ifdef PATH_PAYLOAD
    result.section=records[gl_InstanceCustomIndexEXT].z+gl_GeometryIndexEXT;
    result.primitive=gl_PrimitiveID;
#ifdef NON_CASTER
    ignoreIntersectionEXT;
#endif
#else
    result.front=uint(i.FrontFace);
#endif
#endif
#endif
#endif
}
)";

    std::string MaterialHeader(bool path, bool probe, bool textures)
    {
        std::string base = RayHeader;
        if (probe)
            base.insert(base.find("#define KANS_PIPELINE"), "#define PROBE_PAYLOAD\n");
        if (path)
        {
            // PT uses the facing word for stochastic alpha state. The two extra
            // words identify the triangle for the competing emissive light PDF.
            std::string prefix = "#define PATH_PAYLOAD\n#define KANS_PATH\n";
            prefix +=
#include "PathRandom.inl"
                ;
            if (textures)
                prefix += "#define KANS_RAY_ALPHA\n#define KANS_BINDLESS_STANDARD\n#include <Kans3D/StandardMaterial.glsl>\n";
            base.insert(base.find("#define KANS_PIPELINE"), prefix);
        }
        return base;
    }

    using RayKind = RayTracingScene::TraceKind;
    using HitRow  = RayTracingScene::MaterialHit;
    using Stage   = ShaderProductStage;

    std::string HitKey(const HitRow& row, RayKind kind, bool textures, Stage stage)
    {
        const bool custom = row.Program && !row.Program->RaySurfaceSource.empty();
        const auto flags  = uint32_t(kind) | uint32_t(textures) << 4 | uint32_t(row.Standard) << 5 |
                            uint32_t(row.NonCaster && kind == RayKind::Path) << 6 |
                            uint32_t(kind != RayKind::Path && row.Dither != 0) << 7;
        return ShaderSourceKey(ShaderOperation::Ray,
                               custom ? row.Program->RaySurfaceSource : "",
                               std::to_string(uint32_t(stage)),
                               {},
                               flags);
    }

#ifndef KANS_COOKED_PLAYER
    void HitStages(const HitRow& row, RayKind kind, bool textures, const RayStageVisitor& visit)
    {
        const bool path       = kind == RayKind::Path;
        const bool surfaceRay = path || kind == RayKind::Reflection || kind == RayKind::Probe;
        const auto base       = MaterialHeader(path, kind == RayKind::Probe, textures);
        auto       compile    = [&](Stage stage, const std::string& source) {
            visit(stage, ExpandRayIncludes(source), HitKey(row, kind, textures, stage));
        };
        auto key = row.Program.get();
        const bool  custom = key && !key->RaySurfaceSource.empty();
        std::string header = base;
        if (!path && row.Dither)
            header += "#define DITHER_ALPHA\n";
        if (textures && !path)
            header.insert(header.find("#define KANS_PIPELINE"), "#define KANS_RAY_ALPHA\n");
        std::string code = header + HitInput;
        if (custom)
        {
            code += "#define KANS_CUSTOM_SURFACE\n";
            if (textures)
                code += "#define KANS_SPRITE_TEXTURES\n";
            auto body = key->RaySurfaceSource;
            // A material's std140 block follows the 16-byte record prefix.
            // Preserve its field offsets and instance name (including Toon).
            // Texture rows follow the material binding order, including gaps in
            // descriptor binding numbers. Resolve names once, at library creation.
            std::map<unsigned, std::string> samplers;
            while (true)
            {
                const auto sampler = body.find("uniform sampler2D ");
                if (sampler == std::string::npos)
                    break;
                const auto start = body.rfind("layout", sampler);
                const auto slot  = body.find("binding", start);
                const auto end   = body.find(';', sampler);
                const auto first = body.find_first_not_of(" \t", sampler + 18);
                auto       name  = body.substr(first, body.find_first_of(" ;\t", first) - first);
                samplers.emplace(std::stoul(body.substr(body.find('=', slot) + 1)), name);
                body.erase(start, end - start + 1);
            }
            std::string index   = "materialIndex";
            auto        uniform = body.find("uniform ");
            if (uniform != std::string::npos && body.find('{', uniform) < body.find(';', uniform))
            {
                auto start    = body.rfind("layout", uniform);
                auto brace    = body.find('{', uniform);
                auto instance = body.find_first_not_of(" \t\r\n", body.find('}', brace) + 1);
                index         = body[instance] == ';' ?
                                    "kansHeader.x" :
                                    body.substr(instance, body.find_first_of(" ;\t\r\n", instance) - instance) +
                                        ".kansHeader.x";
                body.replace(start,
                             brace - start + 1,
                             "layout(shaderRecordEXT,std140) buffer MaterialRecord { uvec4 kansHeader;");
                ReplaceRayText(code,
                               "layout(shaderRecordEXT,std430) buffer Record { uint materialIndex; uint dither; };",
                               "#define dither " + index.substr(0, index.size() - 1) + "y");
            }
            if (!samplers.empty())
            {
                if (!textures || samplers.size() > 11)
                    throw std::runtime_error("Material hit samplers exceed the available texture row");
                unsigned slot = 0;
                for (const auto& [binding, name] : samplers)
                {
                    const auto group = slot < 4 ? "Textures" : slot < 8 ? "EmissiveTexture" : "SurfaceTextures";
                    code += "\n#undef " + name + "\n#define " + name +
                            " kans_MaterialTextures[nonuniformEXT(kans_Materials[" + index + "]." + group + "[" +
                            std::to_string(slot % 4) + "])]\n";
                    ++slot;
                }
            }
            code += "\n#extension GL_GOOGLE_cpp_style_line_directive : enable\n" + body;
        }
        else if (row.Standard && textures && path)
        {
            std::string surface =
#include "PathSurface.inl"
                ;
            ReplaceRayText(surface, "#version 460", "");
            ReplaceRayText(surface, "layout(local_size_x=8,local_size_y=8) in;", "");
            code += "#define MATERIALS\n#define PATH_STANDARD\n" + surface;
        }
        else if (row.Standard && textures && surfaceRay)
        {
            // Standard's reflection override matches the shared GI hit-lighting
            // contract. Avoid fetching lobes the current lighting does not consume.
            code += R"(
#define KANS_EVALUATE SurfaceRayTraced
KansSurface SurfaceRayTraced(KansSurfaceInput i) {
    KansSurface s=KansDefaultSurface(i);
    KansGeometry g=sections[records[i.InstanceIndex].z+gl_GeometryIndexEXT];
    KansStandardMaterial row=kans_Materials[materialIndex];
    vec2 st=KansStandardUV(i.UV0,row.Parameters.UVTiling,row.Parameters.UVOffset);
    vec3 tint=g.spriteRepeat.z!=0.?g.spriteColor.rgb:KansStandardTint(i.VertexColor,row.Parameters.VertexColorStrength).rgb;
    s.BaseColor=row.Parameters.BaseColor.rgb*tint*textureLod(kans_MaterialTextures[nonuniformEXT(row.Textures.x)],st,0.).rgb;
    if(g.spriteRepeat.z==2.) {
        s.Emission=s.BaseColor;
        s.BaseColor=vec3(0);
        s.F0=vec3(0);
        return s;
    }
    s.Emission=row.Parameters.EmissiveColor*row.Parameters.EmissiveIntensity;
    if(g.emissionTexture!=0xffffffffu)
        s.Emission*=textureLod(kans_MaterialTextures[nonuniformEXT(g.emissionTexture)],st,0.).rgb;
    if(row.Parameters.TransmissionEnabled>=.5) {
        s.Transmission=row.Parameters.TransmissionColor*row.Parameters.TransmissionStrength*
        textureLod(kans_MaterialTextures[nonuniformEXT(row.SurfaceTextures.w)],st,0.).rgb;
    }
    return s;
}
)";
        }
        compile(Stage::ClosestHit,
                surfaceRay ?
                    code + HitMain :
                    std::string(RayHeader) + "layout(location=0) rayPayloadInEXT float t; void main(){t=gl_HitTEXT;}");
        if (path && row.NonCaster)
            compile(Stage::AnyHit,
                    code + (row.Standard ? "#define STANDARD_ALPHA\n" : "") + "#define ANY_HIT\n#define NON_CASTER\n" +
                        HitMain);
        else if (custom || textures)
            compile(Stage::AnyHit,
                    (custom ? code : header + HitInput + "#define FAST_ALPHA\n") + "#define ANY_HIT\n" + HitMain);
    }

#endif
    RH::RayTracingHitGroup CompileMaterialHit(RH::Device* device, const HitRow& row, RayKind kind, bool textures)
    {
        RH::RayTracingHitGroup hit;
        if (auto library = GetShaderLibrary())
        {
            const auto load = [&](Stage stage) {
                return device->CreateShader(LookupShader(*library,
                                                         HitKey(row, kind, textures, stage),
                                                         row.Program  ? row.Program->DebugName :
                                                         row.Standard ? "Standard" :
                                                                        "proxy",
                                                         "ray hit"));
            };
            hit.ClosestHit = load(Stage::ClosestHit);
            if ((kind == RayKind::Path && row.NonCaster) || textures ||
                (row.Program && !row.Program->RaySurfaceSource.empty()))
                hit.AnyHit = load(Stage::AnyHit);
            return hit;
        }
#ifdef KANS_COOKED_PLAYER
        throw std::logic_error("A shader library is required");
#else
        HitStages(row, kind, textures, [&](Stage stage, const std::string& source, const std::string&) {
            auto& target = stage == Stage::ClosestHit ? hit.ClosestHit : hit.AnyHit;
            target       = device->CreateShader(RH::CompileRayTracingShader(stage, source, "Material hit"));
        });
        return hit;
#endif
    }

#ifndef KANS_COOKED_PLAYER
    void TraceStages(RayKind kind, bool textures, bool reorder, std::string body, const RayStageVisitor& visit)
    {
        const bool path = kind == RayKind::Path, probe = kind == RayKind::Probe;
        const bool surfaceRay = path || probe || kind == RayKind::Reflection;
        const auto base       = MaterialHeader(path, probe, textures);
        const auto compile = [&](Stage stage, const std::string& text) { visit(stage, ExpandRayIncludes(text), {}); };

        ReplaceRayText(body, "#version 460", "");
        ReplaceRayText(body, "#include <Kans3D/RayQuery.glsl>", "");
        ReplaceRayText(body, "layout(local_size_x=8,local_size_y=8) in;", "");
        ReplaceRayText(body, "gl_GlobalInvocationID", "gl_LaunchIDEXT");
        auto header = base;
        if ((path && body.find("#define PATH_SUBSURFACE") != std::string::npos) ||
            body.find("#define WALL_QUERY") != std::string::npos)
            header.insert(header.find("#extension"), "#extension GL_EXT_ray_query : require\n");
        if ((path || probe) && reorder)
            header.insert(header.find("#extension"),
                          "#extension GL_NV_shader_invocation_reorder : require\n#define REORDER_RAYS\n");
        if (surfaceRay)
            header += "#define KANS_HIT_LIGHTING\n";
        compile(Stage::RayGeneration, header + RayCalls + body);
        compile(Stage::Miss,
                std::string(RayHeader) + "layout(location=0) rayPayloadInEXT float t; void main(){t=-1.;}");
        if (surfaceRay)

            compile(Stage::Miss,
                    base + "layout(location=1) rayPayloadInEXT HitPayload h; void main(){" +
                        (probe ? "h.distanceFace=0.;" :
                         path  ? "h.value.a.z=floatBitsToUint(1e30);" :
                                 "h.t=-1.;") +
                        "}");
    }
#endif
} // namespace

uint32_t RayPayloadSize(RayTracingScene::TraceKind kind)
{
    return kind == RayKind::Path ? 80 : kind == RayKind::Probe ? 32 : kind == RayKind::Reflection ? 76 : 4;
}

static RaySources TraceProgram(RayKind kind, bool textures, bool reorder, uint32_t flags)
{
    RaySources row {kind, textures, reorder && (kind == RayKind::Path || kind == RayKind::Probe), flags};
#ifdef KANS_COOKED_PLAYER
    static const std::map<uint32_t, std::vector<RaySources::Module>> stages {
#include "RayIndex.inc"
    };
    row.Modules = stages.at(RaySelection(row));
#else
    std::string body;
    switch (kind)
    {
        case RayKind::Shadow:
            body = std::string(flags ? "#define WALL_QUERY\n" : "") + RayShadowShaders::Common + RayShadowShaders::Trace;
            break;
        case RayKind::AO:
            body = std::string(flags ? "#define BENT\n" : "") + RayAOShaders::Common + RayAOShaders::Pass[0];
            break;
        case RayKind::Reflection: body = ReflectionShader(flags != 0); break;
        case RayKind::Probe: body = ProbeShader(flags & 1, flags & 2); break;
        case RayKind::Path: body = PathShader(flags & 1, flags & 2, textures); break;
    }
    TraceStages(kind, textures, row.Reorder, std::move(body), row.Append());
    for (auto& module : row.Modules)
        module.Key = ShaderSourceKey(ShaderOperation::Ray, module.Source, {}, {}, uint32_t(module.Stage));
#endif
    return row;
}

#ifndef KANS_COOKED_PLAYER
void VisitRayHits(const std::shared_ptr<const ShaderData>& material, const RayVisitor& visit)
{
    for (auto kind : {RayKind::Shadow, RayKind::AO, RayKind::Reflection, RayKind::Probe, RayKind::Path})
        for (bool textures : {false, true})
            for (bool standard : {false, true})
                for (bool dither : {false, true})
                    for (bool nonCaster : {false, true})
                    {
                        // Standard and authored rows require a material table. Path rays use stochastic alpha.
                        if ((!textures && (standard || (material && material->RaySurfaceSource.find(
                                                                        "uniform sampler2D ") != std::string::npos))) ||
                            (material && standard) || (nonCaster && kind != RayKind::Path) ||
                            (dither && kind == RayKind::Path))
                            continue;
                        RaySources row {kind, textures, false};
                        HitStages(
                            {material, 0, standard, nonCaster, uint32_t(dither), {}}, kind, textures, row.Append());
                        visit(row);
                    }
}

void VisitRayPrograms(const RayVisitor& visit)
{
    for (auto kind : {RayKind::Shadow, RayKind::AO, RayKind::Reflection, RayKind::Probe, RayKind::Path})
    {
        const bool extended = kind == RayKind::Probe || kind == RayKind::Path;
        for (bool textures : {false, true})
            for (uint32_t flags = 0; flags < (extended ? 4u : 2u); ++flags)
            {
                visit(TraceProgram(kind, textures, false, flags));
                if (extended)
                    visit(TraceProgram(kind, textures, true, flags));
            }
    }
}
#endif

// Editor and scene preparation run on the owning thread. Jobs only write
// shader handles to their assigned slots and publish completion via Pending.
static thread_local std::vector<std::weak_ptr<RayMaterialPrewarm>> LoadedMaterials;

static RayMaterialPrewarm::Key WarmKey(const RayTracingScene::MaterialHit& row, RayTracingScene::TraceKind kind)
{
    return {row.Standard ? std::string() : row.Program->RaySurfaceSource, row.Dither,
            unsigned(kind == RayTracingScene::TraceKind::AO ? RayTracingScene::TraceKind::Shadow : kind)};
}

// Precompile stage binaries before view-specific descriptor layouts exist.
// Runtime library creation consumes the identical source and shader cache key.
void RayTracingScene::Prewarm(RH::Device& device, const std::vector<MaterialHit>& materials,
                              const std::shared_ptr<RayMaterialPrewarm>& warm)
{
    if (warm->Groups.empty() && (!materials.empty() || !warm->Programs.empty()))
    {
        LoadedMaterials.erase(std::remove_if(LoadedMaterials.begin(), LoadedMaterials.end(),
                                             [](auto& entry) { return entry.expired(); }), LoadedMaterials.end());
        LoadedMaterials.push_back(warm);
    }
    // Cooked hit groups are already part of the prepared trace. Editor prewarming
    // also asks for debug views which are deliberately absent from games.
    if (GetShaderLibrary())
        return;
    // Map nodes are stable. Each job writes its own node and publication is
    // gated on the atomic count, including when the disk cache is disabled.
    for (const auto& row : materials)
        for (auto kind : {TraceKind::Shadow, TraceKind::Probe, TraceKind::Reflection, TraceKind::Path})
        {
            auto [it, added] = warm->Groups.try_emplace(WarmKey(row, kind));
            if (!added) continue;
            auto* duration = &warm->StageMilliseconds[it->first];
            ++warm->Pending;
            device.QueueRayCompilation([warm, row, kind, duration, slot = &it->second, owner = &device] {
                const auto start = std::chrono::steady_clock::now();
                try
                {
                    *slot = CompileMaterialHit(owner, row, kind, true);
                }
                catch (const std::exception& error)
                {
                    if (Log::GetCoreLogger()) CORE_ERROR("Ray material prewarm failed: {}", error.what());
                }
                *duration = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                --warm->Pending;
            });
        }
}

struct RayTracingScene::TraceCache
{
    RH::RayTracingPipelineDesc                             Desc;
    std::map<std::tuple<const ShaderData*, bool, uint32_t>, uint32_t> Groups;
    std::vector<std::shared_ptr<const ShaderData>>         Owners;
    std::vector<MaterialHit>                               Rows;
    TraceState                                             State;
    using Key = std::tuple<const ShaderData*, bool, uint32_t>;
    static Key Identity(const MaterialHit& row, bool path)
    {
        return {row.Standard ? nullptr : row.Program.get(), row.Standard,
                row.Dither | (path && row.NonCaster ? 4u : 0u)};
    }
    std::map<Key, std::string> Failed;
    std::shared_future<std::shared_ptr<TraceCache>> Pending;
    std::vector<MaterialHit> Building;
    RH::ShaderBindingTableDesc Records;
    static inline thread_local std::vector<std::weak_ptr<TraceCache>> Active;
    CompilationStatistics Stats;
    bool Path = false, Retiring = false;
    uint64_t Prepared = 0;
};

// Only frames that actually traced with a fallback need a snapshot. Keep
// instance identity out of MaterialHit equality (the SBT can still be reused).
struct PendingRayMaterials
{
    using Key = std::tuple<uint64_t, uint64_t, AssetID, uint32_t>;
    static Key Identity(const RayTracingScene::MaterialHit& row)
    {
        return {row.Entity, row.Root, row.Material, row.Section};
    }
    static bool Used(const RayTracingScene::MaterialHit& row, RayTracingScene::TraceKind kind)
    {
        using Kind = RayTracingScene::TraceKind;
        // Opaque visibility rays skip both closest-hit and any-hit.
        if (kind == Kind::Shadow) return row.Caster && row.TestsOpacity;
        if (kind == Kind::AO) return row.TestsOpacity;
        return true;
    }
    enum : unsigned { Texture = 1, Group = 2 };
    std::weak_ptr<RH::ComputePipeline> Layout;
    std::map<Key, unsigned> Missing;
};

RayTracingScene::Pending RayTracingScene::ProvisionalMaterials(const RH::Handle<RH::ComputePipeline>& pipeline,
                                                               TraceKind kind, const TraceState& state) const
{
    if (!state.Provisional && m_MaterialHash)
        return {};
    auto pending = std::make_shared<PendingRayMaterials>();
    pending->Layout = pipeline;
    const auto& cache = *m_TraceCache.at(pipeline);
    for (const auto& row : m_Hits)
    {
        if (!PendingRayMaterials::Used(row, kind))
            continue;
        unsigned flags = row.MissingTexture ? PendingRayMaterials::Texture : 0u;
        if (state.Provisional && (row.Standard || (row.Program && !row.Program->RaySurfaceSource.empty())) &&
            !cache.Groups.count(TraceCache::Identity(row, false)))
            flags |= PendingRayMaterials::Group;
        if (flags)
            pending->Missing.emplace(PendingRayMaterials::Identity(row), flags);
    }
    return pending->Missing.empty() ? Pending {} : pending;
}

bool RayTracingScene::MaterialsPublished(Pending& history, TraceKind kind)
{
    if (!history)
        return false;
    auto previous = std::exchange(history, {});
    auto layout = previous->Layout.lock();
    const TraceCache* cache = nullptr;
    if (layout && m_TraceCache.count(layout) && (layout->GetDesc().GroupLayouts.size() > 1) == bool(m_Materials))
    {
        // The ray generation shader already exists for this layout.
        Trace(layout, kind, {});
        cache = m_TraceCache.at(layout).get();
    }
    for (const auto& row : m_Hits)
    {
        if (!PendingRayMaterials::Used(row, kind))
            continue;
        auto it = previous->Missing.find(PendingRayMaterials::Identity(row));
        if (it == previous->Missing.end())
            continue;
        if (((it->second & PendingRayMaterials::Texture) && !row.MissingTexture) ||
            ((it->second & PendingRayMaterials::Group) && cache && cache->Groups.count(TraceCache::Identity(row, false))))
            return true;
    }
    return false;
}

RayTracingScene::TraceState RayTracingScene::Trace(const RH::Handle<RH::ComputePipeline>& compute,
                                                   TraceKind                              kind,
                                                   std::optional<uint32_t> flags)
{
    auto& cache = m_TraceCache[compute];
    if (!cache)
    {
        cache = std::make_shared<TraceCache>();
        cache->Path = kind == TraceKind::Path;
        auto& active = TraceCache::Active;
        active.erase(std::remove_if(active.begin(), active.end(), [](auto& w){ return w.expired(); }), active.end());
        active.push_back(cache);
    }
    auto& c = *cache;
    c.Retiring = false;
    // A history consumer can prepare the table before recording its temporal
    // passes. Use exactly that publication for the subsequent dispatch.
    if (c.Prepared == m_Preparation && !m_RequireRayMaterials)
        return c.State;
    if (!flags) c.Prepared = m_Preparation;
    bool published = false;
    auto poll = [&](std::chrono::milliseconds timeout) {
        if (timeout.count()) ++m_CompileWaits;
        return c.Pending.wait_for(timeout) == std::future_status::ready;
    };
    if (m_RequireRayMaterials && c.Pending.valid() && !poll(std::chrono::seconds(30)))
        throw std::runtime_error("Timed out compiling ray materials for file output");
    if (c.Pending.valid() && poll(std::chrono::milliseconds(0)))
    {
        try
        {
            auto built = c.Pending.get();
            m_CompileStats.Count += built->Stats.Count;
            m_CompileStats.TotalMs += built->Stats.TotalMs;
            m_CompileStats.LongestMs = std::max(m_CompileStats.LongestMs, built->Stats.LongestMs);
            c.Failed.merge(built->Failed);
            c.Desc = std::move(built->Desc);
            c.Groups = std::move(built->Groups);
            c.Owners = std::move(built->Owners);
            c.State.Pipeline = std::move(built->State.Pipeline);
            published = true;
        }
        catch (const std::exception& error)
        {
            for (const auto& row : c.Building)
            {
                c.Failed[TraceCache::Identity(row, c.Path)] = error.what();
                c.Owners.push_back(row.Program);
            }
            if (Log::GetCoreLogger()) CORE_ERROR("Ray material compilation failed: {}", error.what());
        }
        c.Pending = {};
        c.Building.clear();
    }
    if (c.State.Table && c.Rows == m_Hits && !(m_RequireRayMaterials && !c.Failed.empty()))
    {
        if (published)
        {
            for (size_t i = 0; i < c.Rows.size(); ++i)
            {
                auto group = c.Groups.find(TraceCache::Identity(c.Rows[i], c.Path));
                auto& slot = c.Records.Hit[i].Group;
                if (group != c.Groups.end() && slot != group->second)
                {
                    slot = group->second;
                    ++m_RowUpdates;
                }
            }
            c.State.Provisional = false;
            c.State.Table = RH::RelinkShaderTable(c.State.Table, c.State.Pipeline, c.Records);
        }
        if (!published || std::none_of(c.Rows.begin(), c.Rows.end(), [&](const auto& row) {
                return (row.Standard || (row.Program && !row.Program->RaySurfaceSource.empty())) &&
                       !c.Groups.count(TraceCache::Identity(row, c.Path));
            }))
            return c.State;
    }
    auto&      d          = c.Desc;
    const bool path = kind == TraceKind::Path;
    const bool surfaceRay = path || kind == TraceKind::Probe || kind == TraceKind::Reflection;
    const bool textures   = compute->GetDesc().GroupLayouts.size() > 1;
    using Stage = ShaderProductStage;
    if (!d.RayGeneration)
    {
        d.DebugName         = compute->GetDesc().DebugName;
        d.GroupLayouts      = compute->GetDesc().GroupLayouts;
        d.PushConstantBytes = compute->GetDesc().PushConstantBytes;
        d.PayloadBytes      = RayPayloadSize(kind);
        // The raygen differs across views. Reuse compatible material libraries
        // including the base-colour groups when replacing a view or GI atlas.
        if (!GetShaderLibrary() && m_Device->GetRayTracingCapabilities().PipelineLibrary)
            for (auto& [pass, other] : m_TraceCache)
                if (other.get() != &c && other->Desc.PayloadBytes == d.PayloadBytes &&
                    other->Desc.PushConstantBytes == d.PushConstantBytes &&
                    other->Desc.GroupLayouts == d.GroupLayouts && other->Groups.size() > c.Groups.size())
                {
                    c.Groups = other->Groups;
                    c.Owners = other->Owners;
                    d.Libraries = other->Desc.Libraries;
                }
        const auto program = TraceProgram(kind, textures, m_Device->GetRayTracingCapabilities().InvocationReorderNV, flags.value());
        const auto library = GetShaderLibrary();
        for (const auto& module : program.Modules)
        {
            const auto& label = compute->GetDesc().DebugName;
            RH::Handle<RH::Shader> shader;
            if (library)
                shader = m_Device->CreateShader(LookupShader(*library, module.Key, label, "ray tracing"));
            else
#ifdef KANS_COOKED_PLAYER
                throw std::logic_error("A shader library is required");
#else
                shader = m_Device->CreateShader(RH::CompileRayTracingShader(module.Stage, module.Source, label));
#endif
            if (module.Stage == Stage::RayGeneration)
                d.RayGeneration = shader;
            else
                d.Miss.push_back(shader);
        }
        if (library)
        {
            auto trace = library->PreparedTrace(d);
            if (!trace)
                trace = RH::ResolvePlayerTrace(*m_Device, d);
            if (trace)
                d = trace->GetDesc();
        }
    }
    auto prepared = m_Prepared && !m_Prepared->Pending.load() ? m_Prepared : nullptr;
    auto add      = [device = m_Device.get(), path, textures, prepared, kind](TraceCache& c, const MaterialHit& row) {
        auto& d = c.Desc;
        auto identity = TraceCache::Identity(row, path);
        if (!c.Groups.count(identity))
        {
            RH::RayTracingHitGroup hit;
            if (prepared && textures && (row.Standard || row.Program) && !(path && row.NonCaster))
            {
                auto material = prepared->Groups.find(WarmKey(row, kind));
                if (material != prepared->Groups.end())
                    hit = material->second;
            }
            if (!hit.ClosestHit)
                hit = CompileMaterialHit(device, row, kind, textures);
            if (GetShaderLibrary())
                if (const auto group = PreparedHitIndex(d, hit))
                {
                    c.Owners.push_back(row.Program);
                    c.Groups.emplace(identity, *group);
                    return;
                }
            const auto group = uint32_t(1 + d.Miss.size() + d.HitGroups.size() + d.Libraries.size());
            if (device->GetRayTracingCapabilities().PipelineLibrary)
            {
                RH::RayTracingPipelineDesc lib;
                lib.Library           = true;
                lib.GroupLayouts      = d.GroupLayouts;
                lib.PushConstantBytes = d.PushConstantBytes;
                lib.PayloadBytes      = d.PayloadBytes;
                lib.HitGroups.push_back(hit);
                d.Libraries.push_back(device->CreateRayTracingPipeline(lib));
            }
            else
                d.HitGroups.push_back(hit);
            c.Owners.push_back(row.Program);
            c.Groups.emplace(identity, group);
        }
    };
    RH::ShaderBindingTableDesc table;
    for (uint32_t i = 0; i < d.Miss.size(); ++i)
        table.Miss.push_back({1 + i});
    bool link = !c.State.Pipeline;
    // Bootstrap both proxy variants together so adding a dithered material
    // or non-caster never forces synchronous relinking later in the scene.
    if (link)
    {
        add(c, {nullptr, 0, false, false, 0, {}});
        if (path || textures)
            add(c, {nullptr, 0, false, path, path ? 0u : 1u, {}});
    }
    std::vector<MaterialHit> missing;
    for (const auto& row : m_Hits)
    {
        auto key = row.Program.get();
        auto identity = TraceCache::Identity(row, path);
        if ((m_RequireRayMaterials || GetShaderLibrary()) && !c.Groups.count(identity) &&
            (row.Standard || (key && !key->RaySurfaceSource.empty())))
        {
            // Offline renders must resolve the actual hit group before recording
            // any dispatch, including the first frame of a sequence.
            add(c, row);
            link = true;
        }
        auto found = c.Groups.find(identity);
        if (found == c.Groups.end())
        {
            if (key && !key->HasSurface)
            {
                // Debug names can be empty or shared. Deduplicate across passes
                // by loaded program without keeping unloaded shader data alive.
                using Program = std::weak_ptr<const ShaderData>;
                static std::mutex guard;
                static std::set<Program, std::owner_less<Program>> warned;
                std::lock_guard lock(guard);
                for (auto it = warned.begin(); it != warned.end();)
                    it = it->expired() ? warned.erase(it) : std::next(it);
                if (warned.emplace(row.Program).second)
                {
                    ++m_ProxyWarnings;
                    if (Log::GetCoreLogger())
                        CORE_WARN("Ray tracing: Base-colour proxy for {}", key->DebugName);
                }
            }
            // One base-colour group per opacity variant. Retain inline material
            // bytes so publishing a library changes only the group selection.
            MaterialHit proxy {nullptr, 0, false, row.NonCaster, !path && textures ? uint32_t(row.Dither != 0) : 0u, {}};
            found = c.Groups.find(TraceCache::Identity(proxy, path));
            if ((row.Standard || (key && !key->RaySurfaceSource.empty())) && !c.Failed.count(identity))
            {
                if (std::none_of(missing.begin(), missing.end(), [&](auto& item) {
                        return TraceCache::Identity(item, path) == identity;
                    }))
                    missing.push_back(row);
            }
        }
        RH::ShaderRecord record {found->second};
        // Standard visibility reads the alpha row from the existing geometry
        // table. No inline data is needed, so the common case fits a single handle.
        if (!surfaceRay && (!key || key->RaySurfaceSource.empty()))
        {
            table.Hit.push_back(std::move(record));
            continue;
        }
        uint32_t         data[] = {row.Index, row.Dither};
        record.Data.resize(row.Parameters.empty() ? sizeof(data) : 16 + row.Parameters.size());
        if (!row.Parameters.empty())
            std::memcpy(record.Data.data() + 16, row.Parameters.data(), row.Parameters.size());
        std::memcpy(record.Data.data(), data, sizeof(data));
        table.Hit.push_back(std::move(record));
    }
    if (link)
        c.State.Pipeline = m_Device->CreateRayTracingPipeline(d);
    c.State.Table = m_Device->CreateShaderBindingTable(c.State.Pipeline, table);
    ++m_TableBuilds;
    c.Records = std::move(table);
    c.State.Provisional = !missing.empty();
    if (!missing.empty() && !c.Pending.valid())
    {
        auto next = std::make_shared<TraceCache>();
        next->Path = path;
        next->Desc = d;
        next->Groups = c.Groups;
        next->Owners = c.Owners;
        c.Building = missing;
        auto job = std::make_shared<std::packaged_task<std::shared_ptr<TraceCache>()>>(
            [next, add, missing = std::move(missing), device = m_Device.get()] {
                for (const auto& row : missing)
                {
                    auto start = std::chrono::steady_clock::now();
                    try
                    {
                        add(*next, row);
                    }
                    catch (const std::exception& error)
                    {
                        next->Failed.emplace(TraceCache::Identity(row, next->Path), error.what());
                        next->Owners.push_back(row.Program);
                        if (Log::GetCoreLogger()) CORE_ERROR("Ray material compilation failed: {}", error.what());
                        continue;
                    }
                    auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                    ++next->Stats.Count;
                    next->Stats.TotalMs += ms;
                    next->Stats.LongestMs = std::max(next->Stats.LongestMs, ms);
                }
                next->State.Pipeline = device->CreateRayTracingPipeline(next->Desc);
                return next;
            });
        c.Pending = job->get_future().share();
        m_Device->QueueRayCompilation([job] { (*job)(); });
    }
    c.Rows = m_Hits;
    return c.State;
}

bool RayTracingScene::Compiling() const
{
    for (auto& [pass, cache] : m_TraceCache)
        if (cache->Pending.valid())
            return true;
    return false;
}

std::string RayTracingScene::HitStatus(const ShaderData& shader)
{
    if (!shader.RayTracingWarning.empty())
        return "Error: " + shader.RayTracingWarning;
    if (!shader.HasSurface)
        return "Proxy (legacy)";
    bool ready = false;
    for (auto& weak : TraceCache::Active)
        if (auto cache = weak.lock())
            for (auto& row : cache->Rows)
            {
                if (!row.Program || !row.Program->HasSurface || (!row.Standard && row.Program->RaySurfaceSource.empty()) ||
                    row.Program->RaySurfaceSource != shader.RaySurfaceSource)
                    continue;
                auto key = TraceCache::Identity(row, cache->Path);
                if (auto failure = cache->Failed.find(key); failure != cache->Failed.end())
                    return "Error: " + failure->second;
                if (!cache->Groups.count(key))
                {
                    // A hidden pass may not trace again to publish its completed table.
                    if (!cache->Pending.valid() ||
                        cache->Pending.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
                        return "Compiling";
                    try
                    {
                        const auto& built = cache->Pending.get();
                        if (auto failure = built->Failed.find(key); failure != built->Failed.end())
                            return "Error: " + failure->second;
                        if (!built->Groups.count(key))
                            return "Compiling";
                    }
                    catch (const std::exception& error)
                    {
                        return "Error: " + std::string(error.what());
                    }
                }
                ready = true;
            }
    if (ready) return "Ready";
    for (auto& weak : LoadedMaterials)
        if (auto warm = weak.lock())
            for (const auto& [key, group] : warm->Groups)
                if (std::get<0>(key) == shader.RaySurfaceSource)
                {
                    if (warm->Pending.load()) return "Compiling";
                    if (!group.ClosestHit) return "Error: hit shader preparation failed";
                    ready = true;
                }
    return ready ? "Ready" : "Not loaded";
}

std::string RayTracingScene::HitSummary()
{
    std::set<const ShaderData*> seen;
    unsigned pending = 0, proxy = 0, errors = 0;
    std::set<AssetID> loaded;
    std::set<std::string> sources;
    for (auto& weak : LoadedMaterials)
        if (auto warm = weak.lock())
            for (const auto& [id, program] : warm->Programs)
                if (loaded.insert(id).second)
                {
                    const auto& shader = program ? *program : GetStandardShader();
                    sources.insert(shader.RaySurfaceSource);
                    auto state = HitStatus(shader);
                    pending += state == "Compiling";
                    proxy += state == "Proxy (legacy)";
                    errors += state.find("Error") == 0;
                }
    for (auto& weak : TraceCache::Active)
        if (auto cache = weak.lock())
            for (auto& row : cache->Rows)
                if (row.Program && !sources.count(row.Program->RaySurfaceSource) && seen.insert(row.Program.get()).second)
                {
                    auto state = HitStatus(*row.Program);
                    pending += state == "Compiling";
                    proxy += state == "Proxy (legacy)";
                    errors += state.find("Error") == 0;
                }
    return std::to_string(pending) + " compiling, " + std::to_string(proxy) +
           " proxy, " + std::to_string(errors) + " errors";
}
