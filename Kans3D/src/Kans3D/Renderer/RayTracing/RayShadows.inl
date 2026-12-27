#include <deque>
#include "Kans3D/Renderer/RenderFrame.h"
#include "Kans3D/Renderer/Features/ParticleRenderFeature.h"
#include "RayShadowShaders.h"
#include "Kans3D/Renderer/Lighting/BeamSelection.h"

namespace Kans
{
    struct RayShadowLight
    {
        glm::vec4  PositionRange {}, DirectionCone {}, RightWidth {}, UpHeight {}, Settings {};
        glm::ivec4 History {-1};
    };
    struct RayShadowState
    {
        struct Choice
        {
            uint64_t       Entity;
            uint32_t       Slot;
            float          Score;
            RayShadowLight Light;
        };
        uint64_t                           World = 0;
        RayTracingScene::Pending          PendingMaterials;
        uint32_t                           Frame = 0;
        std::vector<Choice>                Selected;
        glm::mat4                          Previous {1};
        glm::vec2 PreviousJitter {0};
        RH::Handle<RH::Texture>            Raw, Width, History[2], Surface[2];
        RH::Handle<RH::Texture>            Thickness, TransmissionHistory[2];
        RH::Handle<RH::Sampler>            Sampler;
        RH::Handle<RH::ComputePipeline>    Pipelines[5];
        struct Buffers
        {
            uint64_t               Serial = 0;
            RH::Handle<RH::Buffer> Slices, Lights, Counter, Readback, Previous, Transport;
        };
        std::deque<Buffers>  Pending;
        std::vector<Buffers> Available;
        uint64_t             Rays = 0;

        Buffers& AcquireBuffers(RH::Device& device)
        {
            // Consume counts in submission order. A target may be drawn more than once
            // in one device frame, so a serial alone is not a unique upload slot.
            const auto [serial, completed] = device.GetFrameSerials();
            while (!Pending.empty() && Pending.front().Serial <= completed &&
                   Pending.front().Readback->IsReadbackReady())
            {
                auto     bytes = Pending.front().Readback->Read(0, sizeof(uint32_t));
                uint32_t count;
                std::memcpy(&count, bytes.data(), sizeof(count));
                Rays = count;
                Available.push_back(std::move(Pending.front()));
                Pending.pop_front();
            }
            auto& buffers = Pending.emplace_back();
            if (!Available.empty())
            {
                buffers = std::move(Available.back());
                Available.pop_back();
            }
            buffers.Serial = serial;
            if (!buffers.Readback)
                buffers.Readback =
                    device.CreateBuffer({4, RH::BufferUsage::CopyDestination, RH::MemoryUsage::Readback});
            return buffers;
        }
    };

    RH::Handle<RH::Texture> RayThickness(const std::shared_ptr<RayShadowState>& state)
    {
        return state ? state->Thickness : nullptr;
    }

