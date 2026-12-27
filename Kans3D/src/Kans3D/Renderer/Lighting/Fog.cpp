#include "kspch.h"
#include "Kans3D/Renderer/Shading/MaterialPipeline.h"
#include "Fog.h"
#include <unordered_map>
#include <unordered_set>
#include <shaderc/shaderc.hpp>
#include "Kans3D/Asset/Runtime/EngineShaderText.h"
#include "Kans3D/Asset/Runtime/RuntimeShaderCache.h"
#include "Kans3D/Core/Debug/ApplicationFrameProfile.h"
#include "Kans3D/Core/Hash.h"
#include "Kans3D/Renderer/Passes/ExposureBinding.h"
#include "Kans3D/Renderer/RenderFrame.h"
#include "Kans3D/Renderer/Shading/InternalShader.h"
#include "Kans3D/Renderer/Shading/ShaderFamily.h"
#include "Kans3D/Renderer/Shading/ShaderLibrary.h"
#include "Kans3D/Renderer/Shading/VulkanGlslCompiler.h"
#include "AreaLights.h"
#include "BeamSelection.h"
#include "BeamShaders.h"
#include "ClusterLights.h"
#include "FogInjection.h"
#include "FogMedium.h"
#include "FogShaders.h"
#include "ShadowMaps.h"

namespace Kans
{
    using namespace RenderHardware;
    glm::vec3 FogWindDisplacement(const std::vector<FieldRecord>& fields, double time)
    {
        glm::dvec3 displacement(0);
        if (!std::isfinite(time))
            return {};
        for (const auto& r : fields)
        {
            if (r.Kind.x != uint32_t(FieldType::Wind) || r.Kind.y != uint32_t(FieldShape::Infinite) ||
                !(r.Filter.y & uint32_t(FieldSystem::Particles)))
                continue;
            const auto  direction = glm::vec3(r.DirectionStrength);
            const float length    = glm::length(direction);
            const auto  axis      = glm::quat(r.Rotation.w, r.Rotation.x, r.Rotation.y, r.Rotation.z) *
                                    (length > 1e-6f ? direction / length : glm::vec3(0));
            auto        integral  = [time](double frequency, double phase) {
                const double w = frequency * 6.283185307179586;
                return std::abs(w) < 1e-8 ? time * std::sin(phase) : (std::cos(phase) - std::cos(w * time + phase)) / w;
            };
            displacement += glm::dvec3(axis) *
                            (double(r.DirectionStrength.w) * time + r.NoisePulse.z * integral(r.NoisePulse.w, 0));
            for (int i = 0; i < 3; ++i)
                displacement[i] += r.NoisePulse.x * integral(r.NoisePulse.y, i * 2.094395102393195);
        }
        return glm::vec3(displacement);
    }

    std::vector<ViewFogVolume> SelectFogVolumes(std::vector<ViewFogVolume> volumes, glm::vec3 camera)
    {
        volumes.erase(std::remove_if(volumes.begin(),
                                     volumes.end(),
                                     [](const auto& v) {
                                         float d = glm::determinant(v.Transform);
                                         return !std::isfinite(d) || std::abs(d) < 1e-10f ||
                                                !std::isfinite(v.Medium.Density) || v.Medium.Density <= 0;
                                     }),
                      volumes.end());
        std::sort(volumes.begin(), volumes.end(), [&](const auto& a, const auto& b) {
            auto distance = [&](const auto& v) {
                auto d = glm::vec3(v.Transform[3]) - camera;
                return glm::dot(d, d);
            };
            auto da = distance(a), db = distance(b);
            return da != db ? da < db : uint64_t(a.EntityID) < uint64_t(b.EntityID);
        });
        if (volumes.size() > FogVolumeLimit)
            volumes.resize(FogVolumeLimit);
        return volumes;
    }
    static std::vector<uint32_t> SelectBeams(const std::vector<SpotLight>& lights, glm::vec3 camera,
                                             uint32_t budget, const Frustum* visible)
    {
        std::vector<uint32_t> result;
        for (uint32_t i = 0; i < std::min(lights.size(), size_t(EngineSpotLightLimit)); ++i)
        {
            const auto& l = lights[i];
            const auto  b = l.Beam.Validated();
            if (b.Enabled && l.Intensity > 0 && l.VolumetricScattering > 0 && std::isfinite(l.VolumetricScattering) &&
                b.EffectiveLength(l.Range) > 0 &&
                (!visible || visible->IntersectsSpot(l)) &&
                std::isfinite(glm::dot(l.Position - camera, l.Position - camera)))
                result.push_back(i);
        }
        std::sort(result.begin(), result.end(), [&](uint32_t a, uint32_t b) {
            auto da = glm::dot(lights[a].Position - camera, lights[a].Position - camera);
            auto db = glm::dot(lights[b].Position - camera, lights[b].Position - camera);
            if (da != db)
                return da < db;
            if (lights[a].EntityID != lights[b].EntityID)
                return uint64_t(lights[a].EntityID) < uint64_t(lights[b].EntityID);
            return a < b;
        });
        const auto limit = std::clamp(budget, 16u, SpotBeamLimit);
        if (result.size() > limit)
            result.resize(limit);
        return result;
    }
    std::vector<uint32_t> SelectSpotBeams(const std::vector<SpotLight>& lights, glm::vec3 camera, uint32_t budget)
    {
        return SelectBeams(lights, camera, budget, nullptr);
    }
    std::vector<uint32_t> SelectVisibleSpotBeams(const RenderFrame& frame)
    {
        const auto& scene = frame.View.Scene;
        const auto& camera = scene.sceneCamera;
        const Frustum visible(DeviceProjection(camera.camera.GetProjectionMatrix(),
                                                frame.GetDevice()->GetCoordinateConventions()) * camera.viewMatrix);
        return SelectBeams(scene.spotLights, camera.Position, frame.View.MaxShadowedSpotLights, &visible);
    }
    bool HasSpotBeams(const RenderFrame& frame)
    {
        return frame.View.Environment.Fog.Enabled &&
               !SelectVisibleSpotBeams(frame).empty();
    }
    struct FogLightHistory
    {
        struct Influence
        {
            glm::vec4 PositionRange {0}, DirectionOuter {0};
            bool      operator==(const Influence& b) const
            {
                return PositionRange == b.PositionRange && DirectionOuter == b.DirectionOuter;
            }
        };
        static_assert(sizeof(Influence) == 32); // Two std430 vec4s.
        struct Light
        {
            Influence Bounds;
            glm::vec4 Radiance {0}, AreaRightWidth {0}, AreaUpHeight {0};
            float     Scale = 0, AreaTwoSided = 0;
            UUID      EntityID = 0;
            bool      operator==(const Light& b) const
            {
                return Bounds == b.Bounds && Radiance == b.Radiance && AreaRightWidth == b.AreaRightWidth &&
                       AreaUpHeight == b.AreaUpHeight && Scale == b.Scale && AreaTwoSided == b.AreaTwoSided &&
                       EntityID == b.EntityID;
            }
        };
        struct KeyHash
        {
            size_t operator()(const Influence& bounds) const
            {
                size_t key = 0;
                for (int i = 0; i < 4; ++i)
                {
                    key = Hash::HashCombine(key, std::hash<float> {}(bounds.PositionRange[i]));
                    key = Hash::HashCombine(key, std::hash<float> {}(bounds.DirectionOuter[i]));
                }
                return key;
            }
            size_t operator()(const Light& light) const
            {
                return Hash::HashCombine(uint64_t(light.EntityID), (*this)(light.Bounds));
            }
        };
        std::vector<Light> Lights;
        // Keep the shorter response for a few frames after a light stops or
        // disappears. Otherwise a single edit leaves a long stationary tail.
        std::unordered_map<Influence, unsigned, KeyHash> Changes;
    };
    RenderHardware::Handle<RenderHardware::BindGroupLayout> CreateFogSampleLayout(RenderHardware::Device& device)
    {
        return device.CreateBindGroupLayout(FogLayoutDescription());
    }

    RenderHardware::BindGroupLayoutDesc FogLayoutDescription()
    {
        using namespace RenderHardware;
        return {3, {{0, BindingType::UniformBuffer}, {1, BindingType::CombinedTextureSampler}}};
    }

    namespace
    {
        struct Parameters
        {
            glm::mat4 InverseView, InverseProjection, PreviousVP, PreviousView;
            glm::vec4 Grid, Medium, AlbedoG, Temporal, Noise, Scroll, PreviousDepth;
        };
        struct SampleParameters
        {
            glm::mat4 InverseProjection;
            glm::vec4 RenderSizeJitter, Depth, Start;
        };

        struct LightScales
        {
            glm::vec4 Points[EnginePointLightLimit / 4] {}, Spots[16] {}, Areas[4] {}, Directional {0};
        };
        // A spot is a sector of its range sphere. Test its furthest point along
        // the plane normal, including cones with no distance limit.
        bool ReachesPlane(const FogLightHistory::Influence& light, glm::vec4 plane)
        {
            const float distance = glm::dot(glm::vec3(plane), glm::vec3(light.PositionRange)) + plane.w + 1e-4f;
            if (distance >= 0)
                return true;
            const float range = light.PositionRange.w;
            if (range > 0 && distance < -range)
                return false;
            const float cosine = light.DirectionOuter.w;
            if (cosine <= 0)
                return true;
            const float axial = glm::dot(glm::vec3(plane), glm::vec3(light.DirectionOuter));
            if (axial >= cosine)
                return true;
            const float reach = axial * cosine + std::sqrt(std::max(0.f, (1 - axial * axial) * (1 - cosine * cosine)));
            return reach > 0 && (range <= 0 || distance + range * reach >= 0);
        }

        struct FogClusters
        {
            glm::uvec3 Size;
            glm::vec4  Planes[3][17];
            int        FirstAxis = 0;

            FogClusters(const glm::mat4& view, const glm::mat4& projection, glm::uvec3 grid, float distance) :
                Size(glm::min(grid, glm::uvec3(16, 9, 16)))
            {
                // Match integer cell-to-cluster division in lightResponse. Fog starts
                // at the eye and ends at its own distance, independent of raster clipping.
                const auto rows  = glm::transpose(projection * view);
                const auto depth = -glm::transpose(view)[2];
                // A custom projection may flip the clip W sign within the fog.
                // In that case only depth planes can safely reject a light.
                if (projection[0].w != 0 || projection[1].w != 0 || projection[3].w < 0 ||
                    projection[3].w - distance * projection[2].w < 0)
                {
                    Size.x = Size.y = 1;
                    FirstAxis       = 2;
                }
                for (int axis = FirstAxis; axis < 3; ++axis)
                    for (unsigned i = 0; i <= Size[axis]; ++i)
                    {
                        const float edge  = float((i * grid[axis] + Size[axis] - 1) / Size[axis]);
                        const auto  plane = axis == 2 ?
                                                depth - glm::vec4(0, 0, 0, FogSliceDepth(edge, grid.z, distance)) :
                                                rows[axis] - rows[3] * (2 * edge / grid[axis] - 1);
                        Planes[axis][i]   = plane / glm::length(glm::vec3(plane));
                    }
            }

