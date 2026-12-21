#include "../Lighting/DynamicGIShaders.h"
#include "../Lighting/HitLights.h"
#include "RayTracingScene.h"

namespace Kans
{
    struct ReflectionStorage
    {
        explicit ReflectionStorage(unsigned slots) : Ring(slots) {}
        using Buffer = RenderHardware::Handle<RenderHardware::Buffer>;
        struct Slot
        {
            Buffer Params, Lights, Counts, Read, Screen, Resolve;
        };
        std::vector<Slot>                                       Ring;
        std::deque<Buffer>                                      Pending;
        RenderHardware::Handle<RenderHardware::ComputePipeline> Pipeline[2];
    };

    static ReflectionStorage::Buffer
    ReflectionUniform(RenderHardware::Device& device, TemporalState& state, bool resolve, size_t bytes)
    {
        using namespace RenderHardware;
        auto storage = state.RayReflections;
        auto desc    = BufferDesc {bytes, BufferUsage::Uniform, MemoryUsage::Upload};
        if (!storage)
            return device.CreateBuffer(desc);
        auto  member = resolve ? &ReflectionStorage::Slot::Resolve : &ReflectionStorage::Slot::Screen;
        auto& ring   = storage->Ring;
        auto& buffer = ring[(state.ReflectionFrame - 1) % ring.size()].*member;
        if (!buffer)
            for (auto& slot : ring)
                slot.*member = device.CreateBuffer(desc);
        return buffer;
    }

    static std::string ReflectionShader(bool materials, bool cubeArrays)
    {
        std::string source = "#version 460\n#define KANS_RAY_GEOMETRY\n";
        if (cubeArrays)
            source += "#define REFLECTION_PROBES\n";
        if (materials)
            source += "#define KANS_RAY_ALPHA\n";
        source += R"(
#include <Kans3D/RayQuery.glsl>
#define KANS_REFLECTION
#define KANS3D_ENGINE_GLSL
layout(local_size_x=8,local_size_y=8) in;
layout(set=0,binding=1,std140) uniform ReflectionParams {
    mat4 projection,inverseProjection,view,inverseView;
    vec4 shape,EnvironmentInfo,sunDir,sunPower;
    ivec4 counts;
} p;
layout(set=0,binding=5,std430) buffer Counters { uint receivers,screenHits,rayHits,misses,traced; };
layout(set=0,binding=6) uniform samplerCube u_IrradianceMap;
layout(set=0,binding=8) uniform samplerCube u_PrefilterMap;
layout(set=0,binding=9) uniform sampler2D HiZ;
layout(set=0,binding=10) uniform sampler2D Normal;
layout(set=0,binding=11) uniform sampler2D Surface;
layout(set=0,binding=12,rgba16f) uniform image2D Result;
layout(set=0,binding=13,rgba32f) uniform writeonly image2D Ray;
layout(set=0,binding=14,rgba16f) uniform writeonly image2D Source;
#define u_Frame p
#include <Kans3D/IrradianceVolumes.glsl>
#ifdef REFLECTION_PROBES
#include <Kans3D/ReflectionProbes.glsl>
#else
vec3 KansProbeSpecular(vec3 position, vec3 direction, float roughness) {
    vec2 cs=p.EnvironmentInfo.zw;
    vec3 rotated=vec3(cs.x*direction.x-cs.y*direction.z,direction.y,cs.y*direction.x+cs.x*direction.z);
    return textureLod(u_PrefilterMap,rotated,roughness*4.).rgb*p.EnvironmentInfo.y;
}
#endif
#undef u_Frame
const int job=0;
ivec4 limits=p.counts;
vec4 sun=p.sunDir, power=p.sunPower;
)";
        source += GIShaders::HitLighting;
        const auto& ssr    = SsrTraceShaderSource();
        auto        append = [&](const char* first, const char* last) {
            auto pos = ssr.find(first);
            source += ssr.substr(pos, ssr.find(last, pos) - pos);
        };
        // Receiver tangents subtract adjacent unprojected positions. Keep
        // their multiply-add order identical before taking the difference.
        source += R"(
vec3 unproject(vec2 uv,float z) {
    precise vec4 q=fma(p.inverseProjection[0],vec4(uv.x*2-1),
                   fma(p.inverseProjection[1],vec4(uv.y*2-1),
                   fma(p.inverseProjection[2],vec4(z),p.inverseProjection[3])));
    return q.xyz*(1./q.w);
}
)";
        append("vec3 normalAt(vec2", "// Velocity");
        append("float distribution(", "float ign(");
        // Keep contraction of the interleaved gradient noise identical across
        // compute and raygen. An ulp before fract can select another VNDF sample.
        source += R"(
