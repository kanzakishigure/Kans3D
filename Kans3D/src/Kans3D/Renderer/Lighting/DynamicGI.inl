#include <random>
#include "Kans3D/Renderer/OcclusionMap.h"
#include <glm/gtc/matrix_transform.hpp>
#include "Kans3D/Renderer/RenderFrame.h"
#include "DynamicGIShaders.h"
#include "ShadowMaps.h"
#include "HitLights.h"

namespace Kans
{
    void RenderFrame::BuildDynamicGI(RenderGraph& graph)
    {
        auto& stats = DynamicGI;
        if (!World.DynamicGI || View.VolumeList != World.DynamicGI->Atlas)
            return;
        using namespace RenderHardware;
        auto                 start  = RenderClockMilliseconds();
        auto                 device = GetDevice();
        auto&                s      = *World.DynamicGI;
        const auto cfg = View.Environment.GlobalIllumination.Validated();
        RayTracingStatistics tracing;
        RayTracingScene::Declare(graph, World, View, Output, device, tracing, true);
        auto           scene = World.RayTracing;
        auto           atlas = s.Atlas;
        const uint32_t count = s.Data.Counts.y;
        stats.Probes         = count;
        stats.Grids          = uint32_t(s.Grids.size());
        stats.AtlasBytes     = s.AtlasBytes;
        auto& shared = *s.Shared;
        const auto hash = scene->MaterialHash();
        if (View.RequireRayMaterials && !hash)
            Complete = false;
        // All views in a world frame share one component update budget.
        if (shared.Frame != s.WorldFrame && scene->MaterialsPublished(shared.PendingMaterials, RayTracingScene::TraceKind::Probe))
        {
            shared.Atlas.reset();
            shared.Frame.reset();
            shared.Cursor = 0;
            std::fill(shared.Inactive.begin(), shared.Inactive.end(), 0);
        }
        if (scene->MaterialsPublished(s.PendingMaterials, RayTracingScene::TraceKind::Probe))
        {
            ++scene->m_Stats.ProbeMaterialResets;
            s.Reset = true;
            s.Inactive.assign(count, 0);
            s.DebugAtlas.clear();
            s.Readbacks.clear();
            s.Cursor = 0;
            std::fill_n(s.CascadeCursor, 4, 0u);
        }
        const auto componentCount = shared.Count;
        const bool updateComponents = shared.Frame != s.WorldFrame;
        if (s.Ring.empty())
            s.Ring.resize(device->GetDesc().FramesInFlight + 1);
        auto& transfer = s.Ring[s.NextTransfer++ % s.Ring.size()];
        while (!s.Readbacks.empty() && s.Readbacks.front().first->IsReadbackReady())
        {
            auto bytes = s.Readbacks.front().first->Read(0, s.Readbacks.front().second);
            if (bytes.size() > count * 16)
                s.DebugAtlas = bytes;
            for (uint32_t i = 0; i < count; ++i)
            {
                float state;
                std::memcpy(&state, bytes.data() + 16 * i + 12, 4);
                s.Inactive[i] = state < 0;
            }
            s.Readbacks.pop_front();
        }

        if (!updateComponents || s.Reset)
            std::copy(shared.Inactive.begin(), shared.Inactive.end(), s.Inactive.begin());
        std::vector<glm::ivec4> cells(count);
        std::vector<glm::vec3>  positions(count);
        std::vector<uint32_t>   clear;
        for (auto& g : s.Grids)
        {
            auto& grid  = g.Lattice;
            auto  size  = grid.Size;
            auto  shift = glm::ivec3(glm::round(glm::vec3(grid.Basis[3]) / grid.Spacing));
            for (uint32_t i = 0; i < grid.Count(); ++i)
            {
                glm::ivec3 p(i % size.x, i / size.x % size.y, i / (size.x * size.y));
                auto       physical = g.Id ? p : ((p + shift) % size + size) % size;
                auto       id =
                    s.Data.Volumes[g.Slot].SlotPriority.z + physical.x + size.x * (physical.y + size.y * physical.z);
                cells[id]     = {p, g.Slot};
                positions[id] = grid.Position(i);
                if (s.Inactive[id] && (!g.Id || updateComponents))
                    for (const auto& box : s.Changes)
                        if (!box.IsValid() || glm::distance(positions[id],glm::clamp(positions[id],box.Min,box.Max))
                                               <= 2.2f*grid.Spacing)
                        {
                            s.Inactive[id] = 0;
                            clear.push_back(id);
                            break;
                        }
                auto old      = p + g.Scroll;
                if (!g.Id &&
                    (glm::any(glm::lessThan(old, glm::ivec3(0))) || glm::any(glm::greaterThanEqual(old, size))))
                {
                    clear.push_back(id);
                    s.Inactive[id] = 0;
                }
            }
        }
        s.Changes.clear();
        if (!clear.empty())
            s.Readbacks.clear();
        using Transfers = DynamicGIStorage::Transfers;
        auto reserve = [&](DynamicGIStorage::Buffer Transfers::*member, size_t length, BufferUsage usage, MemoryUsage memory) {
            auto& b = transfer.*member;
            if (!b || b->GetDesc().Bytes < length)
                for (auto& slot : s.Ring)
                    slot.*member = device->CreateBuffer({length, usage, memory});
            return b;
        };
        auto upload = [&](auto member, const void* bytes, size_t length, size_t capacity, BufferUsage usage) {
            auto b = reserve(member, capacity, usage, MemoryUsage::Upload);
            b->Write(0, bytes, length);
            return b;
        };
        // A teleport can invalidate the entire camera grid without resizing the atlas.
        bool reset = s.Reset || (!componentCount &&
            glm::any(glm::greaterThanEqual(glm::abs(s.Scroll), s.Grids.back().Lattice.Size)));
        // Only radiance maps contribute sky lighting to the traced probes.
        s.Data.Counts.z = View.EnvironmentMaps.IrradianceMap && !View.EnvironmentMaps.RadianceMap;
        if (auto cover = World.Cover)
        {
            s.Data.Counts.z |= cover->Size << 1;
            if (s.UploadedCover != cover || s.CoverRevision != cover->Revision)
            {
                auto staging = device->CreateBuffer({s.CoverBytes, BufferUsage::CopySource, MemoryUsage::Upload});
                staging->Write(0,cover->Packed.data(),s.CoverBytes);
                size_t offset = sizeof(s.Data)+count*16+s.AtlasBytes, bytes = s.CoverBytes;
                graph.AddPass("Upload occlusion depth",GraphPassKind::Transfer,
                    {{graph.ImportBuffer("Cover source",staging),GraphAccess::TransferRead},
                     {graph.ImportBuffer("Irradiance volumes",atlas),GraphAccess::TransferWrite}},
                    [=](RenderGraphContext& c){ c.Commands.CopyBuffer(staging,0,atlas,offset,bytes); },true);
                s.UploadedCover=cover;
                s.CoverRevision=cover->Revision;
            }
        }
        const auto             headerSize = sizeof(s.Data);
        std::vector<std::byte> header(headerSize + (reset ? count : 1) * 16);
        std::memcpy(header.data(), &s.Data, headerSize);
        auto src   = upload(&Transfers::HeaderUpload, header.data(), header.size(), headerSize + count * 16,
                            BufferUsage::CopySource);
        auto dest  = graph.ImportBuffer("Irradiance volumes", atlas);
        // Preserve the single shader binding. Copy only the component prefix when changing views.
        if (componentCount && shared.Atlas && shared.Atlas != atlas)
        {
            auto source = shared.Atlas;
            auto total = shared.Total;
            graph.AddPass("Share irradiance components", GraphPassKind::Transfer,
                {{graph.ImportBuffer("Component atlas", source), GraphAccess::TransferRead},
                 {dest, GraphAccess::TransferWrite}},
                [=](RenderGraphContext& c) {
                    size_t offset = 0;
                    for (size_t stride : {16, 800, 1296})
                    {
                        c.Commands.CopyBuffer(source, headerSize + total * offset, atlas,
                                              headerSize + count * offset, componentCount * stride);
                        offset += stride;
                    }
                }, true);
            reset = false;
            if (s.Reset)
                for (auto id = componentCount; id < count; ++id)
                    clear.push_back(id);
        }
        if (updateComponents && componentCount)
        {
            shared.Atlas = atlas;
            shared.Total = count;
            shared.Frame = s.WorldFrame;
            std::copy_n(s.Inactive.begin(), componentCount, shared.Inactive.begin());
        }
        graph.AddPass(
            "Prepare irradiance grids",
            GraphPassKind::Transfer,
            {{graph.ImportBuffer("Grid header", src), GraphAccess::TransferRead}, {dest, GraphAccess::TransferWrite}},
            [=](RenderGraphContext& c) {
                c.Commands.CopyBuffer(src, 0, atlas, 0, headerSize + (reset ? count * 16 : 0));
                if (!reset)
                    for (auto id : clear)
                        c.Commands.CopyBuffer(src, headerSize, atlas, headerSize + 16 * id, 16);
            },
            true);
        const bool reuse = World.Settings.DynamicGI.ReuseShadowMaps && View.Shadows && View.LightingUniforms;
        auto candidates = HitLights(View);
        std::vector<HitLight> selected;
        DynamicGIStorage::Buffer shadowData;
        if (reuse)
        {
            auto& u = *View.LightingUniforms;
            struct Maps
            {
                glm::mat4 Cascades[4], Spots[64];
                glm::vec4 Rects[64], CameraDepth, Splits;
            } maps {};
            std::copy_n(u.CascadeViewProjection, 4, maps.Cascades);
            std::copy_n(u.SpotViewProjection, 64, maps.Spots);
            std::copy_n(u.SpotShadowRect, 64, maps.Rects);
            maps.CameraDepth = u.ShadowCameraDepth;
            maps.Splits      = u.CascadeSplits;
            shadowData       = upload(&Transfers::Maps, &maps, sizeof(maps), sizeof(maps), BufferUsage::Storage);
            for (int slot = 0; slot < 4; ++slot)
            {
                auto i = ClusterPointShadowIndices[slot];
                if (i < View.Scene.pointLights.size() && u.PointShadowPositionRange[slot].w > 0)
                    candidates[i].Shadow = {slot, u.PointShadowPositionRange[slot].w, u.PointShadowParams[slot].z, 0};
            }
            for (size_t i = 0; i < View.Scene.spotLights.size() && i < 64; ++i)
                if (maps.Rects[i].z > 0)
                    candidates[View.Scene.pointLights.size() + i].Shadow.x = float(i);
        }
        auto  limit = std::min(cfg.MaxHitLights, uint32_t(candidates.size()));
        auto& jobs  = s.Probes;
        jobs.clear();
        auto cursor = s.Inactive.begin();
        for (const auto& grid : s.Grids)
        {
            uint32_t total = grid.Lattice.Count();
            uint32_t active = total - uint32_t(std::count(cursor, cursor + total, 1));
            stats.Volumes.push_back({uint64_t(grid.Id), total, active});
            stats.Active += active;
            cursor += total;
        }
        // Walk the world schedule once. Other views spend their budget on their own camera only.
        s.VolumeStats = stats.Volumes;
        const auto cameraCount = count - componentCount;
        // Weighted round robin: trailing zeroes give 8:4:2:1 service over 15 jobs.
        const uint32_t levels = uint32_t(s.Grids.size() - shared.Grids.size());
        const uint32_t perLevel = levels ? cameraCount / levels : 0;
        uint32_t visited[4] {};
        const auto available = updateComponents ? count : cameraCount;
        for (uint32_t i = 0; i < available && jobs.size() < cfg.ProbeUpdateBudget; ++i)
        {
            auto id = updateComponents ? shared.Cursor % count : componentCount;
            if (updateComponents)
                shared.Cursor = (id + 1) % count;
            if (id >= componentCount)
            {
                uint32_t level = 0;
                for (auto step = 1 + s.Cursor; !(step & 1u); step >>= 1)
                    ++level;
                s.Cursor = (s.Cursor + 1) % ((1u << levels) - 1);
                while (visited[level] == perLevel)
                    level = (level + 1) % levels;
                ++visited[level];
                auto& next = s.CascadeCursor[level];
                id = componentCount + level * perLevel + next;
                next = (next + 1) % perLevel;
            }
            if (s.Inactive[id])
                continue;
            jobs.push_back(cells[id]);
            auto score = [&](const HitLight& l) {
                auto d = glm::distance(positions[id], glm::vec3(l.Position));
                return d < l.Position.w ? glm::length(glm::vec3(l.Energy)) / (.01f + d * d) : 0.f;
            };
            if (limit < candidates.size())
                std::partial_sort(candidates.begin(),
                                  candidates.begin() + limit,
                                  candidates.end(),
                                  [&](auto& a, auto& b) { return score(a) > score(b); });
            selected.insert(selected.end(), candidates.begin(), candidates.begin() + limit);
        }
        stats.Updated = uint32_t(jobs.size());
        auto n        = std::clamp(cfg.RaysPerProbe, 64u, 512u);
        stats.Rays    = uint64_t(stats.Updated) * n;
        if (jobs.empty())
        {
            stats.CpuMilliseconds = RenderClockMilliseconds() - start;
            return;
        }
        if (selected.empty())
            selected.emplace_back();
        const auto budget = std::min(count, cfg.ProbeUpdateBudget);
        auto lights = upload(&Transfers::Lights, selected.data(), selected.size() * sizeof(HitLight),
                             sizeof(HitLight) * std::max(1u, budget * limit), BufferUsage::Storage);
        auto work   = upload(&Transfers::Jobs, jobs.data(), jobs.size() * 16, budget * 16, BufferUsage::Storage);
        const auto rayCapacity = size_t(budget) * n;
        if (s.Capacity < rayCapacity)
        {
            s.Capacity = rayCapacity;
            s.Rays     = device->CreateBuffer({s.Capacity * 32, BufferUsage::Storage, MemoryUsage::DeviceLocal});
        }
        std::mt19937                          random(++s.Frame);
        std::uniform_real_distribution<float> unit(0, 1);
        float z = unit(random) * 2 - 1, a = unit(random) * 6.2831853f, r = std::sqrt(1 - z * z);
        auto  rotation =
            glm::rotate(glm::mat4(1), unit(random) * 6.2831853f, glm::vec3(r * std::cos(a), r * std::sin(a), z));
        auto& sun   = View.Scene.dirLight;
        float angle = glm::radians(View.Environment.Rotation);
        struct Constants
        {
            glm::mat4  Rotation;
            glm::vec4  Sun, Power, Settings;
            glm::ivec4 Limits;
        } pc {rotation,
              {glm::length(sun.Dirction)>1e-6f ? glm::normalize(sun.Dirction) : glm::vec3(0), 0},
              {LightRadiance(sun) * sun.DiffuseScale, View.Environment.DiffuseIntensity},
              {World.Settings.DynamicGI.MaxRayDistance, std::clamp(cfg.Hysteresis, 0.f, s.AdaptingSky ? .6f : 1.f), std::cos(angle), std::sin(angle)},
              {n, limit, cfg.Bounces, reuse ? int(View.LightingUniforms->ShadowInfo.x) : 0}};
        auto sky = View.EnvironmentMaps.ProbeSky ? View.EnvironmentMaps.ProbeSky : View.EnvironmentMaps.RadianceMap;
        auto run = [&](int index, const char* name, const char* body) {
            bool                        trace = index < 8;
            std::vector<BindGroupEntry> entries {{5, work}, {6, s.Rays}, {43, atlas}};
            if (trace)
            {
                entries.insert(entries.end(),
                               {{0}, {2, scene->m_Table}, {3, scene->m_Sections}, {4, scene->m_Normals}, {7, lights}});
                entries[3].Structure = scene->m_Top;
                if (reuse)
                {
                    auto& maps = *View.Shadows;
                    entries.push_back({9, shadowData});
                    entries.push_back({10, {}, 0, 0, maps.Directional, maps.Compare});
                    entries.push_back({11, {}, 0, 0, maps.Spots, maps.Compare});
                    for (uint32_t i = 0; i < 4; ++i)
                        entries.push_back({12 + i, {}, 0, 0, maps.Points[i], maps.Compare});
                }
                if (sky)
                {
                    if (!s.Sampler)
                        s.Sampler = device->CreateSampler({});
                    entries.push_back({8, {}, 0, 0, sky, s.Sampler});
                }
            }
            BindGroupLayoutDesc   layout;
            std::vector<GraphUse> uses;
            for (auto& e : entries)
            {
                auto type = BindingType::ReadOnlyStorageBuffer;
                if (e.Structure)
                    type = BindingType::AccelerationStructure;
                else if (e.TextureResource)
                {
                    type       = BindingType::CombinedTextureSampler;
                    auto image = graph.ImportTexture(name, e.TextureResource);
                    if (std::none_of(
                            uses.begin(), uses.end(), [&](auto& u) { return !u.IsBuffer && u.Texture == image; }))
                        uses.emplace_back(image, GraphAccess::SampledRead);
                }
                else
                {
                    if (e.Slot == 6 || e.Slot == 43)
                        type = BindingType::StorageBuffer;
                    uses.emplace_back(graph.ImportBuffer(name, e.BufferResource),
                                      e.Slot == 6 && trace   ? GraphAccess::StorageWrite :
                                      e.Slot == 43 && !trace ? GraphAccess::StorageReadWrite :
                                                               GraphAccess::StorageRead);
                }
                layout.Entries.push_back({e.Slot, type});
            }
            auto& pipeline = s.Pipelines[index];
            auto makeSource = [&] {
                std::string source = "#version 460\n";
                if (trace)
                {
                    if (reuse)
                        source += "#define GI_MAPS\n";
                    if (sky)
                        source += "#define GI_SKY\n";
                }
                source += GIShaders::Common;
                if (trace) source += GIShaders::HitLighting;
                source += body;
                return source;
            };
            if (!pipeline)
            {
                std::vector<Handle<BindGroupLayout>> layouts {device->CreateBindGroupLayout(layout)};
                if (trace && scene->m_Materials)
                    layouts.push_back(View.Assets->GetBindlessMaterialLayout());
                if (trace)
                    pipeline = RayTracingScene::Layout({{}, layouts, sizeof(pc), name});
                else
                {
                    auto source = makeSource();
                    auto& built = GetInternalComputeShaderData(name, source);
                    if (auto error = std::get_if<AssetError>(&built))
                        throw std::runtime_error(error->Message);
                    pipeline = device->CreateComputePipeline(
                        {device->CreateShader(std::get<ShaderData>(built)), layouts, sizeof(pc), name});
                }
            }
            auto rt = trace ? scene->Trace(pipeline, RayTracingScene::TraceKind::Probe, makeSource) :
                              RayTracingScene::TraceState {};
            if (trace)
            {
                s.PendingMaterials = scene->ProvisionalMaterials(pipeline, RayTracingScene::TraceKind::Probe, rt);
                if (updateComponents && componentCount)
                    shared.PendingMaterials = s.PendingMaterials;
            }
            auto group  = device->CreateBindGroup({pipeline->GetDesc().GroupLayouts.front(), entries});
            auto groups = stats.Updated;
            graph.AddPass(
                name,
                GraphPassKind::Compute,
                std::move(uses),
                [=](RenderGraphContext& c) {
                    if (rt.Pipeline)
                        c.Commands.BindRayTracingPipeline(rt.Pipeline);
                    else
                        c.Commands.BindComputePipeline(pipeline);
                    c.Commands.BindGroup(group);
                    if (trace && scene->m_Materials)
                    {
                        c.Commands.BindGroup(scene->m_Materials);
                        for (auto& image : scene->m_Images)
                            c.Commands.UseBindlessTexture(image);
                    }
                    c.Commands.PushConstants(0, &pc, sizeof(pc));
                    if (rt.Table)
                        c.Commands.TraceRays(rt.Table, n, groups, 1);
                    else
                        c.Commands.Dispatch(groups, 1, 1);
                },
                true);
        };
        run((reuse ? 4 : 0) + (sky ? 2 : 0) + (scene->m_Materials ? 1 : 0), "Dynamic GI trace", GIShaders::Trace);
        run(8, "Dynamic GI blend", GIShaders::Blend);
        run(9, "Dynamic GI relocate", GIShaders::Relocate);
        size_t readSize = (s.ShowSamples ? 816 : 16) * count;
        s.ShowSamples   = false;
        auto read = reserve(&Transfers::States, readSize, BufferUsage::CopyDestination, MemoryUsage::Readback);
        s.Readbacks.emplace_back(read, readSize);
        graph.AddPass(
            "Read probe states",
            GraphPassKind::Transfer,
            {{dest, GraphAccess::TransferRead}, {graph.ImportBuffer("Probe states", read), GraphAccess::TransferWrite}},
            [=](RenderGraphContext& c) { c.Commands.CopyBuffer(atlas, headerSize, read, 0, readSize); },
            true);
        stats.CpuMilliseconds = RenderClockMilliseconds() - start;
    }
} // namespace Kans