            bool Intersects(const FogLightHistory::Influence& light) const
            {
                for (int axis = 2; axis >= FirstAxis; --axis)
                    if (!ReachesPlane(light, Planes[axis][0]) || !ReachesPlane(light, -Planes[axis][Size[axis]]))
                        return false;
                return true;
            }
        };

        std::vector<FogLightHistory::Light> FogLights(const SceneInfo&           scene,
                                                      const EngineFrameUniforms& frame,
                                                      const LightScales&         scales,
                                                      const FogClusters&         clusters)
        {
            std::vector<FogLightHistory::Light> lights;
            auto                                add = [&](FogLightHistory::Light light, UUID entity) {
                light.EntityID = entity;
                if (light.Scale != 0 && glm::vec3(light.Radiance) != glm::vec3(0) && clusters.Intersects(light.Bounds))
                    lights.push_back(light);
            };
            auto entityAt = [](const auto& list, size_t i) { return i < list.size() ? list[i].EntityID : UUID(0); };
            if (frame.DirectionalDirection.w > 0)
                add({{{0, 0, 0, 0}, {glm::vec3(frame.DirectionalDirection), 0}},
                     {glm::vec3(frame.DirectionalRadiance), 0},
                     {},
                     {},
                     scales.Directional.x},
                    scene.dirLight.EntityID);
            for (int i = 0; i < std::clamp(int(frame.LightingInfo.x), 0, int(EnginePointUniformLimit)); ++i)
                add({{{glm::vec3(frame.PointPositions[i]), frame.PointRanges[i / 4][i % 4]}, {}},
                     {glm::vec3(frame.PointRadiance[i]), 0},
                     {},
                     {},
                     scales.Points[i / 4][i % 4]},
                    scene.pointLights.empty() ? scene.pointLight.EntityID : entityAt(scene.pointLights, i));
            for (size_t i = EnginePointUniformLimit;
                 i < (std::min)(scene.pointLights.size(), size_t(EnginePointLightLimit));
                 ++i)
            {
                auto point = PackClusterPointLight(scene.pointLights[i]);
                add({{point.PositionRange, {}}, point.Radiance, {}, {}, scales.Points[i / 4][i % 4]},
                    scene.pointLights[i].EntityID);
            }
            for (int i = 0; i < std::clamp(int(frame.LightingInfo.z), 0, int(EngineSpotLightLimit)); ++i)
                add({{frame.SpotPositionRange[i], frame.SpotDirectionOuter[i]},
                     frame.SpotRadianceInner[i],
                     {},
                     {},
                     scales.Spots[i / 4][i % 4]},
                    entityAt(scene.spotLights, i));
            for (int i = 0; i < std::clamp(int(frame.LightingInfo.w), 0, int(EngineAreaLightLimit)); ++i)
                add({{frame.AreaPositionRange[i], {}},
                     frame.AreaRadiance[i],
                     frame.AreaRightWidth[i],
                     frame.AreaUpHeight[i],
                     scales.Areas[i / 4][i % 4],
                     frame.AreaScales[i].z},
                    entityAt(scene.areaLights, i));
            return lights;
        }
        void MarkLightChanges(FogLightHistory& history, const std::vector<FogLightHistory::Light>& current)
        {
            // Match effective inputs and entity IDs across slot reordering.
            if (history.Lights == current)
                return;
            constexpr unsigned responseFrames = 5;
            using Lights = std::unordered_multiset<FogLightHistory::Light, FogLightHistory::KeyHash>;
            Lights unmatched(history.Lights.begin(), history.Lights.end());
            for (const auto& light : current)
            {
                const auto match = unmatched.find(light);
                if (match == unmatched.end())
                    history.Changes[light.Bounds] = responseFrames;
                else
                    unmatched.erase(match);
            }
            for (const auto& light : unmatched)
                history.Changes[light.Bounds] = responseFrames;
        }

        struct FogChanges
        {
            std::vector<FogLightHistory::Influence> Lights;
            std::vector<uint32_t>                   Indices;
            bool                                    Global = false;
        };
        FogChanges ClusterChanges(FogLightHistory& history, const FogClusters& clusters)
        {
            FogChanges result;
            auto&      recent = history.Changes;
            if (recent.empty())
                return result;

            // A sun edit already requests the maximum response in every cell.
            result.Global = std::any_of(recent.begin(), recent.end(), [](const auto& entry) {
                return entry.first.PositionRange.w <= 0 && entry.first.DirectionOuter.w == 0;
            });
            const auto                         size = clusters.Size;
            std::vector<std::vector<uint32_t>> lists;
            for (auto it = recent.begin(); it != recent.end();)
            {
                const auto light = it->first;
                if (--it->second == 0)
                    it = recent.erase(it);
                else
                    ++it;
                // Retained bounds can leave the fog when the camera moves.
                if (result.Global || !clusters.Intersects(light))
                    continue;
                glm::uvec3 start(0), end(size);
                for (int axis = clusters.FirstAxis; axis < 3; ++axis)
                {
                    const auto& cuts = clusters.Planes[axis];
                    while (start[axis] + 1 < end[axis] && !ReachesPlane(light, -cuts[start[axis] + 1]))
                        ++start[axis];
                    while (end[axis] > start[axis] + 1 && !ReachesPlane(light, cuts[end[axis] - 1]))
                        --end[axis];
                }
                if (lists.empty())
                    lists.resize(size.x * size.y * size.z);
                const auto index = uint32_t(result.Lights.size());
                result.Lights.push_back(light);
                for (auto z = start.z; z < end.z; ++z)
                    for (auto y = start.y; y < end.y; ++y)
                        for (auto x = start.x; x < end.x; ++x)
                            lists[(z * size.y + y) * size.x + x].push_back(index);
            }
            if (!lists.empty())
            {
                // Each adjacent pair of offsets delimits a cluster's list.
                auto& indices = result.Indices;
                indices.resize(lists.size() + 1);
                for (size_t i = 0; i < lists.size(); ++i)
                {
                    indices[i] = uint32_t(indices.size());
                    indices.insert(indices.end(), lists[i].begin(), lists[i].end());
                }
                indices[lists.size()] = uint32_t(indices.size());
            }
            return result;
        }
        template<class T>
        Handle<RenderHardware::Buffer> Upload(Device& device, const T& value, bool writable = false)
        {
            auto buffer =
                device.CreateBuffer({sizeof(value),
                                     writable ? BufferUsage::Uniform | BufferUsage::Storage : BufferUsage::Uniform,
                                     MemoryUsage::Upload});
            buffer->Write(0, &value, sizeof(value));
            return buffer;
        }
        template<class T>
        BindGroupEntry LightingUniform(RenderFrame& frame, uint32_t slot, const T& value, bool reuseArena)
        {
            if (!reuseArena)
                return {slot, Upload(*frame.GetDevice(), value)};
            const auto range = frame.AllocateUniforms(sizeof(value));
            range.Buffer->Write(range.Offset, &value, sizeof(value));
            return {slot, range.Buffer, range.Offset, sizeof(value)};
        }
        TextureDesc GridDescription(glm::uvec3 size)
        {
            TextureDesc d;
            d.Dimension   = TextureDimension::Texture3D;
            d.Width       = size.x;
            d.Height      = size.y;
            d.Depth       = size.z;
            d.PixelFormat = Format::RGBA16Float;
            d.Usage       = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::Storage |
                            RenderHardware::TextureUsage::CopySource;
            return d;
        }
        Handle<BindGroupLayout> CreateLightingLayout(Device& device, bool volumes = false)
        {
            BindGroupLayoutDesc engine {0,
                                        {{0, BindingType::UniformBuffer},
                                         {1, BindingType::UniformBuffer},
                                         {2, BindingType::CombinedTextureSampler}}};
            for (uint32_t slot : {5u, 6u, 7u, 8u, 9u, 10u, 15u, 16u, 17u})
                engine.Entries.push_back({slot, BindingType::CombinedTextureSampler});
            for (uint32_t slot :
                 {3u, 4u, 18u, 19u, 20u, 21u, 22u, 23u, 24u, 25u, 26u, 27u, 28u, 29u, 30u, 31u, 32u, 33u, 34u, 35u})
                engine.Entries.push_back({slot, BindingType::CombinedTextureSampler});
            engine.Entries.push_back({uint32_t(EngineBinding::ClusterLights), BindingType::ReadOnlyStorageBuffer});
            if (volumes)
            {
                engine.Entries.push_back({uint32_t(EngineBinding::IrradianceVolumes), BindingType::ReadOnlyStorageBuffer});
                for (uint32_t slot = uint32_t(EngineBinding::VolumeTextures); slot < uint32_t(EngineBinding::ShadowMask); ++slot)
                    engine.Entries.push_back({slot, BindingType::CombinedTextureSampler});
            }
            return device.CreateBindGroupLayout(engine);
        }
        void InitializeLightingInputs(Device& device, FogState& state)
        {
            if (state.EngineLayout)
                return;
            SamplerDesc linear;
            linear.U = linear.V = linear.W = AddressMode::ClampToEdge;
            state.Linear                   = device.CreateSampler(linear);
            state.EngineLayout             = CreateLightingLayout(device);
        }
        void Initialize(Device& device, FogState& state)
        {
            InitializeLightingInputs(device, state);
            state.SampleLayout = CreateFogSampleLayout(device);

            for (unsigned i = 0; i < 4; ++i)
            {
                const auto& data = Shaders::Froxel(i).Product();
                if (auto e = std::get_if<AssetError>(&data))
                    throw std::runtime_error(e->Message);
                auto                shader = device.CreateShader(std::get<ShaderData>(data));
                BindGroupLayoutDesc layout {1, {{0, BindingType::UniformBuffer}}};
                for (unsigned b = 1; b <= (i == 3 ? 2u : 3u); ++b)
                {
                    auto type = (i == 0 && b == 1) || (i == 1 && b == 2) || (i == 2 && b == 3) || (i == 3 && b == 2) ?
                                    BindingType::StorageTexture :
                                ((i == 0 || i == 1) && b == 3) ? BindingType::UniformBuffer :
                                                                 BindingType::CombinedTextureSampler;
                    layout.Entries.push_back({b, type});
                }
                if (i == 1)
                {
                    layout.Entries.push_back({4, BindingType::CombinedTextureSampler});
                    layout.Entries.push_back({5, BindingType::UniformBuffer});
                }
                if (i == 2)
                {
                    layout.Entries.push_back({4, BindingType::ReadOnlyStorageBuffer});
                    layout.Entries.push_back({5, BindingType::ReadOnlyStorageBuffer});
                }
                state.ComputeLayouts[i] = device.CreateBindGroupLayout(layout);
                std::vector<Handle<BindGroupLayout>> groups {state.ComputeLayouts[i]};
                if (i == 1)
                    groups.insert(groups.begin(), CreateLightingLayout(device, true));
                state.ComputePipelines[i] =
                    device.CreateComputePipeline({shader, groups, 0, "Froxel fog " + std::to_string(i)});
            }
            FogMedium::CreateNoise(device, state);
        }
        Handle<BindGroupLayout> BeamLightingLayout(Device& device)
        {
            static std::map<const Device*, std::weak_ptr<BindGroupLayout>> cache;
            if (auto layout = cache[&device].lock())
                return layout;
            auto layout    = device.CreateBindGroupLayout({0,
                                                           {{0, BindingType::UniformBuffer},
                                                            {15, BindingType::CombinedTextureSampler},
                                                            {16, BindingType::CombinedTextureSampler}}});
            cache[&device] = layout;
            return layout;
        }
        Handle<BindGroup> LightingGroup(RenderFrame&        frame,
                                        FogState&           state,
                                        const Parameters&   p,
                                        EngineFrameUniforms ef,
                                        bool                beam       = false,
                                        bool                reuseArena = false, bool volumes = false)
        {
            auto device           = frame.GetDevice();
            ef.View               = glm::inverse(p.InverseView);
            ef.Projection         = glm::inverse(p.InverseProjection);
            ef.ViewProjection     = ef.Projection * ef.View;
            ef.InverseView        = p.InverseView;
            ef.InverseProjection  = p.InverseProjection;
            const float angle     = glm::radians(frame.View.Environment.Rotation);
            ef.EnvironmentInfo    = {frame.View.EnvironmentMaps.IrradianceMap ? frame.View.Environment.DiffuseIntensity : 0.f,
                                     frame.View.Environment.SpecularIntensity,
                                     std::cos(angle),
                                     std::sin(angle)};
            auto          shadows = frame.View.Shadows ? frame.View.Shadows :
                                    frame.Assets()     ? frame.Assets()->GetShadowFallback() :
                                                         CreateShadowFallback(*device);
            if (beam)
                return device->CreateBindGroup({BeamLightingLayout(*device),
                                                {{0, Upload(*device, ef)},
                                                 {15, {}, 0, 0, shadows->Spots, shadows->Compare},
                                                 {16, {}, 0, 0, shadows->Cookies, shadows->CookieSampler}}});
            auto          env = frame.GetMaterialEnvironment();
            BindGroupDesc group;
            group.Layout = volumes ? state.ComputePipelines[1]->GetDesc().GroupLayouts[0] : state.EngineLayout;
            group.Entries = {LightingUniform(frame, 0, ef, reuseArena),
                             LightingUniform(frame, 1, EngineObjectUniforms {}, reuseArena),
                             {2, {}, 0, 0, env[0], state.Linear}};
            if ((!frame.ClusterLights || (volumes && !frame.View.VolumeList)) && !state.EmptyClusterLights)
                state.EmptyClusterLights = CreateEmptyClusterLights(*device);
            group.Entries.push_back({uint32_t(EngineBinding::ClusterLights),
                                     frame.ClusterLights ? frame.ClusterLights : state.EmptyClusterLights});
            for (uint32_t slot : {5u, 6u, 7u, 8u, 9u, 10u, 15u, 16u, 17u})
                group.Entries.push_back({slot,
                                         {},
                                         0,
                                         0,
                                         slot == 16 ? shadows->Cookies :
                                         slot >= 15 ? shadows->Spots :
                                         slot <= 6  ? shadows->Directional :
                                                      shadows->Points[slot - 7],
                                         slot == 16              ? shadows->CookieSampler :
                                         slot == 6 || slot == 17 ? shadows->Raw :
                                                                   shadows->Compare});
            group.Entries.push_back({3, {}, 0, 0, env[1], state.Linear});
            group.Entries.push_back({4, {}, 0, 0, env[2], state.Linear});
            auto area = frame.View.AreaLighting ? frame.View.AreaLighting :
                        frame.Assets()          ? frame.Assets()->GetAreaLightFallback() :
                                                  CreateAreaLightFallback(*device);
            group.Entries.push_back({18, {}, 0, 0, area->Matrix, area->Sampler});
            group.Entries.push_back({19, {}, 0, 0, area->Amplitude, area->Sampler});
            for (uint32_t i = 0; i < EngineAreaLightLimit; ++i)
                group.Entries.push_back({20 + i, {}, 0, 0, area->Sources[i], area->Sampler});
            if (volumes)
            {
                group.Entries.push_back({uint32_t(EngineBinding::IrradianceVolumes),
                                         frame.View.VolumeList ? frame.View.VolumeList : state.EmptyClusterLights});
                uint32_t slot = uint32_t(EngineBinding::VolumeTextures);
                for (const auto& image : frame.View.VolumeTextures)
                    group.Entries.push_back({slot++, {}, 0, 0, image ? image : state.Noise, state.Linear});
            }
            return device->CreateBindGroup(group);
        }