    void RenderFrame::SelectRayShadows()
    {
        const double start = RenderClockMilliseconds();
        auto&        state = Output.RayShadows;
        auto&        stats = View.RayTracedShadows;
        stats              = {};
        auto&       scene  = View.Scene;
        const auto& cfg    = World.Settings.RayTracedShadows;
        // The screen-space ray mask needs a mesh receiver. Particle-only views
        // consume shadow maps and have no depth samples for this pass.
        if (View.Draws.empty() || !cfg.Enabled || View.Pipeline != "Forward" ||
            View.DebugMode == SceneViewMode::RayTracedInstances ||
            !RayTracingScene::Available(*GetDevice(), World))
        {
            state.reset();
            return;
        }
        if (state && state->World != World.GetIdentity())
            state.reset();
        const auto&                         camera     = scene.sceneCamera;
        const auto                          projection = SceneProjection();
        std::vector<RayShadowState::Choice> choices;
        auto                                add = [&](const auto& light,
                                                      uint32_t    slot,
                                                      int         kind,
                                                      glm::vec3   pos,
                                                      float       range,
                                                      glm::vec4   direction,
                                                      glm::vec4   right,
                                                      glm::vec4   up) {
            if (!light.Shadows.Enabled || light.Shadows.Method != ShadowMethod::RayTraced || light.Intensity <= 0)
                return;
            auto  s     = light.Shadows.Validated();
            float score = std::numeric_limits<float>::infinity();
            if (kind)
            {
                // A narrow spot occupies much less of the screen than its range sphere.
                // Bound its spherical sector by the sphere through the apex and rim.
                float radius = range > 0 ? range : 10000.f;
                auto center = pos;
                if (kind == 2 && direction.w > .70710678f)
                {
                    radius /= 2 * direction.w;
                    center += glm::vec3(direction) * radius;
                }
                const glm::vec4 clip = projection * camera.viewMatrix * glm::vec4(center, 1);
                const glm::vec2 halfSize = glm::abs(glm::vec2(projection[0][0], projection[1][1])) * radius;
                const float     spread   = radius * std::abs(projection[2][3]);
                if (clip.w + spread <= 0 || std::abs(clip.x) > clip.w + spread + halfSize.x ||
                    std::abs(clip.y) > clip.w + spread + halfSize.y || clip.z < -radius * std::abs(projection[2][2]) ||
                    clip.z - clip.w > radius * std::abs(projection[2][2] - projection[2][3]))
                    return;
                const float w    = std::max(.001f, clip.w);
                const auto  span = glm::clamp((glm::vec2(clip) + halfSize) / w, -1.f, 1.f) -
                                   glm::clamp((glm::vec2(clip) - halfSize) / w, -1.f, 1.f);
                score            = span.x * span.y * light.Intensity;
            }
            float size  = kind == 0 ? std::tan(glm::radians(s.AngularRadius)) :
                          kind < 3  ? s.SourceRadius :
                                      std::max(right.w, up.w);
            float limit = cfg.MaxRayDistance > 0 ? cfg.MaxRayDistance : !kind ? 200.f : range > 0 ? range : 1e6f;
            RayShadowLight row {{pos, range}, direction, right, up, {float(kind), size, s.NormalOffset, limit}};
            if (state)
                for (size_t i = 0; i < state->Selected.size(); ++i)
                {
                    const auto& old = state->Selected[i];
                    if (old.Entity != uint64_t(light.EntityID) || old.Light.Settings.x != kind ||
                        (!old.Entity && old.Slot != slot))
                        continue;
                    score *= 1.10f;
                    if (glm::distance(old.Light.PositionRange, row.PositionRange) < .1f &&
                        glm::distance(old.Light.DirectionCone, direction) < .02f &&
                        old.Light.Settings == row.Settings && old.Light.RightWidth == right && old.Light.UpHeight == up)
                        row.History.x = int(i);
                    break;
                }
            choices.push_back({uint64_t(light.EntityID), slot, score, row});
        };
        if (glm::length(scene.dirLight.Dirction) > 1e-6f)
            add(scene.dirLight, 0, 0, {}, 0, {glm::normalize(scene.dirLight.Dirction), 0}, {}, {});
        if (scene.pointLights.empty() && scene.pointLight.Shadows.Enabled)
            scene.pointLights.push_back(scene.pointLight);
        for (uint32_t i = 0; i < scene.pointLights.size() && i < EnginePointLightLimit; ++i)
        {
            auto& l = scene.pointLights[i];
            add(l, 1 + i, 1, l.Position, l.Range, {}, {}, {});
        }
        for (uint32_t i = 0; i < scene.spotLights.size() && i < EngineSpotLightLimit; ++i)
        {
            auto&      l         = scene.spotLights[i];
            const auto direction = glm::length(l.Direction) > 1e-6f ? glm::normalize(l.Direction) : glm::vec3(0, 0, -1);
            add(l,
                257 + i,
                2,
                l.Position,
                l.Range,
                {direction, std::cos(glm::radians(std::clamp(l.OuterConeAngle, .01f, 89.f)))},
                {},
                {});
        }
        for (uint32_t i = 0; i < scene.areaLights.size() && i < EngineAreaLightLimit; ++i)
        {
            auto& l    = scene.areaLights[i];
            bool  disc = l.Shape == AreaLightShape::Disc;
            add(l,
                321 + i,
                disc ? 4 : 3,
                l.Position,
                l.Range,
                {},
                {l.Right, disc ? l.Radius : .5f * l.Width},
                {l.Up, disc ? l.Radius : .5f * l.Height});
        }
        std::stable_sort(choices.begin(), choices.end(), [](const auto& a, const auto& b) {
            return a.Score != b.Score ? a.Score > b.Score : a.Entity < b.Entity;
        });
        stats.Selected  = std::min(cfg.MaxLights, uint32_t(choices.size()));
        stats.Fallbacks = uint32_t(choices.size()) - stats.Selected;
        if (!stats.Selected)
        {
            if (stats.Fallbacks)
                stats.CpuMilliseconds = RenderClockMilliseconds() - start;
            state.reset();
            return;
        }
        choices.resize(stats.Selected);
        if (!state)
            state = std::make_shared<RayShadowState>();
        state->World        = World.GetIdentity();
        state->Selected     = std::move(choices);
        TraceShadows        = true;
        std::vector<Bounds> transparent;
        for (const auto& item : View.MaterialOrder)
        {
            if (item.Text || item.UI || !IsTransparentMaterial(item.Render.AlphaMode) || !item.Render.ReceiveShadows)
                continue;
            const auto& draw = View.Draws[item.DrawIndex];
            if (draw.ReceiveShadows)
                transparent.push_back(draw.HasWorldBounds ? draw.WorldBounds : draw.LocalBounds.Transformed(draw.Transform));
        }
        const auto particles = ParticleRenderFeature::ShadowReceivers(*this);
        const bool needBeams = View.Environment.Fog.Enabled &&
            std::any_of(state->Selected.begin(), state->Selected.end(), [&](const auto& c) {
                return c.Slot >= 257 && c.Slot < 321 && scene.spotLights[c.Slot - 257].Beam.Enabled;
            });
        const auto beams = needBeams ? SelectVisibleSpotBeams(*this) : std::vector<uint32_t>{};
        for (const auto& c : state->Selected)
        {
            stats.LightIDs.push_back(c.Entity);
            RayShadowSlots.push_back(c.Slot);
            if (c.Slot >= 321)
                continue;
            // Area lights currently have no raster shadow map. For punctual lights,
            // test the range against the box, then the spot cone against its bounding sphere.
            auto affects = [&](const Bounds& bounds) {
                if (!c.Slot || !bounds.IsValid())
                    return true;
                const glm::vec3 origin(c.Light.PositionRange);
                const float range = c.Light.PositionRange.w;
                if (range > 0 && glm::distance(origin, glm::clamp(origin, bounds.Min, bounds.Max)) > range)
                    return false;
                if (c.Slot < 257)
                    return true;
                const auto delta = bounds.Center() - origin;
                const float axial = glm::dot(delta, glm::vec3(c.Light.DirectionCone));
                const float radial = std::sqrt(std::max(0.f, glm::dot(delta, delta) - axial * axial));
                const float cosine = c.Light.DirectionCone.w;
                const float sine = std::sqrt(std::max(0.f, 1.f - cosine * cosine));
                return axial * cosine + radial * sine <= 0 ? glm::length(delta) <= bounds.Radius() :
                       radial * cosine - axial * sine <= bounds.Radius();
            };
            const bool glass = std::any_of(transparent.begin(), transparent.end(), affects);
            const bool vfx = std::any_of(particles.begin(), particles.end(), affects);
            const bool fog = View.Environment.Fog.Enabled;
            stats.MapsKeptFog += fog;
            stats.MapsKeptTransparent += glass;
            stats.MapsKeptVfx += vfx;
            const bool needMaps = fog || glass || vfx;
            auto disable = [&](auto& light) {
                light.ContactShadows.Enabled = false;
                if (!needMaps)
                {
                    light.Shadows.Enabled = false;
                    ++stats.MapsSkipped;
                }
            };
            if (!c.Slot)
                disable(scene.dirLight);
            else if (c.Slot < 257)
                disable(scene.pointLights[c.Slot - 1]);
            else
            {
                auto& spot = scene.spotLights[c.Slot - 257];
                disable(spot);
                if (fog && !glass && !vfx && spot.Beam.Enabled)
                {
                    const auto index = c.Slot - 257;
                    if (std::find(beams.begin(), beams.end(), index) != beams.end())
                    {
                        if (spot.Beam.UseShadow && spot.Beam.Intensity > 0)
                            spot.Shadows.Resolution = std::min(spot.Shadows.Resolution, 256u);
                        else
                        {
                            spot.Shadows.Enabled = false;
                            ++stats.MapsSkipped;
                            --stats.MapsKeptFog;
                        }
                    }
                }
            }
        }
        stats.CpuMilliseconds = RenderClockMilliseconds() - start;
    }