float ign(vec2 pixel) {
    precise float phase=pixel.x*.06711056+pixel.y*.00583715;
    return fract(52.9829189*fract(phase));
}
)";
        source += R"(
// Use the nearer depth neighbour on each axis to avoid crossing silhouettes.
vec3 receiverTangent(vec2 uv,vec2 delta,vec3 origin) {
    vec3 a=unproject(uv+delta,textureLod(HiZ,uv+delta,0).r)-origin;
    vec3 b=origin-unproject(uv-delta,textureLod(HiZ,uv-delta,0).r);
    return abs(a.z)<abs(b.z)?a:b;
}
void main() {
    ivec2 id=ivec2(gl_GlobalInvocationID.xy), size=imageSize(Result);
    if(any(greaterThanEqual(id,size))) return;
    imageStore(Source,id,vec4(0));
    if(p.counts.z==0) {
        imageStore(Result,id,vec4(0));
        imageStore(Ray,id,vec4(0));
    }
    vec2 uv=(vec2(id)+.5)/vec2(size);
    // A half-resolution texel can lie on a full-resolution pixel boundary.
    // Reconstruct at the centre of the same texel as the nearest depth sample.
    vec2 extent=vec2(textureSize(Normal,0));
    uv=(floor(uv*extent)+.5)*(1./extent);
    vec4 packed=textureLod(Normal,uv,0);
    float depth=textureLod(HiZ,uv,0).r, roughness=packed.b;
    if((packed.a!=1 && packed.a!=3) || depth>=1 || roughness>p.shape.y || textureLod(Surface,uv,0).a<.5) return;
    vec3 origin=unproject(uv,depth), n=normalAt(uv);
    vec3 v=p.projection[3][3]==1?vec3(0,0,1):normalize(-origin);
    if(dot(n,v)<=0) return;
    atomicAdd(receivers,1);
    if(p.counts.z!=0 && imageLoad(Result,id).a>=1.) {
        atomicAdd(screenHits,1);
        imageStore(Source,id,vec4(0,1,0,1));
        return;
    }
    vec3 tangent=normalize(cross(abs(n.z)<.999?vec3(0,0,1):vec3(0,1,0),n));
    mat3 basis=mat3(tangent,cross(n,tangent),n);
    vec2 stepUV=1./extent;
    vec3 dx=receiverTangent(uv,vec2(stepUV.x,0),origin);
    vec3 dy=receiverTangent(uv,vec2(0,stepUV.y),origin);
    vec3 plane=cross(dx,dy);
    vec3 geometric=dot(plane,plane)>0 ? normalize(plane) : n;
    if(dot(geometric,v)<0) geometric=-geometric;
    precise vec3 start=origin+geometric*.002;
    // Fix the accumulation order across compute and raygen. Small origin
    // differences near the receiver can turn self-intersections into misses.
    precise vec3 world=fma(p.inverseView[0].xyz,vec3(start.x),
                       fma(p.inverseView[1].xyz,vec3(start.y),
                       fma(p.inverseView[2].xyz,vec3(start.z),p.inverseView[3].xyz)));
    vec3 sum=vec3(0);
    int hits=0;
    // Retain the existing raster fallback for rough IBL and equal intensities.
    float sharpness=1.-smoothstep(.045,.2,roughness);
    bool useSky=sharpness>0. && p.shape.w!=p.EnvironmentInfo.y;
    vec4 endpoint=vec4(0);
    for(int i=0;i<p.counts.x;++i) {
        float frame=mod(p.shape.x+17*i,64.);
        precise vec2 random=vec2(ign(vec2(id)+frame*vec2(5.588238,5.588238)),
                         ign(vec2(id.yx)+frame*vec2(13.371,7.173)+19));
        vec3 h=roughness==0?n:basis*vndf(transpose(basis)*v,roughness,random);
        vec3 direction=reflect(-v,h);
        if(dot(n,direction)<=0) direction=reflect(-v,n);
        precise vec3 d=mat3(p.inverseView)*direction;
        KansRayHit hit;
        // A perturbed shading normal can send even a valid VNDF sample through the receiver.
        bool found=dot(geometric,direction)>0 && KansClosestHit(scene,0x07u,world,.001,d,p.shape.z,0u,hit);
        if(i==0 || (found && hits==0)) {
            float pdf=roughness==0?1:distribution(max(dot(n,h),0),roughness)*smith(dot(n,v),roughness)/(4*dot(n,v));
            endpoint=vec4(start+direction*(found?hit.t:p.shape.z),pdf);
        }
        if(found) {
            sum+=shade(hit,world+d*hit.t,d);
            ++hits;
        } else if(useSky) {
            vec2 cs=p.EnvironmentInfo.zw;
            vec3 r=vec3(cs.x*d.x-cs.y*d.z,d.y,cs.y*d.x+cs.x*d.z);
            sum+=textureLod(u_PrefilterMap,r,roughness*4.).rgb*mix(p.EnvironmentInfo.y,p.shape.w,sharpness);
        }
    }
    atomicAdd(traced,uint(p.counts.x));
    if(hits>0) atomicAdd(rayHits,1); else atomicAdd(misses,1);
    imageStore(Source,id,hits>0?vec4(1,0,0,1):vec4(0,0,1,1));
    // Uncovered samples retain the receiver's ordinary probe/sky lookup via binding 38.
    if(useSky) hits=p.counts.x;
    imageStore(Result,id,vec4(sum/max(hits,1),float(hits)/p.counts.x));
    imageStore(Ray,id,endpoint);
})";
        return source;
    }

    void
    RenderFrame::TraceReflectionRays(RenderGraph& graph, GraphTexture normal, GraphTexture surface, glm::uvec2 size)
    {
        using namespace RenderHardware;
        auto                 device = GetDevice();
        auto&                state  = Output.GetTemporalState();
        auto                 cfg    = View.Environment.Reflections.Validated();
        RayTracingStatistics tracing;
        // Earlier consumers already queued the TLAS build and any pending BLAS compactions.
        if (!DynamicGI.Grids && !TraceShadows)
            RayTracingScene::Declare(graph, World, View, Output, device, tracing, true);
        auto  scene  = World.RayTracing;
        auto  lights = HitLights(View);
        auto  limit  = std::min(uint32_t(lights.size()), View.Environment.GlobalIllumination.Validated().MaxHitLights);
        auto& sun    = View.Scene.dirLight;
        float angle  = glm::radians(View.Environment.Rotation);
        auto  view   = View.Scene.sceneCamera.viewMatrix;
        struct Params
        {
            glm::mat4  Projection, InverseProjection, ViewMatrix, InverseView;
            glm::vec4  Shape, Environment, Sun, Power;
            glm::ivec4 Counts;
        } params {
            SceneProjection(),
            glm::inverse(SceneProjection()),
            view,
            glm::inverse(view),
            {(state.ReflectionFrame - 1) % 64, cfg.MaxRoughness, cfg.MaxRayDistance, View.Environment.SkyboxIntensity},
            {View.Environment.DiffuseIntensity, View.Environment.SpecularIntensity, std::cos(angle), std::sin(angle)},
            {glm::length(sun.Dirction) > 1e-6f ? glm::normalize(sun.Dirction) : glm::vec3(0), 0},
            {View.Scene.HasDirectionalLight ? LightRadiance(sun) * sun.DiffuseScale : glm::vec3(0), 0},
            {cfg.SamplesPerPixel, limit, cfg.ScreenSpaceFirst && View.Environment.ScreenSpaceReflections.Enabled, 0}};
        constexpr size_t bytes = 5 * sizeof(uint32_t);
        if (!state.RayReflections->Ring.front().Params)
        {
            for (auto& slot : state.RayReflections->Ring)
            {
                slot.Params = device->CreateBuffer({sizeof(params), BufferUsage::Uniform, MemoryUsage::Upload});
                slot.Lights = device->CreateBuffer({64 * sizeof(HitLight), BufferUsage::Storage, MemoryUsage::Upload});
                slot.Counts =
                    device->CreateBuffer({bytes, BufferUsage::Storage | BufferUsage::CopySource, MemoryUsage::Upload});
                slot.Read = device->CreateBuffer({bytes, BufferUsage::CopyDestination, MemoryUsage::Readback});
            }
        }
        auto& s = *state.RayReflections;
        while (!s.Pending.empty() && s.Pending.front()->IsReadbackReady())
        {
            auto data = s.Pending.front()->Read(0, bytes);
            uint32_t counters[5];
            std::memcpy(counters, data.data(), bytes);
            ReflectionStats = {counters[0], counters[1], counters[2], counters[3], counters[4]};
            s.Pending.pop_front();
        }
        auto     slot = s.Ring[(state.ReflectionFrame-1) % s.Ring.size()];
        uint32_t zero[5] {};
        slot.Counts->Write(0, zero, bytes);
        slot.Params->Write(0, &params, sizeof(params));
        if (limit)
            slot.Lights->Write(0, lights.data(), limit * sizeof(HitLight));
        auto& source = state.ReflectionSource;
        if (!source || source->GetDesc().Width != size.x || source->GetDesc().Height != size.y)
            source = device->CreateTexture(state.ReflectionRaw->GetDesc());
        auto                        maps    = GetMaterialEnvironment();
        auto                        sampler = Services.GetMaterialEnvironmentSampler();
        auto                        empty   = View.Assets->GetEmptyClusterLights();
        std::vector<BindGroupEntry> entries {{0},
                                             {1, slot.Params},
                                             {2, scene->m_Table},
                                             {3, scene->m_Sections},
                                             {4, scene->m_Normals},
                                             {5, slot.Counts},
                                             {6, {}, 0, 0, maps[0], sampler},
                                             {7, slot.Lights},
                                             {8, {}, 0, 0, maps[1], sampler},
                                             {9},
                                             {10},
                                             {11},
                                             {12, {}, 0, 0, state.ReflectionRaw},
                                             {13, {}, 0, 0, state.ReflectionRay},
                                             {14, {}, 0, 0, source},
                                             {41, View.ProbeList ? View.ProbeList : empty},
                                             {42, {}, 0, 0, View.ProbeAtlas ? View.ProbeAtlas : maps[1], sampler},
                                             {43, View.VolumeList ? View.VolumeList : empty}};
        entries[0].Structure    = scene->m_Top;
        const bool cubeArrays = device->SupportsCubeArrays();
        if (cubeArrays)
            entries[16].AsCubeArray = !View.ProbeAtlas;
        else
            entries.erase(entries.begin()+15, entries.begin()+17);
        for (uint32_t i = 0; i < 8; ++i)
            entries.push_back({44 + i,
                               {},
                               0,
                               0,
                               View.VolumeTextures[i] ? View.VolumeTextures[i] : View.Assets->GetEmptyVolume(),
                               sampler});
        const char*           name = "Ray traced reflections";
        BindGroupLayoutDesc   layout;
        std::vector<GraphUse> uses;
        auto                  add = [&](GraphUse use) {
            if (std::find(uses.begin(), uses.end(), use) == uses.end())
                uses.push_back(use);
        };
        for (auto& entry : entries)
        {
            auto k    = entry.Slot;
            auto type = BindingType::CombinedTextureSampler;
            if (k == 0)
                type = BindingType::AccelerationStructure;
            else if (k == 1)
                type = BindingType::UniformBuffer;
            else if (entry.BufferResource)
            {
                type = k == 5 ? BindingType::StorageBuffer : BindingType::ReadOnlyStorageBuffer;
                add({graph.ImportBuffer(name, entry.BufferResource),
                     k == 5 ? GraphAccess::StorageReadWrite : GraphAccess::StorageRead});
            }
            else if (k >= 12 && k <= 14)
            {
                type              = BindingType::StorageTexture;
                entry.Subresource = TextureSubresource {};
                add({graph.ImportTexture(name, entry.TextureResource),
                     k == 12 && params.Counts.z ? GraphAccess::StorageReadWrite : GraphAccess::StorageWrite});
            }
            else if (entry.TextureResource)
                add({graph.ImportTexture(name, entry.TextureResource), GraphAccess::SampledRead});
            layout.Entries.push_back({k, type});
        }
        std::array<GraphTexture, 3> inputs {HiZ, normal, surface};
        for (auto image : inputs)
            add({image, GraphAccess::SampledRead});
        auto& pipeline = s.Pipeline[bool(scene->m_Materials)];
        if (!pipeline)
        {
            auto& built = GetInternalComputeShaderData(name, ReflectionShader(bool(scene->m_Materials), cubeArrays));
            if (auto error = std::get_if<AssetError>(&built))
                throw std::runtime_error(error->Message);
            std::vector<Handle<BindGroupLayout>> layouts {device->CreateBindGroupLayout(layout)};
            if (scene->m_Materials)
                layouts.push_back(View.Assets->GetBindlessMaterialLayout());
            pipeline =
                device->CreateComputePipeline({device->CreateShader(std::get<ShaderData>(built)), layouts, 0, name});
        }
        auto rt = scene->Trace(
            pipeline, RayTracingScene::TraceKind::Reflection, [&] { return ReflectionShader(false, cubeArrays); });
        graph.AddPass(
            name, GraphPassKind::Compute, uses, [=, nearest = state.ReflectionSampler](RenderGraphContext& c) mutable {
                for (uint32_t i = 0; i < 3; ++i)
                    entries[9 + i] = {9 + i, {}, 0, 0, c.Texture(inputs[i]), nearest};
                if (rt.Pipeline)
                    c.Commands.BindRayTracingPipeline(rt.Pipeline);
                else
                    c.Commands.BindComputePipeline(pipeline);
                c.Commands.BindGroup(c.Device.CreateBindGroup({pipeline->GetDesc().GroupLayouts.front(), entries}));
                if (scene->m_Materials)
                {
                    c.Commands.BindGroup(scene->m_Materials);
                    for (auto& image : scene->m_Images)
                        c.Commands.UseBindlessTexture(image);
                }
                if (rt.Table)
                    c.Commands.TraceRays(rt.Table, size.x, size.y, 1);
                else
                    c.Commands.Dispatch((size.x + 7) / 8, (size.y + 7) / 8, 1);
            });
        s.Pending.push_back(slot.Read);
        graph.AddPass(
            "Read reflection counters",
            GraphPassKind::Transfer,
            {{graph.ImportBuffer(name, slot.Counts), GraphAccess::TransferRead},
             {graph.ImportBuffer(name, slot.Read), GraphAccess::TransferWrite}},
            [=](RenderGraphContext& c) { c.Commands.CopyBuffer(slot.Counts, 0, slot.Read, 0, bytes); },
            true);
    }
} // namespace Kans
