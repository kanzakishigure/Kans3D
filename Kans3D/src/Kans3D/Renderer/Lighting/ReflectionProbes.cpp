#include "kspch.h"
#include <glm/gtc/matrix_transform.hpp>
#include "Kans3D/Core/Application.h"
#include "Kans3D/RHI/ProfileSubmission.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Renderer/Shading/Library/InternalShader.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFamily.h"
#include "Kans3D/Renderer/View/ViewTarget.h"

namespace Kans
{
    using RenderHardware::BindingType;
    using RenderHardware::BufferUsage;
    using RenderHardware::Device;
    using RenderHardware::Format;
    using RenderHardware::FramebufferOrigin;
    using RenderHardware::Handle;
    using RenderHardware::MemoryUsage;
    using RenderHardware::TextureDesc;
    using RenderHardware::TextureDimension;
    using RenderHardware::TextureSubresource;
    namespace
    {
        using Image = Handle<RenderHardware::Texture>;
        using Usage = RenderHardware::TextureUsage;
        uint32_t Levels(uint32_t size) { return 1 + uint32_t(std::log2(size)); }

        Image Cube(Device& device, uint32_t size, uint32_t slices = 0)
        {
            TextureDesc desc;
            desc.Width = desc.Height = size;
            desc.MipLevels           = Levels(size);
            desc.PixelFormat         = Format::RGBA16Float;
            desc.Dimension           = slices ? TextureDimension::CubeArray : TextureDimension::Cube;
            desc.ArrayLayers         = slices ? slices * 6 : 1;
            desc.Usage               = Usage::Sampled | Usage::Storage | Usage::CopySource | Usage::CopyDestination;
            desc.DebugName           = slices ? "Reflection probe atlas" : "Reflection probe capture";
            return device.CreateTexture(desc);
        }

        const char* FilterSource = R"glsl(#version 450
layout(local_size_x=8,local_size_y=8) in;
layout(set=0,binding=0) uniform samplerCube sourceCube;
layout(set=0,binding=1,rgba16f) uniform writeonly image2D outputFace;
layout(push_constant) uniform Params { int face; float roughness; int copyOnly; } pc;
const float pi=3.14159265359;
vec4 integrate(vec2 uv){
    vec3 dirs[6]=vec3[](vec3(1,-uv.y,-uv.x),vec3(-1,-uv.y,uv.x),
        vec3(uv.x,1,uv.y),vec3(uv.x,-1,-uv.y),vec3(uv.x,-uv.y,1),vec3(-uv.x,-uv.y,-1));
    vec3 n=normalize(dirs[pc.face]);
    if(pc.roughness==0. || pc.copyOnly!=0){
        return textureLod(sourceCube,n,pc.roughness*float(textureQueryLevels(sourceCube)-1));
    }
    vec3 tangent=normalize(cross(abs(n.z)<.999?vec3(0,0,1):vec3(1,0,0),n));
    mat3 basis=mat3(tangent,cross(n,tangent),n);
    float a=pc.roughness*pc.roughness, a2=a*a;
    float side=float(textureSize(sourceCube,0).x);
    float solidAngle=4.*pi/(6.*side*side);
    vec3 sum=vec3(0);
    float weight=0.;
    const uint samples=256u;
    for(uint i=0u;i<samples;i++){
        float phi=2.*pi*float(i)/float(samples);
        float xi=float(bitfieldReverse(i))*2.3283064365386963e-10;
        float cosTheta=sqrt((1.-xi)/(1.+(a2-1.)*xi));
        float sinTheta=sqrt(max(0.,1.-cosTheta*cosTheta));
        vec3 h=basis*vec3(cos(phi)*sinTheta,sin(phi)*sinTheta,cosTheta);
        vec3 l=reflect(-n,h);
        float nl=dot(n,l);
        if(nl<=0.) continue;
        float denom=cosTheta*cosTheta*(a2-1.)+1.;
        float pdf=a2/(4.*pi*denom*denom);
        float lod=max(0.,-.5*log2(float(samples)*pdf*solidAngle));
        sum+=textureLod(sourceCube,l,lod).rgb*nl;
        weight+=nl;
    }
    return vec4(clamp(sum/weight,0.,65504.),1);
}
void main(){
    ivec2 pixel=ivec2(gl_GlobalInvocationID.xy), size=imageSize(outputFace);
    if(any(greaterThanEqual(pixel,size))) return;
    // At 1x1 the face centre alone misses the whole off-axis lobe. Integrate
    // over the face footprint with the cubemap solid-angle Jacobian.
    if (size.x==1 && pc.copyOnly==0){
        vec4 sum=vec4(0);
        float total=0.;
        for(int j=0;j<8;j++) for(int i=0;i<8;i++){
            vec2 uv=(vec2(i,j)+.5)/4.-1.;
            float w=pow(1.+dot(uv,uv),-1.5);
            sum+=integrate(uv)*w;
            total+=w;
        }
        imageStore(outputFace,pixel,sum/total);
    } else imageStore(outputFace,pixel,integrate((vec2(pixel)+.5)*2./vec2(size)-1.));
}
)glsl";