    void RenderFrame::BuildRayShadows(RenderGraph& graph)
    {
        using namespace RenderHardware;
        using namespace RayShadowShaders;
        const double         start  = RenderClockMilliseconds();
        auto                 device = GetDevice();
        auto&                s      = *Output.RayShadows;
        auto&                stats  = View.RayTracedShadows;
        const auto&          cfg    = World.Settings.RayTracedShadows;
        RayTracingStatistics tracing;
        // GI already declared the shared TLAS, including any pending BLAS compactions.
        if (!DynamicGI.Grids)
            RayTracingScene::Declare(graph, World, View, Output, device, tracing, true);
        auto        scene = World.RayTracing;
        if (View.RequireRayMaterials && !scene->MaterialHash())
            Complete = false;
        const bool materialsPublished = scene->MaterialsPublished(s.PendingMaterials, RayTracingScene::TraceKind::Shadow);
        if (materialsPublished)
            ++scene->m_Stats.ShadowMaterialResets;
        const auto  size  = View.Viewport;
        TextureDesc desc;
        desc.Width       = size.x;
        desc.Height      = size.y;
        desc.Dimension   = TextureDimension::Texture2DArray;
        const bool thickness = HasSubsurface && !scene->Records().empty() && device->GetRayTracingCapabilities().RayQuery;
        const auto layers = stats.Selected;
        desc.ArrayLayers = layers;
        desc.PixelFormat = Format::R16Float;
        desc.Usage       = RH::TextureUsage::Sampled | RH::TextureUsage::Storage | RH::TextureUsage::CopySource;
        const bool reset = !s.Raw || s.Raw->GetDesc().Width != size.x || s.Raw->GetDesc().Height != size.y ||
                           s.Raw->GetDesc().ArrayLayers != layers || cfg.Denoise != bool(s.History[0]);
        const bool newThickness = thickness && (!s.Thickness || reset);
        if (newThickness || (!thickness && s.Thickness))
        {
            s.Thickness = thickness ? device->CreateTexture(desc) : nullptr;
            auto history = desc;
            history.PixelFormat = Format::R32Uint;
            for (auto& image : s.TransmissionHistory)
                image = thickness && cfg.Denoise ? device->CreateTexture(history) : nullptr;
        }
        if (reset)
        {
            s.Raw            = device->CreateTexture(desc);
            s.Width          = device->CreateTexture(desc);
            desc.PixelFormat = Format::R32Uint;
            for (auto& image : s.History)
                image = cfg.Denoise ? device->CreateTexture(desc) : nullptr;
            desc.PixelFormat = Format::RGBA16Float;
            desc.Dimension   = TextureDimension::Texture2D;
            desc.ArrayLayers = 1;
            for (auto& image : s.Surface)
                image = cfg.Denoise ? device->CreateTexture(desc) : nullptr;
        }
        const uint64_t pixels = uint64_t(size.x) * size.y;
        stats.MaskBytes       = pixels * layers * (thickness ? 6 : 4);
        stats.HistoryBytes    = cfg.Denoise ? pixels * (16 + (thickness ? 16 : 8) * layers) : 0;
        if (!s.Sampler)
        {
            SamplerDesc sd;
            sd.Min = sd.Mag = sd.Mip = Filter::Nearest;
            sd.MaxLod                = 0;
            s.Sampler                = device->CreateSampler(sd);
        }
        std::vector<RayShadowLight> rows;
        // Header followed by the sun, points, spots and area lights in forward order.
        static_assert(EnginePointLightLimit == 256 && EngineSpotLightLimit == 64 && EngineAreaLightLimit == 16);
        std::vector<int> indices(2 + EnginePointLightLimit + EngineSpotLightLimit + EngineAreaLightLimit, -1);
        indices[0] = int(stats.Selected);
        for (auto c : s.Selected)
        {
            indices[1 + c.Slot] = int(rows.size());
            if (reset || materialsPublished || !cfg.Denoise || Output.GetTemporalState().Reset)
                c.Light.History.x = -1;
            rows.push_back(c.Light);
        }
        auto& buffers = s.AcquireBuffers(*device);
        auto  upload  = [&](RH::Handle<RH::Buffer>& buffer, BufferUsage usage, const void* data, size_t bytes) {
            if (!buffer || buffer->GetDesc().Bytes < bytes)
                buffer = device->CreateBuffer({bytes, usage, MemoryUsage::Upload});
            buffer->Write(0, data, bytes);
            return buffer;
        };
        ShadowSlices = upload(buffers.Slices, BufferUsage::Storage | BufferUsage::CopySource,
                              indices.data(), indices.size() * sizeof(int));
        auto lights  = upload(buffers.Lights, BufferUsage::Storage, rows.data(), rows.size() * sizeof(RayShadowLight));
        const uint32_t zero = 0;
        auto counter  = upload(buffers.Counter, BufferUsage::Storage | BufferUsage::CopySource, &zero, sizeof(zero));
        auto readback = buffers.Readback;
        stats.Rays    = s.Rays;
        struct Constants
        {
            glm::mat4  Inverse;
            glm::vec4  Eye;
            glm::ivec4 Params;
        };
        const auto& camera = View.Scene.sceneCamera;
        Constants   pc {glm::inverse(SceneProjection() * camera.viewMatrix),
                        {camera.Position, 1},
                        {int(s.Frame % 4096), int(std::clamp(cfg.SamplesPerPixel, 1u, 4u)), int(thickness), int(cfg.Denoise)}};
        auto transport = ShadowSlices;
        if (thickness)
        {
            // The surface query returns a TLAS index. Translate that directly
            // to the widest scattering channel on this receiver, including
            // material overrides. Sections of a shared entity use its maximum.
            std::unordered_map<uint64_t, float> widths;
            for (const auto& draw : View.Draws)
            {
                if (!draw.Scatter)
                    continue;
                const auto* bindings = GetBindings(draw.Material, false);
                if (!bindings)
                    continue;
                float scale = .001f, anisotropy = 0;
                glm::vec3 radius(1.f);
                for (const auto& slot : bindings->ParameterSlots)
                {
                    const auto* src = bindings->Defaults[slot.Block].Bytes.data() + slot.Offset;
                    if (slot.Name == "SubsurfaceRadius")
                        std::memcpy(&radius.x, src, 3 * sizeof(float));
                    if (slot.Name == "SubsurfaceScale")
                        std::memcpy(&scale, src, sizeof(float));
                    if (slot.Name == "SubsurfaceAnisotropy")
                        std::memcpy(&anisotropy, src, sizeof(float));
                }
                if (draw.Parameters)
                    for (const auto& parameter : *draw.Parameters)
                        if (parameter.Resolved && parameter.RuntimeOverride)
                        {
                            if (parameter.Parameter == "SubsurfaceRadius")
                                radius = glm::vec3(parameter.Value[0], parameter.Value[1], parameter.Value[2]);
                            if (parameter.Parameter == "SubsurfaceScale")
                                scale = float(parameter.Value[0]);
                            if (parameter.Parameter == "SubsurfaceAnisotropy")
                                anisotropy = float(parameter.Value[0]);
                        }
                const float length = std::clamp(std::max({radius.x, radius.y, radius.z}), 0.f, 1.f) *
                                     std::clamp(scale, .0001f, 1.f) / (1.f - std::clamp(anisotropy, -.9f, .9f));
                auto& width = widths[uint64_t(draw.EntityID)];
                width = std::max(width, length);
            }
            std::vector<float> byInstance;
            byInstance.reserve(scene->Records().size());
            for (const auto& record : scene->Records())
            {
                auto it = widths.find((uint64_t(record.EntityHigh) << 32) | record.EntityLow);
                byInstance.push_back(it == widths.end() ? 0.f : it->second);
            }
            if (!byInstance.empty())
                transport = upload(buffers.Transport, BufferUsage::Storage, byInstance.data(), byInstance.size()*sizeof(float));
        }
        auto        depth  = RayDepth ? RayDepth : Output.GetDepth();
        auto        normal = RayNormals ? RayNormals : Output.GetNormalRoughness();
        auto        run    = [&](int                         index,
                                 const char*                 name,

                                 std::vector<BindGroupEntry> entries,
                                 std::vector<uint32_t>       outputs) {
            const bool trace = index < 2;
            entries.push_back({4, lights});
            entries.push_back({5, {}, 0, 0, depth});
            entries.push_back({6, {}, 0, 0, normal});
            BindGroupLayoutDesc   layout;
            std::vector<GraphUse> uses;
            for (auto& e : entries)
            {
                auto type = BindingType::ReadOnlyStorageBuffer;
                if (e.Structure)
                    type = BindingType::AccelerationStructure;
                else if (e.TextureResource)
                {
                    const bool output = std::find(outputs.begin(), outputs.end(), e.Slot) != outputs.end();
                    type              = output ? BindingType::StorageTexture : BindingType::CombinedTextureSampler;
                    if (!output)
                        e.SamplerResource = s.Sampler;
                    else if (e.TextureResource->GetDesc().Dimension == TextureDimension::Texture2D)
                        e.Subresource = TextureSubresource {};
                    auto id = graph.ImportTexture(name, e.TextureResource);
                    if (std::none_of(uses.begin(), uses.end(), [&](const auto& use) {
                            return !use.IsBuffer && use.Texture == id;
                        }))
                        uses.emplace_back(id, output ? GraphAccess::StorageWrite : GraphAccess::SampledRead);
                    if (output)
                        graph.ExportTexture(id);
                }
                else
                {
                    if (e.Slot == 10)
                        type = BindingType::UniformBuffer;
                    if (e.BufferResource == counter)
                        type = BindingType::StorageBuffer;
                    uses.emplace_back(graph.ImportBuffer(name, e.BufferResource),
                                      type == BindingType::UniformBuffer ? GraphAccess::UniformRead :
                                      type == BindingType::StorageBuffer ? GraphAccess::StorageReadWrite :
                                                                           GraphAccess::StorageRead);
                }
                layout.Entries.push_back({e.Slot, type});
            }
            auto& pipeline = s.Pipelines[index];
            if (!pipeline)
            {
                std::vector<Handle<BindGroupLayout>> layouts {device->CreateBindGroupLayout(layout)};
                if (trace && scene->m_Materials)
                    layouts.push_back(View.Assets->GetBindlessMaterialLayout());
                if (trace)
                    pipeline = RayTracingScene::Layout({{}, layouts, sizeof(pc), name});
                else
                {
                    const auto& built = Shaders::ShadowFilters(index - 2).Product();
                    if (auto error = std::get_if<AssetError>(&built))
                        throw std::runtime_error(error->Message);
                    pipeline = device->CreateComputePipeline(
                        {device->CreateShader(std::get<ShaderData>(built)), layouts, sizeof(pc), name});
                }
            }
            auto     group  = device->CreateBindGroup({pipeline->GetDesc().GroupLayouts.front(), entries});
            auto     rt     = trace ? scene->Trace(pipeline,
                                                   RayTracingScene::TraceKind::Shadow,
                                                   device->GetRayTracingCapabilities().RayQuery) :
                                      RayTracingScene::TraceState {};
            if (trace)
                s.PendingMaterials = scene->ProvisionalMaterials(pipeline, RayTracingScene::TraceKind::Shadow, rt);
            uint32_t slices = layers;
            graph.AddPass(name, GraphPassKind::Compute, std::move(uses), [=](RenderGraphContext& c) {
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
                    c.Commands.TraceRays(rt.Table, size.x, size.y, slices);
                else
                    c.Commands.Dispatch((size.x + 7) / 8, (size.y + 7) / 8, slices);
            });
        };
        BindGroupEntry top {0};
        top.Structure = scene->m_Top;
        run(scene->m_Materials ? 1 : 0,
            "Ray traced shadows",

            {top,
             {1, {}, 0, 0, s.Raw},
             {2, scene->m_Table},
             {3, scene->m_Sections},
             {7, {}, 0, 0, s.Width},
             {8, counter},
             // The disabled branch never accesses this descriptor.
             {9, {}, 0, 0, thickness ? s.Thickness : s.Width},
             {11, transport}},
            {1, 7, 9});
        graph.AddPass(
            "Shadow ray count",
            GraphPassKind::Transfer,
            {{graph.ImportBuffer("Ray count", counter), GraphAccess::TransferRead},
             {graph.ImportBuffer("Ray readback", readback), GraphAccess::TransferWrite}},
            [=](RenderGraphContext& c) { c.Commands.CopyBuffer(counter, 0, readback, 0, 4); },
            true);
        ShadowMask = s.Raw;
        if (cfg.Denoise)
        {
            // Velocity excludes projection jitter. Convert the phase delta from pixels to UV.
            struct Reprojection
            {
                glm::mat4 Inverse;
                glm::vec4 Jitter;
            };
            const auto jitter = glm::vec2(Output.GetTemporalState().Jitter);
            const Reprojection data {s.Previous, {(s.PreviousJitter-jitter)/glm::vec2(size),0,0}};
            auto previous = upload(buffers.Previous, BufferUsage::Uniform, &data, sizeof(data));
            s.PreviousJitter = jitter;
            auto k = s.Frame % 2;
            pc.Params.z = 0;
            run(2,
                "Shadow denoise temporal",

                {{0, {}, 0, 0, s.Raw},
                 {1, {}, 0, 0, s.Width},
                 {2, {}, 0, 0, Output.GetVelocity()},
                 {3, {}, 0, 0, s.History[1 - k]},
                 {7, {}, 0, 0, s.Surface[1 - k]},
                 {8, {}, 0, 0, s.History[k]},
                 {9, {}, 0, 0, s.Surface[k]},
                 {10, previous}},
                {8, 9});
            if (thickness)
            {
                // Reuse the shadow reprojection and rejection logic, keeping
                // visibility history intact when a receiver enters the view.
                pc.Params.z = newThickness ? 2 : 1;
                run(2, "Transmission temporal",
                    {{0, {}, 0, 0, s.Thickness},
                     {1, {}, 0, 0, s.Width},
                     {2, {}, 0, 0, Output.GetVelocity()},
                     {3, {}, 0, 0, s.TransmissionHistory[1-k]},
                     {7, {}, 0, 0, s.Surface[1-k]},
                     {8, {}, 0, 0, s.TransmissionHistory[k]},
                     {9, {}, 0, 0, s.Surface[k]},
                     {10, previous}}, {8, 9});
                pc.Params.y = pc.Params.z = 0;
                run(3, "Transmission spatial",
                    {{0, {}, 0, 0, s.Raw},
                     {1, {}, 0, 0, s.TransmissionHistory[k]},
                     {2, {}, 0, 0, s.Thickness}}, {2});
            }
            // Temporal has consumed both trace outputs. Spatial reads history
            // first, then the intermediate in Width, leaving the final mask in Raw.
            for (int i = 0; i < 2; ++i)
            {
                pc.Params.y = int(stats.Selected);
                pc.Params.z = i;
                run(3,
                    "Shadow denoise spatial",

                    {{0, {}, 0, 0, i ? s.Width : s.Raw},
                     {1, {}, 0, 0, s.History[k]},
                     {2, {}, 0, 0, i ? s.Raw : s.Width}},
                    {2});
            }
        }
        ++s.Frame;
        s.Previous = pc.Inverse;
        stats.CpuMilliseconds += RenderClockMilliseconds() - start;
    }