        void ReadFogLightingInputs(RenderGraph& graph, RenderFrame& frame, std::vector<GraphUse>& uses)
        {
            ReadClusterLights(graph, frame, uses);
            const auto sampled = [&](const Handle<RenderHardware::Texture>& image) {
                if (!image)
                    return;
                const auto id = graph.ImportTexture("Fog light input", image);
                if (std::none_of(
                        uses.begin(), uses.end(), [&](const auto& use) { return !use.IsBuffer && use.Texture == id; }))
                    uses.push_back({id, GraphAccess::SampledRead});
            };
            for (auto image : frame.GetMaterialEnvironment())
                sampled(image);
            if (frame.View.Shadows)
            {
                const auto& s = *frame.View.Shadows;
                for (auto image :
                     {s.Directional, s.Spots, s.Cookies, s.Points[0], s.Points[1], s.Points[2], s.Points[3]})
                    sampled(image);
            }
        }
    } // namespace

    Handle<ComputePipeline> Renderer::GetParticleLightingPipeline()
    {
        if (!m_ParticleLightingPipeline)
        {
            const auto& data = Shaders::ParticleLighting().Product();
            if (auto error = std::get_if<AssetError>(&data))
                throw std::runtime_error(error->Message);
            auto layout = m_Device->CreateBindGroupLayout({1,
                                                           {{0, BindingType::UniformBuffer},
                                                            {1, BindingType::StorageTexture},
                                                            {2, BindingType::StorageTexture},
                                                            {3, BindingType::StorageTexture}}});
            m_ParticleLightingPipeline =
                m_Device->CreateComputePipeline({m_Device->CreateShader(std::get<ShaderData>(data)),
                                                 {CreateLightingLayout(*m_Device), layout},
                                                 0,
                                                 "Particle lighting volume"});
        }
        return m_ParticleLightingPipeline;
    }

    ParticleLightingVolume BuildParticleLightingVolume(RenderGraph& graph, RenderFrame& frame, bool receiveShadows)
    {
        auto& storage = frame.Output.GetFogStorage();
        if (!storage)
            storage = std::make_shared<FogState>();
        auto& state = *storage;
        InitializeLightingInputs(*frame.GetDevice(), state);
        auto pipeline = frame.Services.GetParticleLightingPipeline();
        // The volume uses centered samples and spans the camera depth range. Fog's jittered,
        // density-gated samples and phase-weighted beam contributions cannot be reused as incident light.
        const glm::uvec3 size {glm::max((frame.View.Viewport + 23u) / 24u, glm::uvec2(12, 8)), 64};
        Parameters       p {};
        p.InverseView       = glm::inverse(frame.View.Scene.sceneCamera.viewMatrix);
        p.InverseProjection = glm::inverse(frame.SceneProjection());
        const auto front    = p.InverseProjection[3];
        const auto back     = front + p.InverseProjection[2];
        const auto start    = (std::min)(0.f, -front.z / front.w);
        p.Grid              = {glm::vec3(size), (std::max)(.1f, -back.z / back.w - start)};
        p.PreviousDepth     = {start, float(receiveShadows), 0, 0};
        auto parameters     = LightingUniform(frame, 0, p, true);
        auto engine         = LightingGroup(
            frame, state, p, frame.View.LightingUniforms.value_or(MakeLightingUniforms(frame.View.Scene)), false, true);
        const auto             desc = GridDescription(size);
        ParticleLightingVolume volume {{graph.CreateTexture("Particle incident diffuse", desc),
                                        graph.CreateTexture("Particle incident specular", desc),
                                        graph.CreateTexture("Particle incident direction", desc)},
                                       state.Linear};
        std::vector<GraphUse>  uses {
            {graph.ImportBuffer("Particle lighting volume parameters", parameters.BufferResource),
             GraphAccess::UniformRead}};
        for (auto id : volume.Textures)
            uses.push_back({id, GraphAccess::StorageWrite});
        ReadFogLightingInputs(graph, frame, uses);
        graph.AddPass(
            "Particle lighting volume",
            GraphPassKind::Compute,
            std::move(uses),
            [parameters, engine, volume, size, storage = frame.UniformStorage, pipeline = std::move(pipeline)](
                auto& c) {
                BindGroupDesc group {pipeline->GetDesc().GroupLayouts[1], {parameters}};
                for (uint32_t i = 0; i < volume.Textures.size(); ++i)
                    group.Entries.push_back({i + 1, {}, 0, 0, c.Texture(volume.Textures[i])});
                c.Commands.Retain(storage);
                c.Commands.BindComputePipeline(pipeline);
                c.Commands.BindGroup(engine);
                c.Commands.BindGroup(c.Device.CreateBindGroup(group));
                c.Commands.Dispatch((size.x + 3) / 4, (size.y + 3) / 4, (size.z + 3) / 4);
            });
        return volume;
    }