        struct Record
        {
            glm::mat4  LocalToWorld, WorldToLocal;
            glm::vec4  ExtentRadius, ProjectionEnabled, OffsetBlend, CaptureIntensity;
            glm::ivec4 SlicePriority;
        };
        static_assert(sizeof(Record) == 208);
        Record Pack(const RenderWorld::Probe& probe, uint32_t slice)
        {
            const auto& p     = probe.Settings;
            auto        basis = probe.Transform;
            glm::vec3   scale;
            for (int axis = 0; axis < 3; ++axis)
            {
                scale[axis] = (std::max)(1e-6f, glm::length(glm::vec3(basis[axis])));
                basis[axis] /= scale[axis];
            }
            float radius =
                p.Shape == ReflectionProbeShape::Sphere ? p.Radius * (std::max)({scale.x, scale.y, scale.z}) : 0.f;
            glm::vec3 extent  = radius > 0 ? glm::vec3(radius) : scale * p.Extents;
            glm::vec3 capture = probe.Transform * glm::vec4(p.CaptureOffset, 1);
            uint32_t  hash    = uint32_t(uint64_t(probe.Id)) * 2654435761u;
            return {basis,
                    glm::inverse(basis),
                    {extent, radius},
                    {p.SeparateProjection ? p.ProjectionExtents * scale : extent, float(p.BoxProjection)},
                    {p.SeparateProjection ? p.ProjectionOffset * scale : glm::vec3(0), p.BlendDistance},
                    {capture, p.Intensity},
                    {int(slice), p.Importance, int(hash), 0}};
        }
        float Volume(const RenderWorld::Probe& probe)
        {
            auto e = Pack(probe, 0).ExtentRadius;
            return e.x * e.y * e.z * (e.w > 0 ? 4.1887902f : 8.f);
        }
        bool Visible(const Record& record, glm::mat4 vp)
        {
            const auto m = glm::transpose(vp * record.LocalToWorld);
            for (int i = 0; i < 3; ++i)
                for (float sign : {-1.f, 1.f})
                {
                    auto plane = m[3] + sign * m[i];
                    if (plane.w + glm::dot(glm::abs(glm::vec3(plane)), glm::vec3(record.ExtentRadius)) < 0)
                        return false;
                }
            return true;
        }

    } // namespace

    bool Renderer::CaptureProbeFace(RenderWorld&      world,
                                    UUID              id,
                                    glm::vec3         position,
                                    float             nearClip,
                                    Image             source,
                                    uint32_t          face,
                                    const RenderView* parent, bool irradiance, Ref<const TextureAsset> previous)
    {
        static const glm::vec3 directions[] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        static const glm::vec3 up[]         = {{0, -1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, -1, 0}};
        auto                   device       = GetDevice();
        ViewTarget             target(device);
        RenderView             view;
        view.CapturingProbe = id;
        view.CapturingIrradiance = irradiance;
        view.PreviousIrradiance = std::move(previous);
        if (parent)
        {
            view.ClusterCulling      = parent->ClusterCulling;
            view.ClusterThreshold    = parent->ClusterThreshold;
            view.Assets              = parent->Assets;
            view.MeshResources       = parent->MeshResources;
            view.MaterialResources   = parent->MaterialResources;
            view.UseWorldEnvironment = parent->UseWorldEnvironment;
            view.Environment         = parent->Environment;
            view.EnvironmentMaps     = parent->EnvironmentMaps;
            view.EnvironmentPath     = parent->EnvironmentPath;
            view.RenderTextureFrame  = parent->RenderTextureFrame;
        }
        view.Viewport       = glm::uvec2(source->GetDesc().Width);
        view.ExtractWorldUI = view.UpdatePrefabs = false;
        view.AntiAliasing                        = AntiAliasing::None;
        view.Upscaling                           = UpscalingSettings {};
        auto& camera                             = view.Scene.sceneCamera;
        camera.Position                          = position;
        camera.viewMatrix = glm::lookAt(camera.Position, camera.Position + directions[face], up[face]);
        auto projection   = glm::perspective(glm::radians(90.f), 1.f, nearClip, 10000.f);
        camera.camera     = Camera(projection);
        Render(world, view, target);
        if (!m_ProbeCopy)
        {
            const auto& data = Shaders::ProbeCapture().Product();
            if (auto error = std::get_if<AssetError>(&data))
                throw std::runtime_error(error->Message);
            auto layout = device->CreateBindGroupLayout(
                {0, {{0, BindingType::CombinedTextureSampler}, {1, BindingType::StorageTexture}}});
            m_ProbeCopy = device->CreateComputePipeline(
                {device->CreateShader(std::get<ShaderData>(data)), {layout}, 4, "Reflection probe capture"});
        }
        auto commands = device->CreateCommandList();
        commands->BindComputePipeline(m_ProbeCopy);
        commands->BindGroup(device->CreateBindGroup({m_ProbeCopy->GetDesc().GroupLayouts[0],
                                                     {{0, {}, 0, 0, target.GetHDR(), device->CreateSampler()},
                                                      {1, {}, 0, 0, source, {}, TextureSubresource {0, face}}}}));
        uint32_t flip = device->GetCoordinateConventions().Origin == FramebufferOrigin::UpperLeft;
        commands->PushConstants(0, &flip, sizeof(flip));
        commands->Dispatch((view.Viewport.x + 7) / 8, (view.Viewport.y + 7) / 8);
        if (irradiance)
            RenderHardware::QueueGraphCommands(*device, commands, "Irradiance volume capture");
        else
            device->Submit(commands);
        return bool(target.Clusters);
    }

    void Renderer::FilterReflectionProbe(const Image& source, const Image& atlas, uint32_t slice, bool prefiltered)
    {
        if (!m_ProbeFilter)
        {
            const auto& data = Shaders::ProbeFilter().Product();
            if (auto error = std::get_if<AssetError>(&data))
                throw std::runtime_error(error->Message);
            auto layout = m_Device->CreateBindGroupLayout(
                {0, {{0, BindingType::CombinedTextureSampler}, {1, BindingType::StorageTexture}}});
            m_ProbeFilter = m_Device->CreateComputePipeline(
                {m_Device->CreateShader(std::get<ShaderData>(data)), {layout}, 12, "Reflection probe filtering"});
        }
        auto sampler  = m_Device->CreateSampler();
        auto commands = m_Device->CreateCommandList();
        if (!prefiltered && source->GetDesc().MipLevels > 1)
            commands->GenerateMips(source);
        commands->BindComputePipeline(m_ProbeFilter);
        const auto& desc = atlas->GetDesc();
        for (uint32_t mip = 0; mip < desc.MipLevels; ++mip)
            for (uint32_t face = 0; face < 6; ++face)
            {
                struct
                {
                    uint32_t Face;
                    float    Roughness;
                    uint32_t Copy;
                } params {face, float(mip) / (std::max)(1u, desc.MipLevels - 1), uint32_t(prefiltered)};
                auto group =
                    m_Device->CreateBindGroup({m_ProbeFilter->GetDesc().GroupLayouts[0],
                                               {{0, {}, 0, 0, source, sampler},
                                                {1, {}, 0, 0, atlas, {}, TextureSubresource {mip, slice * 6 + face}}}});
                commands->BindGroup(group);
                commands->PushConstants(0, &params, sizeof(params));
                uint32_t groups = ((desc.Width >> mip) + 7) / 8;
                commands->Dispatch(groups, groups);
            }
        m_Device->Submit(commands);
    }

    struct ProbeStorage
    {
        struct Slot
        {
            uint32_t                Slice = 0, Face = 0;
            bool                    Ready = false;
            Image                   Pending;
            ReflectionProbeMode     Mode {};
            Ref<const TextureAsset> Asset;
        };
        std::weak_ptr<Device> Owner;
        std::optional<uint64_t> LastUpdate;
        Image                Atlas;
        std::map<UUID, Slot> Slots;
        size_t               Cursor = 0;
    };

    void Renderer::PrepareReflectionProbes(RenderWorld& world, RenderView& view, FrameStatistics::ProbeStats& stats)
    {
        const auto start    = RenderClockMilliseconds();
        view.ProbeList.reset();
        view.ProbeAtlas.reset();
        auto       settings = world.Settings.ReflectionProbes;
        auto&      storage  = world.Probes;
        stats.Available     = !view.ForceNoCubeArrays && m_Device->SupportsCubeArrays();
        const bool debug    = view.DebugMode == SceneViewMode::ReflectionProbeWeights;
        auto probes = settings.Enabled && stats.Available ? world.CollectProbes() : std::vector<RenderWorld::Probe> {};
        if (!settings.MaxProbes)
            stats.Skipped = uint32_t(probes.size());
        if (probes.empty() || !settings.MaxProbes)
        {
            storage.reset();
            return;
        }
        const uint32_t size = std::clamp(settings.AtlasResolution, 64u, 512u);
        std::sort(probes.begin(), probes.end(), [](const auto& a, const auto& b) {
            if (a.Settings.Importance != b.Settings.Importance)
                return a.Settings.Importance > b.Settings.Importance;
            if (Volume(a) != Volume(b))
                return Volume(a) > Volume(b);
            return uint64_t(a.Id) < uint64_t(b.Id);
        });
        if (probes.size() > settings.MaxProbes)
        {
            stats.Skipped = uint32_t(probes.size()) - settings.MaxProbes;
            probes.resize(settings.MaxProbes);
        }
        // Slices grow with the probe count (powers of two, at least 4) instead of reserving MaxProbes up
        // front: a 256 atlas costs ~4 MB per slice. Growing rebuilds the atlas; baked probes refilter from
        // their assets on the next update and realtime probes recapture.
        const uint32_t needed   = (std::max)(4u, uint32_t(probes.size()));
        uint32_t       rounded  = 4;
        while (rounded < needed)
            rounded *= 2;
        const uint32_t capacity = (std::min)(settings.MaxProbes, rounded);
        if (!storage || storage->Owner.lock() != m_Device || storage->Atlas->GetDesc().Width != size ||
            storage->Atlas->GetDesc().ArrayLayers < capacity * 6 ||
            storage->Atlas->GetDesc().ArrayLayers > settings.MaxProbes * 6)
        {
            auto replacement   = std::make_shared<ProbeStorage>();
            replacement->Owner = m_Device;
            replacement->Atlas = Cube(*m_Device, size, capacity);
            storage            = std::move(replacement);
        }
        const uint32_t slices = storage->Atlas->GetDesc().ArrayLayers / 6;
        auto& slots = storage->Slots;
        auto token = view.RenderTextureFrame;
        if (!token && Application::TryGet())
            token = Application::TryGet()->GetFrameNumber();
        // Multiple cameras share the same realtime face budget and publication point.
        if ((view.CapturingIrradiance || !view.CapturingProbe) && (!token || token != storage->LastUpdate))
        {
            if (!view.CapturingIrradiance)
                storage->LastUpdate = token;
            std::vector<bool> used(slices);
            for (auto it = slots.begin(); it != slots.end();)
            {
                if (std::none_of(probes.begin(), probes.end(), [&](const auto& p) { return p.Id == it->first; }))
                    it = slots.erase(it);
                else
                    used[(it++)->second.Slice] = true;
            }
            for (auto& probe : probes)
            {
                const auto& p = probe.Settings;
                if (!slots.count(probe.Id))
                {
                    auto index            = std::find(used.begin(), used.end(), false) - used.begin();
                    used[index]           = true;
                    slots[probe.Id].Slice = uint32_t(index);
                }
                auto& slot = slots.at(probe.Id);
                if (slot.Mode != p.Mode)
                {
                    slot      = ProbeStorage::Slot {slot.Slice};
                    slot.Mode = p.Mode;
                }
                if (p.Mode == ReflectionProbeMode::Realtime)
                    continue;
                AssetID                 id = p.Mode == ReflectionProbeMode::Custom ? p.Custom : p.Baked;
                Ref<const TextureAsset> asset;
                if (id.IsValid() && world.GetAssetManager())
                {
                    auto result = world.GetAssetManager()->Request<TextureAsset>(id);
                    if (result.IsReady())
                        asset = result.Asset;
                }
                if (asset == slot.Asset)
                    continue;
                if (!asset)
                {
                    slot.Ready = false;
                    slot.Asset.reset();
                    continue;
                }
                const auto& data = asset->GetData();
                if (data.Kind != TextureKind::Cube || data.Mips.empty())
                    continue;
                TextureDesc desc;
                desc.Dimension = TextureDimension::Cube;
                desc.Width = desc.Height = data.Width;
                desc.MipLevels           = data.Mips.size() == 1 ? Levels(data.Width) : uint32_t(data.Mips.size());
                desc.Usage               = Usage::CopySource | Usage::CopyDestination | Usage::Sampled;
                switch (data.Format)
                {
                    case TexturePixelFormat::RGBA16Float:
                        desc.PixelFormat = Format::RGBA16Float;
                        break;
                    case TexturePixelFormat::RGBA32Float:
                        desc.PixelFormat = Format::RGBA32Float;
                        break;
                    case TexturePixelFormat::RGBA8:
                        desc.PixelFormat =
                            data.ColorSpace == TextureColorSpace::SRGB ? Format::RGBA8Srgb : Format::RGBA8Unorm;
                        break;
                    default:
                        continue;
                }
                auto source = m_Device->CreateTexture(desc);
                auto copy   = m_Device->CreateCommandList();
                for (uint32_t mip = 0; mip < data.Mips.size(); ++mip)
                {
                    auto& bytes  = data.Mips[mip].Pixels;
                    auto  upload = m_Device->CreateBuffer({bytes.size(), BufferUsage::CopySource, MemoryUsage::Upload});
                    upload->Write(0, bytes.data(), bytes.size());
                    for (uint32_t face = 0; face < 6; ++face)
                        copy->CopyBufferToTexture(upload, face * (bytes.size() / 6), source, {mip, face});
                }
                m_Device->Submit(copy);
                FilterReflectionProbe(source, storage->Atlas, slot.Slice, data.Mips.size() > 1);
                slot.Asset = asset;
                slot.Ready = true;
                ++stats.Filtered;
            }
            uint32_t budget = view.CapturingIrradiance ? 0 : settings.MaxRealtimeFacesPerFrame;
            auto     first  = storage->Cursor;
            for (size_t i = 0; i < probes.size(); ++i)
            {
                size_t      index = (first + i) % probes.size();
                auto&       probe = probes[index];
                const auto& p     = probe.Settings;
                if (p.Mode != ReflectionProbeMode::Realtime)
                    continue;
                auto& slot = slots.at(probe.Id);
                if (!slot.Pending)
                {
                    if (!budget || (p.RefreshMode != ProbeRefreshMode::EveryFrame &&
                                    (slot.Ready || p.RefreshMode == ProbeRefreshMode::ViaScripting) &&
                                    !world.ProbeRefreshRequests.count(probe.Id)))
                        continue;
                    slot.Pending = Cube(*m_Device, (std::min)(size, p.Resolution));
                    world.ProbeRefreshRequests.erase(probe.Id);
                }
                if (slot.Face < 6)
                {
                    if (!budget)
                        continue;
                    do
                    {
                        stats.ClusterFaces += CaptureProbeFace(world,
                                         probe.Id,
                                         glm::vec3(Pack(probe, 0).CaptureIntensity),
                                         p.CaptureNearClip,
                                         slot.Pending,
                                         slot.Face,
                                         &view);
                        ++slot.Face;
                        ++stats.FacesCaptured;
                        --budget;
                    } while (budget && slot.Face < 6 && !p.TimeSlicing);
                    storage->Cursor = index + 1;
                    if (p.TimeSlicing || slot.Face < 6)
                        continue;
                }
                FilterReflectionProbe(slot.Pending, storage->Atlas, slot.Slice);
                slot.Ready = true;
                slot.Face  = 0;
                slot.Pending.reset();
                ++stats.Filtered;
            }
        }
        for (uint32_t side = size; side; side >>= 1)
            stats.AtlasBytes += uint64_t(side) * side * 8 * 6 * slices;
        std::stable_sort(probes.begin(), probes.end(), [](const auto& a, const auto& b) {
            return a.Settings.Importance != b.Settings.Importance ? a.Settings.Importance > b.Settings.Importance :
                                                                    Volume(a) < Volume(b);
        });
        std::vector<Record> records;
        auto&               camera = view.Scene.sceneCamera;
        for (auto& probe : probes)
        {
            auto it = slots.find(probe.Id);
            if (it == slots.end() || !it->second.Ready || (!view.CapturingIrradiance && probe.Id == view.CapturingProbe))
                continue;
            ++stats.Resident;
            auto record = Pack(probe, it->second.Slice);
            if (records.size() < settings.MaxVisibleProbes &&
                Visible(record, camera.camera.GetProjectionMatrix() * camera.viewMatrix))
                records.push_back(record);
        }
        stats.Visible = uint32_t(records.size());
        if (!records.empty())
        {
            glm::ivec4 header(int(records.size()), int(Levels(size) - 1), int(debug), 0);
            view.ProbeAtlas = storage->Atlas;
            view.ProbeList  = m_Device->CreateBuffer(
                {sizeof(header) + records.size() * sizeof(Record), BufferUsage::Storage, MemoryUsage::Upload});
            view.ProbeList->Write(0, &header, sizeof(header));
            view.ProbeList->Write(sizeof(header), records.data(), records.size() * sizeof(Record));
        }
        stats.CpuMilliseconds = RenderClockMilliseconds() - start;
    }

    TextureData Renderer::BakeReflectionProbe(RenderWorld& world, UUID id)
    {
        world.Synchronize(true);
        auto probes = world.CollectProbes();
        auto it     = std::find_if(probes.begin(), probes.end(), [&](auto& p) { return p.Id == id; });
        if (it == probes.end() || !world.Settings.ReflectionProbes.Enabled || !m_Device->SupportsCubeArrays())
            throw std::invalid_argument("Reflection probe unavailable");
        auto size   = (std::min)(it->Settings.Resolution, world.Settings.ReflectionProbes.AtlasResolution);
        auto source = Cube(*m_Device, size), result = Cube(*m_Device, size);
        for (uint32_t face = 0; face < 6; ++face)
            CaptureProbeFace(world,
                             id,
                             glm::vec3(Pack(*it, 0).CaptureIntensity),
                             it->Settings.CaptureNearClip,
                             source,
                             face,
                             nullptr);
        FilterReflectionProbe(source, result, 0);
        TextureData data;
        data.Kind   = TextureKind::Cube;
        data.Format = TexturePixelFormat::RGBA16Float;
        data.Width = data.Height = size;
        data.Layers              = 6;
        data.Mips.resize(Levels(size));
        size_t total = 0;
        for (auto& mip : data.Mips)
        {
            mip.Pixels.resize(size * size * 8 * 6);
            total += mip.Pixels.size();
            size >>= 1;
        }
        auto   buffer   = m_Device->CreateBuffer({total, BufferUsage::CopyDestination, MemoryUsage::Readback});
        auto   commands = m_Device->CreateCommandList();
        size_t offset   = 0;
        for (uint32_t mip = 0; mip < data.Mips.size(); ++mip)
            for (uint32_t face = 0; face < 6; ++face)
            {
                commands->CopyTextureToBuffer(result, {mip, face}, buffer, offset);
                offset += data.Mips[mip].Pixels.size() / 6;
            }
        m_Device->Submit(commands);
        m_Device->WaitIdle();
        auto bytes = buffer->Read(0, total);
        offset     = 0;
        for (auto& mip : data.Mips)
        {
            std::memcpy(mip.Pixels.data(), bytes.data() + offset, mip.Pixels.size());
            offset += mip.Pixels.size();
        }
        return data;
    }

#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::ProbeFilter {1, [](unsigned) -> Shaders::Source {
                                                    return {"Reflection probe filtering", {}, {}, FilterSource};
                                                }};

    const Shaders::Family Shaders::ProbeCapture {1, [](unsigned) -> Shaders::Source {
                                                     return {"Reflection probe capture",
                                                             {},
                                                             {},
                                                             R"glsl(#version 450
layout(local_size_x=8,local_size_y=8) in;
layout(set=0,binding=0) uniform sampler2D hdr;
layout(set=0,binding=1,rgba16f) uniform writeonly image2D outputFace;
layout(push_constant) uniform Params { int flip; };
void main(){
    ivec2 pixel=ivec2(gl_GlobalInvocationID.xy);
    ivec2 size=imageSize(outputFace);
    if(any(greaterThanEqual(pixel,size))) return;
    ivec2 src=flip!=0 ? ivec2(pixel.x,size.y-1-pixel.y) : pixel;
    imageStore(outputFace,pixel,texelFetch(hdr,src,0));
}
)glsl"};
                                                 }};
#endif

} // namespace Kans