    void RenderFrame::DisplayRayShadows(RenderGraph& graph)
    {
        if (!ShadowMask || View.DebugMode != SceneViewMode::RayTracedShadowMask)
            return;
        using namespace RenderHardware;
        auto  device   = GetDevice();
        auto& s        = *Output.RayShadows;
        auto& pipeline = s.Pipelines[4];
        if (!pipeline)
        {
            const auto& built = Shaders::ShadowFilters(2).Product();
            if (auto error = std::get_if<AssetError>(&built))
                throw std::runtime_error(error->Message);
            auto layout = device->CreateBindGroupLayout(
                {0, {{0, BindingType::CombinedTextureSampler}, {1, BindingType::StorageTexture}}});
            pipeline = device->CreateComputePipeline(
                {device->CreateShader(std::get<ShaderData>(built)), {layout}, 4, "Shadow mask view"});
        }
        auto target  = Output.GetColors().front();
        auto desc    = target->GetDesc();
        desc.Usage   = RH::TextureUsage::Storage | RH::TextureUsage::CopySource;
        auto out     = graph.CreateTexture("Shadow mask view", desc);
        auto mask    = graph.ImportTexture("Ray shadow mask", ShadowMask);
        auto dst     = graph.ImportTexture("SceneColor0", target);
        auto sampler = s.Sampler;
        auto slice   = View.ShadowMaskSlice % View.RayTracedShadows.Selected;
        auto pass =
            graph.AddPass("Shadow mask view",
                          GraphPassKind::Compute,
                          {{mask, GraphAccess::SampledRead}, {out, GraphAccess::StorageWrite}},
                          [=](RenderGraphContext& c) {
                              BindGroupDesc group {pipeline->GetDesc().GroupLayouts.front()};
                              group.Entries = {{0, {}, 0, 0, c.Texture(mask), sampler}, {1, {}, 0, 0, c.Texture(out)}};
                              group.Entries.back().Subresource = TextureSubresource {};
                              c.Commands.BindComputePipeline(pipeline);
                              c.Commands.BindGroup(c.Device.CreateBindGroup(group));
                              c.Commands.PushConstants(0, &slice, 4);
                              c.Commands.Dispatch((desc.Width + 7) / 8, (desc.Height + 7) / 8);
                          });
        if (pass)
            graph.OrderAfter(pass, pass - 1);
        graph.AddPass(
            "Display shadow mask",
            GraphPassKind::Transfer,
            {{out, GraphAccess::TransferRead}, {dst, GraphAccess::TransferWrite}},
            [=](RenderGraphContext& c) { c.Commands.CopyTexture(c.Texture(out), {}, c.Texture(dst)); },
            true);
    }
    std::string ShadowMaskSource()
    {
        return R"(#version 460
layout(local_size_x=8,local_size_y=8) in;
layout(set=0,binding=0) uniform sampler2DArray Mask;
layout(set=0,binding=1,rgba8) uniform writeonly image2D OutputImage;
layout(push_constant) uniform Params { int slice; };
void main() {
    ivec2 p=ivec2(gl_GlobalInvocationID.xy);
    if(any(greaterThanEqual(p,imageSize(OutputImage)))) return;
    float v=texelFetch(Mask,ivec3(p,slice),0).x;
    imageStore(OutputImage,p,vec4(v,v,v,1));
})";
    }
#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::ShadowFilters {3, [](unsigned index) -> Shaders::Source {
        if (index == 2)
            return {"Shadow mask view", {}, {}, ShadowMaskSource()};
        return {"Ray shadow filter", {}, {}, std::string("#version 460\n") + RayShadowShaders::Common +
                                              (index ? RayShadowShaders::Spatial : RayShadowShaders::Temporal)};
    }};
#endif
} // namespace Kans