    static void PrepareBeamPipelines(RenderFrame& frame, const std::shared_ptr<BeamState>& state)
    {
        if (state->Samples == frame.Samples)
            return;
        auto device = frame.GetDevice();
        const unsigned ms = frame.Samples > 1 ? 1 : 0;
        if (!state->MarchLayout)
        {
            state->MarchLayout   = device->CreateBindGroupLayout({1,
                                                                  {{0, BindingType::UniformBuffer},
                                                                   {2, BindingType::CombinedTextureSampler},
                                                                   {3, BindingType::UniformBuffer},
                                                                   {4, BindingType::UniformBuffer},
                                                                   {5, BindingType::CombinedTextureSampler},
                                                                   {6, BindingType::CombinedTextureSampler},
                                                                   {7, BindingType::CombinedTextureSampler}}});
            state->ResolveLayout = device->CreateBindGroupLayout({1,
                                                                  {{0, BindingType::UniformBuffer},
                                                                   {1, BindingType::CombinedTextureSampler},
                                                                   {2, BindingType::CombinedTextureSampler},
                                                                   {3, BindingType::CombinedTextureSampler}}});
        }
        const auto shader = [&](unsigned index) {
            auto result = Shaders::Beam(index).Create(*device);
            if (auto error = std::get_if<AssetError>(&result))
                throw std::runtime_error(error->Message);
            return std::get<Handle<Shader>>(result);
        };
        if (!state->MarchShader[ms])
        {
            if (auto library = GetShaderLibrary())
                state->MarchShader[ms] = device->CreateShader(LookupShader(
                    *library, ShaderVariantKey({}, {ShaderOperation::Beam, uint32_t(ms)}), "Spot beam", "march"));
            else
                state->MarchShader[ms] = shader(ms);
        }
        if (!state->TemporalShader)
            state->TemporalShader = shader(2);
        if (!state->CompositeShader[ms])
            state->CompositeShader[ms] = shader(3 + ms);
        {
            PipelineDesc pipeline;
            pipeline.Program           = state->MarchShader[ms];
            pipeline.GroupLayouts      = {BeamLightingLayout(*device), state->MarchLayout};
            pipeline.ColorFormats      = {Format::RGBA16Float};
            pipeline.Rasterizer.Cull   = CullMode::None;
            pipeline.PushConstantBytes = 4;
            pipeline.Blends.resize(1);
            auto& blend            = pipeline.Blends[0];
            blend.Enabled          = true;
            blend.SourceColor      = BlendFactor::One;
            blend.DestinationColor = BlendFactor::One;
            blend.SourceAlpha      = BlendFactor::One;
            blend.DestinationAlpha = BlendFactor::Zero;
            state->MarchPipeline = frame.Services.CachedPipeline(pipeline);
        }
        for (bool composite : {false, true})
        {
            PipelineDesc pipeline;
            pipeline.Program         = composite ? state->CompositeShader[ms] : state->TemporalShader;
            pipeline.GroupLayouts    = {state->ResolveLayout};
            pipeline.ColorFormats    = {Format::RGBA16Float};
            pipeline.Rasterizer.Cull = CullMode::None;
            pipeline.Samples         = composite ? frame.Samples : 1;
            pipeline.Blends.resize(1);
            if (composite)
            {
                auto& blend            = pipeline.Blends[0];
                blend.Enabled          = true;
                blend.SourceColor      = BlendFactor::One;
                blend.DestinationColor = BlendFactor::One;
                blend.WriteMask        = 7;
            }
            auto& target = composite ? state->CompositePipeline : state->TemporalPipeline;
            target = frame.Services.CachedPipeline(pipeline);
        }
        state->Samples = frame.Samples;
    }
    void BuildFogPasses(RenderGraph& graph, RenderFrame& frame)
    {
        auto&      storage  = frame.Output.GetFogStorage();
        const auto settings = frame.View.Environment.Fog.Validated();
        if (!settings.Enabled)
        {
            if (storage)
                storage->Valid = false;
            frame.Fog.reset();
            return;
        }
        auto device = frame.GetDevice();
        if (!storage)
            storage = std::make_shared<FogState>();
        if (!storage->SampleLayout)
        {
            Initialize(*device, *storage);
            storage->LightHistory = std::make_shared<FogLightHistory>();
        }
        auto state            = storage;
        frame.Fog             = state;
        // A camera cut can expose a beam without changing the scene's lights.
        if (!state->Beams && !state->PreparedBeams &&
            ((state->World != &frame.World && frame.World.HasAuthoredSpotBeams()) ||
             std::any_of(frame.View.Scene.spotLights.begin(), frame.View.Scene.spotLights.end(),
                         [](const auto& light) { return light.Beam.Enabled; })))
        {
            auto prepared = std::make_shared<BeamState>();
            PrepareBeamPipelines(frame, prepared);
            state->PreparedBeams = std::move(prepared);
        }
        auto       size       = FogGridSize(frame.View.Viewport, settings);
        const auto projection = DeviceProjection(frame.View.Scene.sceneCamera.camera.GetProjectionMatrix(),
                                                 device->GetCoordinateConventions());
        const auto view       = frame.View.Scene.sceneCamera.viewMatrix;
        bool       valid      = state->Valid && state->Size == size && state->World == &frame.World &&
                                state->LastFrame + 1 == frame.Output.GetFrameNumber() && !frame.View.CameraCut;
        if (state->Beams && !valid)
            state->Beams->Valid = false;
        auto       desc       = GridDescription(size);
        if (state->Size != size)
        {
            for (auto& h : state->History)
                h = device->CreateTexture(desc);
            state->Integrated = device->CreateTexture(desc);
            state->Size       = size;
        }
        Parameters p;
        p.InverseView       = glm::inverse(view);
        p.InverseProjection = glm::inverse(projection);
        p.PreviousVP        = state->PreviousProjection * state->PreviousView;
        p.PreviousView      = state->PreviousView;
        p.Grid              = {glm::vec3(size), settings.VolumetricFogDistance};
        auto packed              = FogMedium::Pack(p, settings, frame.View, frame.View.Time);
        auto        volumeBuffer = Upload(*device, packed);
        LightScales scales;
        // Sign encodes shadow sampling without growing the per-light uniform block.
        auto scaleFor = [](const auto& light) {
            const float value = light.VolumetricScattering;
            if (!(value > 0) || !std::isfinite(value))
                return 0.f;
            if constexpr (std::is_base_of_v<ShadowedLightEmission, std::decay_t<decltype(light)>>)
                return light.VolumetricShadow ? value : -value;
            return value;
        };
        const auto& scene    = frame.View.Scene;
        for (size_t i = 0; i < std::min(scene.pointLights.size(), size_t(EnginePointLightLimit)); ++i)
            scales.Points[i / 4][i % 4] = scaleFor(scene.pointLights[i]);
        if (scene.pointLights.empty())
            scales.Points[0][0] = scaleFor(scene.pointLight);
        for (size_t i = 0; i < std::min(scene.spotLights.size(), size_t(EngineSpotLightLimit)); ++i)
            scales.Spots[i / 4][i % 4] = scaleFor(scene.spotLights[i]);
        for (size_t i = 0; i < std::min(scene.areaLights.size(), size_t(EngineAreaLightLimit)); ++i)
            scales.Areas[i / 4][i % 4] = scaleFor(scene.areaLights[i]);
        // Selected spots are replaced completely, including Intensity=0; overflow stays in froxels.
        // Extinction is never removed. Beam intensity scales only the replacement in-scattering.
        for (auto i : SelectVisibleSpotBeams(frame))
            scales.Spots[i / 4][i % 4] = 0;
        scales.Directional.x       = scaleFor(scene.dirLight);
        const auto        lighting = frame.View.LightingUniforms.value_or(MakeLightingUniforms(scene));
        const FogClusters clusters(view, projection, size, settings.VolumetricFogDistance);
        auto              lights = FogLights(scene, lighting, scales, clusters);
        valid                    = valid && settings.HistoryWeight > 0;
        if (valid)
            MarkLightChanges(*state->LightHistory, lights);
        else
            state->LightHistory->Changes.clear();
        state->LightHistory->Lights = std::move(lights);
        auto changes                = ClusterChanges(*state->LightHistory, clusters);
        p.PreviousDepth             = {state->Settings.VolumetricFogDistance, glm::vec3(clusters.Size)};
        const bool stationary       = state->PreviousView == view && state->PreviousProjection == projection &&
                                state->Settings.VolumetricFogDistance == settings.VolumetricFogDistance;
        p.Temporal         = {settings.HistoryWeight,
                      valid ? (stationary ? 2 : 1) : 0,
                      changes.Global ? -1.f : float(changes.Lights.size()),
                      settings.HistoryWeight > 0 ? float(frame.Output.GetFrameNumber() % 1024) : 1024.f};
        auto storageBuffer = [&](const auto& values) {
            const auto bytes  = values.size() * sizeof(values.front());
            auto       buffer = device->CreateBuffer({bytes, BufferUsage::Storage, MemoryUsage::Upload});
            buffer->Write(0, values.data(), bytes);
            return buffer;
        };
        if (changes.Lights.empty())
            changes.Lights.emplace_back(); // Empty storage bindings still need a buffer.
        auto changedLights = storageBuffer(changes.Lights);
        auto changeLists   = changes.Indices.empty() ? changedLights : storageBuffer(changes.Indices);
        auto uniform       = Upload(*device, p);
        auto lightBuffer   = Upload(*device, scales);
        auto engine      = LightingGroup(frame, *state, p, lighting, false, false, true);
        if (HasSpotBeams(frame))
        {
            state->VolumeUniforms = volumeBuffer;
            state->BeamLighting   = LightingGroup(frame, *state, p, lighting, true);
        }
        else if (state->Beams)
            state->Beams->Valid = false;
        const auto media       = graph.CreateTexture("Fog media sigma_s sigma_t", desc),
                   raw         = graph.CreateTexture("Fog lit scattering", desc);
        unsigned   parity      = unsigned(frame.Output.GetFrameNumber() & 1);
        const auto history     = graph.ImportTexture("Fog previous scattering", state->History[1 - parity]);
        const auto filtered    = graph.ImportTexture("Fog temporal scattering", state->History[parity]);
        const auto integrated  = graph.ImportTexture("Fog integrated scattering transmittance", state->Integrated);
        const auto noise       = graph.ImportTexture("Fog tiled density noise", state->Noise);
        // The first frame has no sampled history. Bind current raw data in its place to avoid reading an undefined
        // image.
        auto add = [&](unsigned                                       stage,
                       std::string                                    name,
                       std::vector<GraphUse>                          uses,
                       std::vector<std::pair<unsigned, GraphTexture>> images) {
            uses.push_back({graph.ImportBuffer("Fog parameters", uniform), GraphAccess::UniformRead});
            const auto pass =
                graph.AddPass(std::move(name),
                              GraphPassKind::Compute,
                              std::move(uses),
                              [state,
                               uniform,
                               volumeBuffer,
                               lightBuffer,
                               changedLights,
                               changeLists,
                               engine,
                               stage,
                               images,
                               size](auto& c) {
                                  BindGroupDesc group;
                                  group.Layout  = state->ComputeLayouts[stage];
                                  group.Entries = {{0, uniform}};
                                  for (auto [binding, id] : images)
                                      group.Entries.push_back({binding,
                                                               {},
                                                               0,
                                                               0,
                                                               c.Texture(id),
                                                               binding == (stage == 0 ? 1u :
                                                                           stage == 2 ? 3u :
                                                                                        2u) ?
                                                                   Handle<Sampler> {} :
                                                               stage == 0 || (stage == 1 && binding == 4) ?
                                                                   state->NoiseSampler :
                                                                   state->Linear});
                                  if (stage < 2)
                                      group.Entries.push_back({3, stage == 0 ? volumeBuffer : lightBuffer});
                                  if (stage == 1)
                                      group.Entries.push_back({5, volumeBuffer});
                                  if (stage == 2)
                                  {
                                      group.Entries.push_back({4, changedLights});
                                      group.Entries.push_back({5, changeLists});
                                  }
                                  c.Commands.BindComputePipeline(state->ComputePipelines[stage]);
                                  if (stage == 1)
                                      c.Commands.BindGroup(engine);
                                  c.Commands.BindGroup(c.Device.CreateBindGroup(group));
                                  const uint32_t tile = stage == 3 ? 8 : 4;
                                  c.Commands.Dispatch((size.x + tile - 1) / tile,
                                                      (size.y + tile - 1) / tile,
                                                      stage == 3 ? 1 : (size.z + 3) / 4);
                              });
            if (pass)
                graph.OrderAfter(pass, pass - 1);
        };
        add(0,
            "Fog media",
            {{media, GraphAccess::StorageWrite},
             {noise, GraphAccess::SampledRead},
             {graph.ImportBuffer("Fog volumes", volumeBuffer), GraphAccess::UniformRead}},
            {{1, media}, {2, noise}});
        frame.FogGrid = {media,
                         raw,
                         filtered,
                         integrated,
                         size,
                         p.InverseView,
                         p.InverseProjection,
                         settings.VolumetricFogDistance,
                         uint32_t(p.Temporal.w)};
        if (frame.View.InjectFogDensity)
            frame.View.InjectFogDensity(graph, frame.FogGrid);
        const auto sources = CollectFogInjectionSources(frame);
        if (!sources.empty())
            frame.FogGrid.Injected = AddFogInjection(graph, *device, frame.FogGrid, sources, state->Injection);
        if (HasSpotBeams(frame))
        {
            auto beamParameters              = p;
            // Screen-space beams accumulate independently of the froxel history.
            beamParameters.Temporal.w        = float(frame.Output.GetFrameNumber() % 1024);
            beamParameters.InverseProjection = glm::inverse(frame.SceneProjection());
            const auto jitter                = frame.Output.GetJitter() / glm::vec2(frame.View.Viewport);
            beamParameters.PreviousDepth.y   = jitter.x;
            beamParameters.PreviousDepth.z   = jitter.y;
            beamParameters.PreviousDepth.w   = frame.FogGrid.Injected != uint32_t(-1) ? 1 : 0;
            state->BeamParameters            = Upload(*device, beamParameters);
        }
        std::vector<GraphUse> lightingUses {
            {media, GraphAccess::SampledRead},
            {noise, GraphAccess::SampledRead},
            {graph.ImportBuffer("Fog volumes", volumeBuffer), GraphAccess::UniformRead},
            {raw, GraphAccess::StorageWrite},
            {graph.ImportBuffer("Fog light scales", lightBuffer), GraphAccess::UniformRead}};
        ReadFogLightingInputs(graph, frame, lightingUses);
        if (frame.View.VolumeList)
        {
            lightingUses.push_back({graph.ImportBuffer("Irradiance volumes", frame.View.VolumeList), GraphAccess::StorageRead});
            for (const auto& image : frame.View.VolumeTextures)
                if (image)
                    lightingUses.push_back({graph.ImportTexture("Irradiance volume", image), GraphAccess::SampledRead});
        }
        add(1, "Fog lighting", std::move(lightingUses), {{1, media}, {2, raw}, {4, noise}});
        std::vector<GraphUse> temporalUses {
            {raw, GraphAccess::SampledRead},
            {filtered, GraphAccess::StorageWrite},
            {graph.ImportBuffer("Fog changed lights", changedLights), GraphAccess::StorageRead}};
        if (changeLists != changedLights)
            temporalUses.push_back({graph.ImportBuffer("Fog change lists", changeLists), GraphAccess::StorageRead});
        if (valid)
            temporalUses.push_back({history, GraphAccess::SampledRead});
        add(2, "Fog temporal", std::move(temporalUses), {{1, raw}, {2, valid ? history : raw}, {3, filtered}});
        add(3,
            "Fog integrate",
            {{filtered, GraphAccess::SampledRead}, {integrated, GraphAccess::StorageWrite}},
            {{1, filtered}, {2, integrated}});
        graph.ExportTexture(filtered);
        graph.ExportTexture(integrated);
        SampleParameters sample {glm::inverse(frame.SceneProjection()),
                                 {glm::vec2(frame.View.Viewport), frame.Output.GetJitter()},
                                 {settings.VolumetricFogDistance,
                                  float(size.z),
                                  ToneMappingPass::EffectiveExposure(frame.View.GetPostProcessSettings().Exposure),
                                  float(frame.View.GetPostProcessSettings().ToneMapping)},
                                 {settings.StartDistance, 0, 0, 0}};
        state->SampleUniforms = Upload(*device, sample, bool(frame.View.GPUExposure));
        state->SampleGroup    = device->CreateBindGroup(
            {state->SampleLayout, {{0, state->SampleUniforms}, {1, {}, 0, 0, state->Integrated, state->Linear}}});
        state->World              = &frame.World;
        state->Settings           = settings;
        state->PreviousView       = view;
        state->PreviousProjection = projection;
        state->RenderSize         = frame.View.Viewport;
        state->LastFrame          = frame.Output.GetFrameNumber();
        state->Valid              = true;
    }
    void BuildSpotBeamPasses(RenderGraph& graph, RenderFrame& frame)
    {
        if (!frame.Fog || !HasSpotBeams(frame))
            return;
        auto fog    = frame.Fog;
        auto device = frame.GetDevice();
        if (!fog->Beams)
            fog->Beams = fog->PreparedBeams ? std::move(fog->PreparedBeams) : std::make_shared<BeamState>();
        PrepareBeamPipelines(frame, fog->Beams);
        auto       state    = fog->Beams;
        const auto selected = SelectVisibleSpotBeams(frame);
        const auto full     = frame.View.Viewport;
        const auto size     = frame.View.BeamHalfResolution ? glm::max((full + 1u) / 2u, glm::uvec2(1)) : full;
        struct PackedBeam
        {
            glm::vec4 IndexLengthScaleSamples {0}, FadesFlags {0};
        };
        struct BeamParameters
        {
            std::array<PackedBeam, SpotBeamLimit> Lights;
            glm::vec4                             RenderSize;
        };
        BeamParameters                     packed {};
        std::array<Scissor, SpotBeamLimit> bounds;
        auto       lighting = frame.View.LightingUniforms.value_or(MakeLightingUniforms(frame.View.Scene));
        const auto vp       = frame.SceneProjection() * frame.View.Scene.sceneCamera.viewMatrix;
        packed.RenderSize   = {glm::vec2(size), glm::vec2(full)};
        for (size_t n = 0; n < selected.size(); ++n)
        {
            const auto  i     = selected[n];
            const auto& l     = frame.View.Scene.spotLights[i];
            const auto  b     = l.Beam.Validated();
            const float scale = std::isfinite(l.VolumetricScattering) ? std::max(0.f, l.VolumetricScattering) : 0;
            packed.Lights[n].IndexLengthScaleSamples = {
                float(i), b.EffectiveLength(l.Range), b.Intensity * scale, float(b.Samples)};
            packed.Lights[n].FadesFlags = {b.StartFade, b.EndFade, b.UseShadow && l.VolumetricShadow ? 1 : 0, b.UseCookie ? 1 : 0};
            bounds[n]                   = {0, 0, size.x, size.y};
            if (n > 0)
            {
                const float length = b.EffectiveLength(l.Range);
                const auto  axis   = glm::vec3(lighting.SpotDirectionOuter[i]);
                const float radius = length * std::tan(std::acos(lighting.SpotDirectionOuter[i].w));
                const auto  end    = l.Position + axis * length;
                const auto  lower  = glm::min(l.Position, end - glm::vec3(radius));
                const auto  upper  = glm::max(l.Position, end + glm::vec3(radius));
                glm::vec2   lo(1), hi(0);
                bool        crossesCamera = false;
                for (unsigned corner = 0; corner < 8; ++corner)
                {
                    const glm::vec3 p(
                        corner & 1 ? upper.x : lower.x, corner & 2 ? upper.y : lower.y, corner & 4 ? upper.z : lower.z);
                    const auto clip = vp * glm::vec4(p, 1);
                    if (clip.w <= 1e-5f)
                    {
                        crossesCamera = true;
                        break;
                    }
                    const auto uv = glm::vec2(clip) / clip.w * .5f + .5f;
                    lo            = glm::min(lo, uv);
                    hi            = glm::max(hi, uv);
                }
                if (!crossesCamera)
                {
                    const auto first = glm::clamp(glm::floor(lo * glm::vec2(size)), glm::vec2(0), glm::vec2(size));
                    const auto last  = glm::clamp(glm::ceil(hi * glm::vec2(size)), glm::vec2(0), glm::vec2(size));
                    bounds[n]        = {
                        int32_t(first.x), int32_t(first.y), uint32_t(last.x - first.x), uint32_t(last.y - first.y)};
                }
            }
        }
        const unsigned ms           = frame.Samples > 1 ? 1 : 0;
        const auto     shadows      = frame.View.Shadows ? frame.View.Shadows :
                                      frame.Assets()     ? frame.Assets()->GetShadowFallback() :
                                                           CreateShadowFallback(*device);
        const auto     depthSampler = shadows->Raw;
        TextureDesc desc;
        desc.Width       = size.x;
        desc.Height      = size.y;
        desc.PixelFormat = Format::RGBA16Float;
        desc.Usage       = RenderHardware::TextureUsage::RenderTarget | RenderHardware::TextureUsage::Sampled |
                           RenderHardware::TextureUsage::CopySource;
        if (state->Size != size)
        {
            state->Valid = false;
            for (auto& h : state->History)
                h = device->CreateTexture(desc);
            state->Size = size;
        }
        struct ResolveParameters
        {
            glm::mat4 InverseProjection, PreviousFromView, PreviousProjection;
            glm::vec4 Sizes, Temporal;
        };
        const bool valid = state->Valid && state->LastFrame + 1 == frame.Output.GetFrameNumber();
        if (!valid)
            for (auto& light : packed.Lights)
                light.IndexLengthScaleSamples.w *= 2;
        ResolveParameters resolve {glm::inverse(frame.SceneProjection()),
                                   state->PreviousView * glm::inverse(frame.View.Scene.sceneCamera.viewMatrix),
                                   state->PreviousProjection,
                                   {glm::vec2(size), glm::vec2(full)},
                                   {valid ? 1 : 0, .85f, fog->Settings.VolumetricFogDistance, 0}};
        auto beamBuffer = Upload(*device, packed), resolveBuffer = Upload(*device, resolve);
        const auto        current  = graph.CreateTexture("Beam current scattering depth", desc);
        const unsigned    parity   = unsigned(frame.Output.GetFrameNumber() & 1);
        const auto        filtered = graph.ImportTexture("Beam temporal scattering depth", state->History[parity]);
        const auto        history =
            valid ? graph.ImportTexture("Beam previous scattering depth", state->History[1 - parity]) : current;
        const auto depth      = ms ? frame.MSDepth : graph.ImportTexture("SceneDepthStencil", frame.Output.GetDepth());
        const auto hdr        = ms ? frame.MSHDR : graph.ImportTexture("SceneHDR", frame.Output.GetHDR());
        const auto noise      = graph.ImportTexture("Fog tiled density noise", fog->Noise);
        const auto integrated = graph.ImportTexture("Fog integrated scattering transmittance", fog->Integrated);
        const auto injected   = frame.FogGrid.Injected != uint32_t(-1) ? frame.FogGrid.Injected : integrated;
        auto       add        = [&](const char* name, std::vector<GraphUse> uses, RenderGraph::Record record) {
            auto pass = graph.AddPass(name, std::move(uses), std::move(record));
            if (pass)
                graph.OrderAfter(pass, pass - 1);
        };
        std::vector<GraphUse> uses {
            {current, GraphAccess::ColorWrite},
            {depth, GraphAccess::SampledRead},
            {noise, GraphAccess::SampledRead},
            {integrated, GraphAccess::SampledRead},
            {graph.ImportBuffer("Beam lights", beamBuffer), GraphAccess::UniformRead},
            {graph.ImportBuffer("Beam fog parameters", fog->BeamParameters), GraphAccess::UniformRead},
            {graph.ImportBuffer("Beam volumes", fog->VolumeUniforms), GraphAccess::UniformRead}};
        if (injected != integrated)
            uses.push_back({injected, GraphAccess::SampledRead});
        if (frame.View.Shadows)
        {
            const auto& maps = *frame.View.Shadows;
            if (maps.Spots)
                uses.push_back({graph.ImportTexture("Beam spot shadows", maps.Spots), GraphAccess::SampledRead});
            // The empty spot and cookie bindings can both refer to the fallback depth image.
            if (maps.Cookies && maps.Cookies != maps.Spots)
                uses.push_back({graph.ImportTexture("Beam spot cookies", maps.Cookies), GraphAccess::SampledRead});
        }
        add("Beam march", std::move(uses), [=, &frame](auto& c) {
            BindGroupDesc group {state->MarchLayout,
                                 {{0, fog->BeamParameters},
                                  {2, {}, 0, 0, c.Texture(noise), fog->NoiseSampler},
                                  {3, fog->VolumeUniforms},
                                  {4, beamBuffer},
                                  {5, {}, 0, 0, c.Texture(depth), depthSampler},
                                  {6, {}, 0, 0, c.Texture(integrated), fog->Linear},
                                  {7, {}, 0, 0, c.Texture(injected), fog->Linear}}};
            RenderingDesc render;
            render.Colors.push_back({c.Texture(current), {}, LoadOp::Clear});
            c.Commands.BeginRendering(render);
            c.Commands.SetViewport({0, 0, float(size.x), float(size.y)});
            c.Commands.SetScissor({0, 0, size.x, size.y});
            c.Commands.BindPipeline(state->MarchPipeline);
            c.Commands.BindGroup(fog->BeamLighting);
            c.Commands.BindGroup(c.Device.CreateBindGroup(group));
            for (uint32_t i = 0; i < selected.size(); ++i)
            {
                if (!bounds[i].Width || !bounds[i].Height)
                    continue;
                c.Commands.SetScissor(bounds[i]);
                c.Commands.PushConstants(0, &i, sizeof(i));
                c.Commands.Draw(3);
            }
            c.Commands.EndRendering();
        });
        std::vector<GraphUse> temporalUses {
            {current, GraphAccess::SampledRead},
            {filtered, GraphAccess::ColorWrite},
            {graph.ImportBuffer("Beam resolve parameters", resolveBuffer), GraphAccess::UniformRead}};
        if (valid)
            temporalUses.push_back({history, GraphAccess::SampledRead});
        auto recordResolve = [=, &frame](bool composite, auto& c) {
            BindGroupDesc group {state->ResolveLayout,
                                 {{0, resolveBuffer},
                                  {1, {}, 0, 0, c.Texture(composite ? filtered : current), fog->Linear},
                                  {2, {}, 0, 0, c.Texture(composite ? filtered : history), fog->Linear},
                                  {3, {}, 0, 0, c.Texture(depth), depthSampler}}};
            RenderingDesc render;
            render.Colors.push_back(
                {c.Texture(composite ? hdr : filtered), {}, composite ? LoadOp::Load : LoadOp::Clear});
            c.Commands.BeginRendering(render);
            auto extent = composite ? full : size;
            c.Commands.SetViewport({0, 0, float(extent.x), float(extent.y)});
            c.Commands.SetScissor({0, 0, extent.x, extent.y});
            c.Commands.BindPipeline(composite ? state->CompositePipeline : state->TemporalPipeline);
            c.Commands.BindGroup(c.Device.CreateBindGroup(group));
            c.Commands.Draw(3);
            c.Commands.EndRendering();
        };
        add("Beam temporal", std::move(temporalUses), [recordResolve](auto& c) { recordResolve(false, c); });
        add("Beam bilateral composite",
            {{filtered, GraphAccess::SampledRead},
             {depth, GraphAccess::SampledRead},
             {hdr, GraphAccess::ColorReadWrite},
             {graph.ImportBuffer("Beam resolve parameters", resolveBuffer), GraphAccess::UniformRead}},
            [recordResolve](auto& c) { recordResolve(true, c); });
        graph.ExportTexture(filtered);
        state->PreviousView       = frame.View.Scene.sceneCamera.viewMatrix;
        state->PreviousProjection = frame.SceneProjection();
        state->Valid           = true;
        state->LastFrame       = frame.Output.GetFrameNumber();
        frame.DeferToneMapping = frame.PostProcessHDR = true;
    }
    static void AddFogExposurePatch(RenderGraph& graph, RenderFrame& frame, const FogState& state)
    {
        if (!frame.View.GPUExposure)
            return;
        const auto buffer = state.SampleUniforms;
        const auto pass   = graph.AddPass(
            "Fog exposure",
            GraphPassKind::Compute,
            {{graph.ImportTexture("Previous exposure", frame.View.GPUExposure), GraphAccess::SampledRead},
             {graph.ImportBuffer("Fog sample parameters", buffer), GraphAccess::StorageWrite}},
            [&frame, buffer](auto& c) {
                PatchFrameExposure(
                    frame, c.Commands, buffer, 1, 0, offsetof(SampleParameters, Depth) + 2 * sizeof(float));
            },
            true);
        if (pass)
            graph.OrderAfter(pass, pass - 1);
    }

    void AddFogBackground(RenderGraph& graph, RenderFrame& frame)
    {
        if (!frame.Fog)
            return;
        auto       state = frame.Fog;
        const auto hdr   = frame.Samples > 1 && !frame.MSAAResolved ?
                               frame.MSHDR :
                               graph.ImportTexture("SceneHDR", frame.Output.GetHDR());
        if (!frame.PostProcessHDR)
        {
            const auto display = frame.Samples > 1 && !frame.MSAAResolved ?
                                     frame.MSColors[0] :
                                     graph.ImportTexture("SceneColor0", frame.Output.GetColors()[0]);
            auto       pass    = graph.AddPass("Fog HDR prefill",
                                               {{display, GraphAccess::SampledRead}, {hdr, GraphAccess::ColorWrite}},
                                               [&frame](auto& c) {
                                          frame.Services.GetToneMapping().Record(
                                              c.Device,
                                              c.Commands,
                                              frame.Colors()[0],
                                              {frame.HDR()},
                                              frame.View.GetPostProcessSettings().Exposure,
                                              true,
                                              frame.View.GetPostProcessSettings().ToneMapping,
                                              frame.View.GetPostProcessSettings().ColorGrading,
                                              frame.View.Assets &&
                                                      frame.View.GetPostProcessSettings().ColorGrading.LUT.IsValid() ?
                                                  frame.View.Assets->GetTextureResource(
                                                      frame.View.GetPostProcessSettings().ColorGrading.LUT) :
                                                  RenderHardware::Handle<RenderHardware::Texture> {},
                                              frame.View.GPUExposure);
                                               });
            if (pass)
                graph.OrderAfter(pass, pass - 1);
        }
        if (frame.View.HalfResolutionEffects)
        {
            AddFogExposurePatch(graph, frame, *state);
            frame.DeferToneMapping = frame.PostProcessHDR = true;
            return;
        }
        const auto integrated = graph.ImportTexture("Fog integrated scattering transmittance", state->Integrated);
        auto       pass       = graph.AddPass(
            "Fog background",
            {{integrated, GraphAccess::SampledRead}, {hdr, GraphAccess::ColorReadWrite}},
            [state, &frame, hdr](auto& c) {
                static std::map<const Device*, std::weak_ptr<Shader>> cache;
                auto                                                  program = cache[&c.Device].lock();
                if (!program)
                {
                    auto shader = Shaders::FogBackground().Create(c.Device);
                    if (auto e = std::get_if<AssetError>(&shader))
                        throw std::runtime_error(e->Message);
                    program          = std::get<Handle<Shader>>(shader);
                    cache[&c.Device] = program;
                }
                PipelineDesc d;
                d.Program = program;
                // Explicit set numbers allow the RHI to supply empty layouts for 0..2.
                d.GroupLayouts    = {state->SampleLayout};
                d.Samples         = frame.Samples;
                d.ColorFormats    = {Format::RGBA16Float};
                d.Rasterizer.Cull = CullMode::None;
                d.Blends.resize(1);
                auto& b                = d.Blends[0];
                b.Enabled              = true;
                b.SourceColor          = BlendFactor::One;
                b.DestinationColor     = BlendFactor::SourceAlpha;
                b.WriteMask            = 7;
                frame.DeferToneMapping = frame.PostProcessHDR = true;
                RenderingDesc render;
                render.Colors.push_back({c.Texture(hdr), {}, LoadOp::Load});
                PatchFrameExposure(frame,
                                   c.Commands,
                                   state->SampleUniforms,
                                   1,
                                   0,
                                   offsetof(SampleParameters, Depth) + 2 * sizeof(float));
                c.Commands.BeginRendering(render);
                c.Commands.SetViewport({0, 0, float(frame.View.Viewport.x), float(frame.View.Viewport.y)});
                c.Commands.SetScissor({0, 0, frame.View.Viewport.x, frame.View.Viewport.y});
                c.Commands.BindPipeline(frame.Services.CachedPipeline(d));
                c.Commands.BindGroup(state->SampleGroup);
                c.Commands.Draw(3);
                c.Commands.EndRendering();
            });
        if (pass)
            graph.OrderAfter(pass, pass - 1);
        frame.DeferToneMapping = frame.PostProcessHDR = true;
    }
    namespace
    {
        constexpr auto EffectDepthSource   = R"(
#ifdef MS_DEPTH
layout(set=0,binding=0) uniform sampler2DMS fullDepth;
float ReadDepth(ivec2 p) { return texelFetch(fullDepth,p,0).r; }
#else
layout(set=0,binding=0) uniform sampler2D fullDepth;
float ReadDepth(ivec2 p) { return texelFetch(fullDepth,p,0).r; }
#endif
layout(set=0,binding=1,std140) uniform ResolveParameters {
    mat4 inverseProjection;
    vec4 extents;
} params;
ivec2 FullPixel(vec2 uv) {
    return clamp(ivec2(uv*params.extents.xy),ivec2(0),ivec2(params.extents.xy)-1);
}
float LinearDepth(vec2 uv,float depth) {
    vec4 pos=params.inverseProjection*vec4(uv*2-1,depth,1);
    return max(0,-pos.z/max(pos.w,1e-8));
}
)";
        constexpr auto EffectResolveSource = R"(
layout(set=0,binding=2) uniform sampler2D halfEffect;
layout(location=0) out vec4 color;
#ifdef MASKS
layout(set=0,binding=3) uniform sampler2D halfMasks;
layout(location=1) out vec2 masks;
#endif
void main() {
    vec2 uv=gl_FragCoord.xy/params.extents.xy;
    float rawDepth=ReadDepth(ivec2(gl_FragCoord.xy));
    float targetDepth=LinearDepth(uv,rawDepth);
    vec2 q=uv*params.extents.zw-.5, fracCoord=fract(q);
    ivec2 origin=ivec2(floor(q));
    vec4 sum=vec4(0);
    float total=0;
#ifdef MASKS
    vec2 maskSum=vec2(0);
#endif
    for(int y=0;y<2;++y)for(int x=0;x<2;++x) {
        ivec2 tap=clamp(origin+ivec2(x,y),ivec2(0),ivec2(params.extents.zw)-1);
        vec2 tapUV=(vec2(tap)+.5)/params.extents.zw;
        float tapDepth=LinearDepth(tapUV,ReadDepth(FullPixel(tapUV)));
        float weight=(x==0 ? 1-fracCoord.x : fracCoord.x)*(y==0 ? 1-fracCoord.y : fracCoord.y);
        weight*=EffectDepthWeight(tapDepth,targetDepth);
        sum+=texelFetch(halfEffect,tap,0)*weight;
        total+=weight;
#ifdef MASKS
        maskSum+=texelFetch(halfMasks,tap,0).rg*weight;
#endif
    }
#ifdef FOG
    color=total>1e-6 && kans_Fog.start.x==0. ? sum/total : KansFogAtUV(uv,rawDepth);
#else
    color=total>1e-6 ? sum/total : vec4(0);
#endif
#ifdef MASKS
    masks=total>1e-6 ? maskSum/total : vec2(0);
#endif
}
)";
        enum class EffectStage
        {
            Depth,
            FogSample,
            FogResolve,
            ParticleResolve
        };

        void AddEffectPass(RenderGraph& graph,
                           RenderFrame& frame,
                           EffectStage  stage,
                           GraphTexture depth,
                           GraphTexture target,
                           GraphTexture effect = GraphTexture(-1),
                           GraphTexture masks  = GraphTexture(-1))
        {
            const bool  depthOnly        = stage == EffectStage::Depth;
            const bool  fog              = stage == EffectStage::FogSample || stage == EffectStage::FogResolve;
            const bool  resolve          = effect != GraphTexture(-1);
            const bool  temporal         = masks != GraphTexture(-1);
            const bool  multisampleDepth = fog && frame.Samples > 1 && !frame.MSAAResolved;
            const char* name             = depthOnly ? "VFX half-resolution depth" :
                                           !resolve  ? "Fog half-resolution sample" :
                                           fog       ? "Fog depth-aware composite" :
                                                       "VFX depth-aware composite";
            const auto  full             = frame.View.Viewport;
            const auto  halfExtent       = (full + 1u) / 2u;
            const auto  outputExtent     = resolve ? full : halfExtent;
            struct Parameters
            {
                glm::mat4 InverseProjection;
                glm::vec4 Extents;
            };
            const auto parameters =
                Upload(*frame.GetDevice(),
                       Parameters {glm::inverse(frame.SceneProjection()), {glm::vec2(full), glm::vec2(halfExtent)}});
            std::vector<GraphUse> uses {
                {depth, GraphAccess::SampledRead},
                {target,
                 depthOnly ? GraphAccess::DepthWrite :
                 resolve   ? GraphAccess::ColorReadWrite :
                             GraphAccess::ColorWrite},
                {graph.ImportBuffer("Effect depth parameters", parameters), GraphAccess::UniformRead}};
            if (resolve)
                uses.push_back({effect, GraphAccess::SampledRead});
            if (temporal)
            {
                uses.push_back({masks, GraphAccess::SampledRead});
                uses.push_back({frame.TemporalMasks, GraphAccess::ColorReadWrite});
            }
            if (fog)
                uses.push_back({graph.ImportTexture("Fog integrated scattering transmittance", frame.Fog->Integrated),
                                GraphAccess::SampledRead});
            auto pass = graph.AddPass(name, std::move(uses), [=, &frame](auto& c) {
                const auto targetTexture = c.Texture(target);
                const auto flags         = uint32_t(stage) | (multisampleDepth ? 4u : 0u) | (temporal ? 8u : 0u);
                static std::map<std::pair<const Device*, uint32_t>, std::weak_ptr<Shader>> programs;
                auto& cached  = programs[{&c.Device, flags}];
                auto  program = cached.lock();
                if (!program)
                {
                    auto built = Shaders::HalfEffects(depthOnly ? 0u :
                                                      fog       ? 1u + 2 * resolve + multisampleDepth :
                                                                  5u + temporal)
                                     .Create(c.Device);
                    if (auto error = std::get_if<AssetError>(&built))
                        throw std::runtime_error(error->Message);
                    program = std::get<Handle<Shader>>(std::move(built));
                    cached  = program;
                }
                BindGroupLayoutDesc layout;
                layout.Entries = {{0, BindingType::CombinedTextureSampler}, {1, BindingType::UniformBuffer}};
                if (resolve)
                    layout.Entries.push_back({2, BindingType::CombinedTextureSampler});
                if (temporal)
                    layout.Entries.push_back({3, BindingType::CombinedTextureSampler});
                auto          bindings = c.Device.CreateBindGroupLayout(layout);
                auto          sampler  = c.Device.CreateSampler({Filter::Nearest,
                                                                 Filter::Nearest,
                                                                 Filter::Nearest,
                                                                 AddressMode::ClampToEdge,
                                                                 AddressMode::ClampToEdge});
                BindGroupDesc group {bindings, {{0, {}, 0, 0, c.Texture(depth), sampler}, {1, parameters}}};
                if (resolve)
                    group.Entries.push_back({2, {}, 0, 0, c.Texture(effect), sampler});
                if (temporal)
                    group.Entries.push_back({3, {}, 0, 0, c.Texture(masks), sampler});
                PipelineDesc pipeline;
                pipeline.Program      = program;
                pipeline.GroupLayouts = {bindings};
                if (fog)
                    pipeline.GroupLayouts.push_back(frame.Fog->SampleLayout);
                pipeline.Samples         = targetTexture->GetDesc().Samples;
                pipeline.Rasterizer.Cull = CullMode::None;
                RenderingDesc output;
                if (depthOnly)
                {
                    pipeline.HasDepthStencil        = true;
                    pipeline.DepthStencilFormat     = targetTexture->GetDesc().PixelFormat;
                    pipeline.DepthStencil.DepthTest = pipeline.DepthStencil.DepthWrite = true;
                    pipeline.DepthStencil.DepthCompare                                 = CompareOp::Always;
                    output.Depth.Target                                                = targetTexture;
                }
                else
                {
                    output.Colors.push_back({targetTexture, {}, resolve ? LoadOp::Load : LoadOp::Clear});
                    pipeline.ColorFormats.push_back(targetTexture->GetDesc().PixelFormat);
                    BlendState blend;
                    blend.Enabled          = resolve;
                    blend.SourceColor      = BlendFactor::One;
                    blend.DestinationColor = fog ? BlendFactor::SourceAlpha : BlendFactor::OneMinusSourceAlpha;
                    blend.WriteMask        = resolve ? 7 : 15;
                    pipeline.Blends.push_back(blend);
                    if (temporal)
                    {
                        output.Colors.push_back({c.Texture(frame.TemporalMasks), {}, LoadOp::Load});
                        pipeline.ColorFormats.push_back(Format::RG8Unorm);
                        blend.SourceColor = blend.DestinationColor = BlendFactor::One;
                        blend.ColorOp                              = BlendOp::Max;
                        blend.WriteMask                            = 3;
                        pipeline.Blends.push_back(blend);
                    }
                }
                c.Commands.BeginRendering(output);
                c.Commands.SetViewport({0, 0, float(outputExtent.x), float(outputExtent.y)});
                c.Commands.SetScissor({0, 0, outputExtent.x, outputExtent.y});
                c.Commands.BindPipeline(frame.Services.CachedPipeline(pipeline));
                c.Commands.BindGroup(c.Device.CreateBindGroup(group));
                if (fog)
                    c.Commands.BindGroup(frame.Fog->SampleGroup);
                c.Commands.Draw(3);
                c.Commands.EndRendering();
            });
            if (pass)
                graph.OrderAfter(pass, pass - 1);
        }
    } // namespace

    std::shared_ptr<FogState> MakeHalfResolutionParticleFog(RenderGraph& graph, RenderFrame& frame, glm::uvec2 extent)
    {
        if (!frame.Fog)
            return {};
        auto state                      = std::make_shared<FogState>();
        state->SampleLayout             = frame.Fog->SampleLayout;
        const auto             settings = frame.Fog->Settings;
        const auto             post     = frame.View.GetPostProcessSettings();
        const SampleParameters sample {
            glm::inverse(frame.SceneProjection()),
            {glm::vec2(extent), frame.Output.GetJitter() * glm::vec2(extent) / glm::vec2(frame.View.Viewport)},
            {settings.VolumetricFogDistance,
             float(settings.DepthSlices),
             ToneMappingPass::EffectiveExposure(post.Exposure),
             float(post.ToneMapping)},
            {settings.StartDistance, 0, 0, 0}};
        state->SampleUniforms = Upload(*frame.GetDevice(), sample, bool(frame.View.GPUExposure));
        state->SampleGroup    = frame.GetDevice()->CreateBindGroup(
            {state->SampleLayout,
             {{0, state->SampleUniforms}, {1, {}, 0, 0, frame.Fog->Integrated, frame.Fog->Linear}}});
        AddFogExposurePatch(graph, frame, *state);
        return state;
    }

    uint32_t AddHalfResolutionEffectDepth(RenderGraph& graph, RenderFrame& frame, uint32_t depth)
    {
        const auto  extent = (frame.View.Viewport + 1u) / 2u;
        TextureDesc desc;
        desc.Width        = extent.x;
        desc.Height       = extent.y;
        desc.PixelFormat  = Format::Depth24Stencil8;
        desc.Usage        = RenderHardware::TextureUsage::DepthStencil | RenderHardware::TextureUsage::Sampled;
        const auto output = graph.CreateTexture("Half-resolution scene depth", desc);
        AddEffectPass(graph, frame, EffectStage::Depth, depth, output);
        return output;
    }

    void AddHalfResolutionParticleComposite(RenderGraph& graph,
                                            RenderFrame& frame,
                                            uint32_t     depth,
                                            uint32_t     effect,
                                            uint32_t     masks,
                                            uint32_t     target)
    {
        AddEffectPass(graph, frame, EffectStage::ParticleResolve, depth, target, effect, masks);
    }

    void AddHalfResolutionFog(RenderGraph& graph, RenderFrame& frame)
    {
        if (!frame.Fog || !frame.View.HalfResolutionEffects)
            return;
        const auto  extent = (frame.View.Viewport + 1u) / 2u;
        TextureDesc desc;
        desc.Width        = extent.x;
        desc.Height       = extent.y;
        desc.PixelFormat  = Format::RGBA16Float;
        desc.Usage        = RenderHardware::TextureUsage::RenderTarget | RenderHardware::TextureUsage::Sampled;
        const auto sample = graph.CreateTexture("Half-resolution fog scattering and transmittance", desc);
        const bool ms     = frame.Samples > 1 && !frame.MSAAResolved;
        const auto depth  = ms ? frame.MSDepth : graph.ImportTexture("SceneDepthStencil", frame.Output.GetDepth());
        const auto hdr    = ms ? frame.MSHDR : graph.ImportTexture("SceneHDR", frame.Output.GetHDR());
        AddEffectPass(graph, frame, EffectStage::FogSample, depth, sample);
        AddEffectPass(graph, frame, EffectStage::FogResolve, depth, hdr, sample);
    }

#ifndef KANS_COOKED_PLAYER
    std::variant<ShaderData, AssetError> MakeFogShader(const ShaderProgramCode& code, uint32_t alphaMode)
    {
        try
        {
            bool       bindless = false;
            const bool display = (alphaMode & 256) != 0;
            const bool scatter = (alphaMode & 1024) != 0;
            const bool deferFog = (alphaMode & 512) != 0;
            alphaMode &= 255;
            ShaderData result;
            result.Code      = code;
            result.DebugName = "Fog surface";
            for (auto& module : result.Code.Modules)
            {
                if (module.Stage != ShaderProductStage::Fragment)
                    continue;
                VulkanGlslCompiler cross(module.Words);
                std::string output;
                const auto  resources = cross.get_shader_resources();
                for (const auto& image : resources.sampled_images)
                {
                    const auto& shape = cross.get_type(image.type_id).array;
                    bindless |= !shape.empty() && shape.front() == 0;
                }
                for (const auto& r : resources.stage_outputs)
                    if (cross.get_decoration(r.id, spv::DecorationLocation) == 0 &&
                        cross.get_type(r.base_type_id).vecsize == 4)
                    {
                        cross.set_name(r.id, "kans_FogSurface");
                        output = "kans_FogSurface";
                    }
                if (scatter)
                    for (const auto& r : resources.stage_outputs)
                        if (cross.get_decoration(r.id, spv::DecorationLocation) == 3)
                            cross.set_name(r.id, "kans_ScatterNormal");
                if (output.empty())
                    throw std::runtime_error("Fog material has no vec4 colour output");
                auto source = cross.compile();
                auto at     = source.find("void main()");
                if (at == std::string::npos)
                    throw std::runtime_error("Fog material has no main");
                source.replace(at, 11, "void kans_FogMaterialMain()");
                source += ShaderText::FogSampling;
                source += "\nvoid main(){kans_FogMaterialMain();";
                if (display)
                    source += alphaMode == 7 ? "kans_FogSurface.rgb=KansFogDecode(kans_FogSurface.rgb/"
                                               "max(kans_FogSurface.a,1e-8))*kans_FogSurface.a;" :
                                               "kans_FogSurface.rgb=KansFogDecode(kans_FogSurface.rgb);";
                if (!deferFog)
                {
                    source += "vec4 fog=KansFogAt(gl_FragCoord.z);kans_FogSurface.rgb*=fog.a;";
                    if (scatter)
                        source += "kans_ScatterNormal.w*=fog.a;";
                    if (alphaMode != 6)
                        source += std::string("kans_FogSurface.rgb+=fog.rgb*") +
                                  (alphaMode == 7 ? "kans_FogSurface.a;" : "1.0;");
                }
                source += "}\n";
                auto compiled = CompileRuntimeShader(source, shaderc_fragment_shader, "FogSurface.frag");
                if (compiled.Words.empty())
                    throw std::runtime_error(compiled.Error);
                module.Words = std::move(compiled.Words);
            }
            // The Vulkan shader constructor validates internal bindless modules and their descriptor layouts.
            // Asset reflection is restricted to the published material interface.
            if (!bindless)
            {
                auto reflection = InspectShaderProgram(result.Code);
                if (auto e = std::get_if<AssetError>(&reflection))
                    return *e;
                result.Reflection = std::get<std::vector<ShaderStageReflection>>(std::move(reflection));
            }
            return result;
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
    }
#endif

#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::Froxel {
        4,
        [](unsigned i) -> Shaders::Source {
            const char* stages[] = {
                FogShaders::Media, FogShaders::Lighting, FogShaders::Temporal, FogShaders::Integrate};
            std::string source = "#version 450\n";
            if (i == 1)
                source +=
                    "#define FOG_LIGHTING\n#include <Kans3D/Lighting.glsl>\n#include <Kans3D/IrradianceVolumes.glsl>\n";
            source += FogShaders::Parameters;
            if (i == 1 || i == 2)
                source += FogShaders::FroxelBounds;
            if (i == 0)
                source += FogShaders::MediumSampling;
            if (i == 1)
            {
                source += FogShaders::MediumSampling;
                source += FogShaders::LightSampling;
            }
            source += stages[i];
            return {"Froxel fog " + std::to_string(i), {}, {}, source, &GetEngineShaderIncludes()};
        }};

    const Shaders::Family Shaders::ParticleLighting {
        1,
        [](unsigned i) -> Shaders::Source {
            std::string source = "#version 450\n#include <Kans3D/Lighting.glsl>\n";
            source += FogShaders::Parameters;
            source += FogShaders::LightSampling;
            source += FogShaders::ParticleLighting;
            return {"Particle lighting volume", {}, {}, source, &GetEngineShaderIncludes()};
        }};

    const Shaders::Family Shaders::HalfEffects {
        7,
        [](unsigned i) -> Shaders::Source {
            const bool  depthOnly = i == 0, fog = i >= 1 && i <= 4, resolve = i >= 3;
            const bool  multisampleDepth = i == 2 || i == 4, temporal = i == 6;
            std::string source = "#version 450\n";
            if (multisampleDepth)
                source += "#define MS_DEPTH\n";
            if (temporal)
                source += "#define MASKS\n";
            if (fog)
                source += std::string("#define FOG\n") + ShaderText::FogSampling;
            source += EffectDepthSource;
            if (resolve)
                source += std::string(BeamShaders::DepthAwareWeight) + EffectResolveSource;
            else if (depthOnly)
                source += "\nvoid main(){gl_FragDepth=ReadDepth(FullPixel(gl_FragCoord.xy/params.extents.zw));}\n";
            else
                source += "\nlayout(location=0) out vec4 color;"
                          "void main(){vec2 uv=gl_FragCoord.xy/params.extents.zw;"
                          "color=KansFogAtUV(uv,ReadDepth(FullPixel(uv)));}\n";
            return {"Half resolution effects", BeamShaders::Vertex, source};
        }};

    const Shaders::Family Shaders::FogBackground {
        1,
        [](unsigned i) -> Shaders::Source {
            const auto source =
                std::string("#version 450\n") + ShaderText::FogSampling +
                "\nlayout(location=0) out vec4 color; void main(){ color=texture(kans_FogIntegrated,"
                "vec3((gl_FragCoord.xy-kans_Fog.renderSizeJitter.zw)/kans_Fog.renderSizeJitter.xy,1)); }\n";
            return {"Fog background",
                    "#version 450\nvoid main(){vec2 "
                    "p=vec2((gl_VertexIndex<<1)&2,gl_VertexIndex&2);gl_Position=vec4(p*2-1,0,1);}",
                    source};
        }};

    const Shaders::Family Shaders::Beam {
        5,
        [](unsigned i) -> Shaders::Source {
            const bool ms = i == 1 || i == 4;
            if (i == 2)
                return {"Spot beam temporal",
                        BeamShaders::Vertex,
                        std::string("#version 450\n") + BeamShaders::ResolveParameters + BeamShaders::Temporal};
            if (i >= 3)
                return {"Spot beam bilateral composite",
                        BeamShaders::Vertex,
                        std::string("#version 450\n") + (ms ? "#define MULTISAMPLE_DEPTH\n" : "") +
                            BeamShaders::ResolveParameters + BeamShaders::DepthAwareWeight + BeamShaders::Composite};
#ifndef KANS_COOKED_PLAYER
            const auto  source  = std::string("#version 450\n") + (ms ? "#define MULTISAMPLE_DEPTH\n" : "") +
                                  "#include <Kans3D/Lighting.glsl>\n" + FogShaders::Parameters +
                                  FogShaders::MediumSampling + FogShaders::LightSampling + BeamShaders::March;
            const auto& product = GetInternalShaderData("Spot beam march", BeamShaders::Vertex, source);
            if (auto error = std::get_if<AssetError>(&product))
                throw std::runtime_error(error->Message);
            for (const auto& module : std::get<ShaderData>(product).Code.Modules)
                if (module.Stage == ShaderProductStage::Fragment)
                {
                    VulkanGlslCompiler cross(module.Words);
                    // Retain the shared spot functions, but omit unused environment/area/point descriptors.
                    // The full lighting set plus three beam inputs would exceed a 32-sampler stage budget.
                    cross.set_enabled_interface_variables(cross.get_active_interface_variables());

                    return {"Spot beam march active bindings", BeamShaders::Vertex, cross.compile()};
                }
            throw std::runtime_error("Spot beam march has no fragment stage");
#else
            throw std::logic_error("Missing spot beam library");
#endif
        }};
#endif

} // namespace Kans
