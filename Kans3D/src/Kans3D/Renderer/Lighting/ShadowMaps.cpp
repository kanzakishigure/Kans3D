#include "kspch.h"
#include "Kans3D/Renderer/Camera/CameraWork.h"
#include "Kans3D/Renderer/Lighting/ShadowMaps.h"
#include <cstdlib>
#include <cstring>
#include <glm/gtc/matrix_transform.hpp>
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Renderer/2D/TextRenderer.h"
#include "Kans3D/Renderer/Features/ParticleRenderFeature.h"
#include "Kans3D/Renderer/Graph/PreparedGraphicsCommands.h"
#include "Kans3D/Renderer/Geometry/MeshLod.h"
#include "Kans3D/Renderer/RenderFrame.h"
#include "Kans3D/Renderer/Shading/Material/DepthNormals.h"
#include "Kans3D/Renderer/Shading/Deformation/FrameDeformation.h"
#include "Kans3D/Renderer/Shading/Library/InternalShader.h"
#include "Kans3D/Renderer/Shading/Material/MaterialPass.h"
#include "Kans3D/Renderer/Shading/Material/MaterialPipeline.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFamily.h"
#include "Kans3D/Renderer/Shading/Library/ShaderLibrary.h"
#include "Kans3D/Renderer/Shading/Pipeline/ViewPipeline.h"
#include "Kans3D/VFX/VfxWorld.h"
#include "LightTexture.h"

namespace Kans
{
    struct ShadowDrawCache
    {
        struct CasterInput
        {
            size_t          Index;
            InstanceDrawKey GpuKey;
            uintptr_t       Geometry;
            uint32_t        Cutoff;
            bool            Gpu, DoubleSidedOpaque;

            bool operator==(const CasterInput& other) const
            {
                return Index == other.Index && GpuKey == other.GpuKey && Geometry == other.Geometry &&
                       Cutoff == other.Cutoff && Gpu == other.Gpu && DoubleSidedOpaque == other.DoubleSidedOpaque;
            }
        };
        struct CasterTopology
        {
            std::vector<CasterInput>                                      Inputs;
            MeshInstanceBatches                                           Gpu;
            std::vector<std::vector<size_t>>                              Submissions;
            std::shared_ptr<std::vector<std::shared_ptr<StaticGeometry>>> Geometry;
            std::vector<size_t>                                           Cpu;
            bool                                                          DoubleSidedOpaque = false;
            size_t                                                        Instances         = 0;
        };
        std::array<std::shared_ptr<const CasterTopology>, 3> Lists;
        struct CpuBounds
        {
            struct Input
            {
                Bounds   World;
                uint32_t Sections;

                bool Matches(const RenderWorld::DrawProxy& proxy) const
                {
                    return World.Min == proxy.WorldBounds.Min && World.Max == proxy.WorldBounds.Max &&
                           Sections == proxy.SectionCount;
                }
            };
            std::vector<Input> Inputs;
            uint64_t           Revision = 0;
        };
        std::array<CpuBounds, 3> BoundsByList;
        struct StaticCasterInput
        {
            size_t    Index;
            MeshKey   Mesh;
            AssetID   Material;
            UUID      Entity, Root;
            uint32_t  Section;
            glm::mat4 Transform;
            Bounds    World;

            bool Matches(size_t index, const RenderWorld::DrawProxy& proxy) const
            {
                return Index == index && Mesh == proxy.Mesh && Material == proxy.Material && Entity == proxy.EntityID &&
                       Root == proxy.InstanceRoot && Section == proxy.Section && Transform == proxy.Transform &&
                       World.Min == proxy.WorldBounds.Min && World.Max == proxy.WorldBounds.Max;
            }
        };
        struct StaticSelection
        {
            std::weak_ptr<RenderAssetCache>     Owner;
            uint64_t                            Assets = 0, Samplers = 0;
            float                               MipBias  = 0;
            bool                                Dithered = false;
            decltype(RenderView::MeshResources) BatchedMeshes;
            std::vector<StaticCasterInput>      Candidates;
            std::vector<size_t>                 Casters;
        };
        StaticSelection StaticCasters;
        struct CpuPass
        {
            struct BatchInput
            {
                size_t          Index;
                InstanceDrawKey Key;
                bool            Ordered;
                bool            operator==(const BatchInput& other) const
                {
                    return Index == other.Index && Key == other.Key && Ordered == other.Ordered;
                }
            };
            struct CasterVisibility
            {
                size_t Index;
                Bounds World;
                bool   Visible;
            };
            struct PreparedDraw
            {
                UUID                                             Entity = 0, Root = 0;
                uint64_t                                         Generation = 0;
                uint32_t                                         Section    = 0;
                AssetID                                          Material;
                const GpuMaterialBindings*                       Bindings = nullptr;
                std::shared_ptr<const void>                      Geometry;
                RenderHardware::Handle<RenderHardware::Shader>   Program, DepthProgram;
                MaterialAlphaMode                                Alpha       = MaterialAlphaMode::Opaque;
                bool                                             DoubleSided = false;
                glm::mat4                                        Transform {1};
                RenderHardware::Handle<RenderHardware::Pipeline> Pipeline;
                uint64_t                                         LastUsed = 0;

                bool Matches(const PreparedDraw& other) const
                {
                    return Entity == other.Entity && Root == other.Root && Generation == other.Generation &&
                           Section == other.Section && Material == other.Material && Bindings == other.Bindings &&
                           Geometry == other.Geometry && Program == other.Program &&
                           DepthProgram == other.DepthProgram && Alpha == other.Alpha &&
                           DoubleSided == other.DoubleSided && Transform == other.Transform;
                }
            };
            std::weak_ptr<const CasterTopology> List;
            uint64_t                                 BoundsRevision = 0;
            StaticShadowKey                          Key;
            ShadowLightId                            Light;
            std::vector<size_t>                 Visible;
            std::vector<CasterVisibility>            TestedCasters;
            std::vector<BatchInput>                  BatchInputs;
            std::vector<MeshInstanceBatches::Batch>  Batches;
            std::unordered_map<size_t, PreparedDraw> Draws;
            uint32_t                            Culled   = 0;
            uint64_t                            LastUsed = 0;
        };
        std::map<std::string, CpuPass> CpuPasses;
    };

    bool StaticShadowKey::operator==(const StaticShadowKey& b) const
    {
        return World == b.World && Casters == b.Casters && Matrix == b.Matrix && Position == b.Position &&
               Settings == b.Settings && Split == b.Split && Light == b.Light && LightPosition == b.LightPosition &&
               LightDirection == b.LightDirection && LightUp == b.LightUp && TexelCenter == b.TexelCenter;
    }
#ifndef KS_DIST
    ShadowCacheMissReason StaticShadowCache::MissReason(const StaticShadowKey& key, bool directional) const
    {
        if (!HasKey)
            return ShadowCacheMissReason::FirstFrame;
        if (Key.World != key.World || Key.Casters != key.Casters)
            return ShadowCacheMissReason::StaticSetChanged;
        if (Key.Light != key.Light || Key.LightPosition != key.LightPosition ||
            Key.LightDirection != key.LightDirection || Key.LightUp != key.LightUp)
            return ShadowCacheMissReason::LightMoved;
        if (!(Key.Settings == key.Settings))
            return ShadowCacheMissReason::SettingsChanged;
        if (directional && (Key.Matrix != key.Matrix || Key.Split != key.Split))
            return ShadowCacheMissReason::CascadeShifted;
        return ShadowCacheMissReason::Invalidated;
    }
#endif
    std::array<float, 4> ShadowSplits(float n, float f, uint32_t count, float lambda)
    {
        std::array<float, 4> splits {};
        count = std::clamp(count, 1u, 4u);
        if (!(n > 0 && f > n))
            return splits;
        for (uint32_t i = 0; i < count; ++i)
        {
            float t   = float(i + 1) / count;
            splits[i] = i + 1 == count ? f : lambda * n * std::pow(f / n, t) + (1 - lambda) * (n + (f - n) * t);
        }
        return splits;
    }
    std::array<ShadowCascade, 4>
    BuildShadowCascades(const RenderCamera& camera, glm::vec3 direction, ShadowSettings settings)
    {
        const auto       s                 = settings.Validated();
        const glm::dmat4 inverseProjection = glm::inverse(glm::dmat4(camera.camera.GetProjectionMatrix()));
        auto             unproject         = [&](double x, double y, double z) {
            auto p = inverseProjection * glm::dvec4(x, y, z, 1);
            return glm::dvec3(p) / p.w;
        };
        const double firstDepth = -unproject(0, 0, -1).z, lastDepth = -unproject(0, 0, 1).z;
        const double nearPlane = std::min(firstDepth, lastDepth), cameraFar = std::max(firstDepth, lastDepth);
        const float  farPlane = std::min(float(cameraFar), s.MaxDistance);
        std::array<ShadowCascade, 4> result {};
        const bool orthographic = camera.camera.GetProjectionMatrix()[2][3] == 0.f;
        if (!(farPlane > nearPlane && (orthographic || nearPlane > 0)) || glm::length(direction) < 1e-6f)
            return result;
        std::array<float, 4> splits {};
        if (orthographic)
        {
            for (uint32_t i = 0; i < s.Cascades; ++i)
                splits[i] = float(nearPlane + (farPlane - nearPlane) * (i + 1) / s.Cascades);
        }
        else
            splits = ShadowSplits(float(nearPlane), farPlane, s.Cascades, s.Lambda);
        const auto inverseView = glm::inverse(glm::dmat4(camera.viewMatrix));
        const auto dir         = glm::normalize(glm::dvec3(direction));
        const auto lightView =
            glm::lookAt(glm::dvec3(0), dir, std::abs(dir.y) < .99 ? glm::dvec3(0, 1, 0) : glm::dvec3(0, 0, 1));
        float start = float(nearPlane);
        for (uint32_t i = 0; i < s.Cascades; ++i)
        {
            // Include the previous cascade's full blend band in the next slice.
            double                    sliceNear = i ? result[i - 1].BlendStart : nearPlane;
            std::array<glm::dvec3, 8> corners;
            glm::dvec3                center(0);
            unsigned                  index = 0;
            for (double z : {sliceNear, double(splits[i])})
                for (double y : {-1.0, 1.0})
                    for (double x : {-1.0, 1.0})
                    {
                        auto a = unproject(x, y, -1), b = unproject(x, y, 1);
                        if (a.z < b.z)
                            std::swap(a, b);
                        auto p           = glm::mix(a, b, (z - nearPlane) / (cameraFar - nearPlane));
                        corners[index++] = p;
                        center += p / 8.0;
                    }
            double radius = 0;
            for (const auto& p : corners)
                radius = std::max(radius, glm::length(p - center));
            // Radius is computed in camera space: camera rotation cannot change the texel scale.
            radius = std::ceil(radius * 16.0) / 16.0;
            radius *= double(s.Resolution) / (s.Resolution - 2.0); // One texel guard for snapping.
            const double texel       = 2.0 * radius / s.Resolution;
            const auto   c           = glm::dvec3(lightView * inverseView * glm::dvec4(center, 1));
            const auto   texelCenter = glm::floor(glm::dvec2(c) / texel + .5);
            const auto   xy          = texelCenter * texel;
            const double depthStep   = double(s.MaxDistance) / 2.0;
            const double depthIndex  = std::floor(c.z / depthStep + .5);
            const double depthCenter = depthIndex * depthStep;
            // Cover both the unsnapped slice and the old texel-rounded caster range.
            const double guard = (depthStep + texel) * .5;
            const double nearZ = depthCenter + radius + s.MaxDistance + guard;
            const double farZ  = depthCenter - radius - guard;
            auto   projection  = glm::ortho(xy.x - radius, xy.x + radius, xy.y - radius, xy.y + radius, -nearZ, -farZ);
            auto&  cascade         = result[i];
            cascade.ViewProjection = DeviceProjection(glm::mat4(projection * lightView),
                                                      {RenderHardware::ClipYDirection::Down,
                                                       RenderHardware::DepthRange::ZeroToOne,
                                                       RenderHardware::FramebufferOrigin::UpperLeft});
            cascade.TexelCenter    = glm::dvec3(texelCenter, depthIndex);
            cascade.Split          = splits[i];
            cascade.BlendStart     = splits[i] - (splits[i] - start) * s.Blend;
            cascade.Radius         = float(radius);
            cascade.TexelSize      = float(texel);
            cascade.DepthRange     = float(nearZ - farZ);
            start                  = splits[i];
        }
        return result;
    }
    std::vector<uint32_t> SelectPointShadows(const SceneInfo& scene, uint32_t cap, const std::vector<uint64_t>& previous)
    {
        std::vector<uint32_t> result;
        for (uint32_t i = 0; i < std::min(size_t(EnginePointLightLimit), scene.pointLights.size()); ++i)
            if (scene.pointLights[i].Shadows.Enabled)
                result.push_back(i);
        std::sort(result.begin(), result.end(), [&](auto a, auto b) {
            const auto& x  = scene.pointLights[a];
            const auto& y  = scene.pointLights[b];
            auto        dx = x.Position - scene.sceneCamera.Position, dy = y.Position - scene.sceneCamera.Position;
            float       ax = glm::dot(dx, dx), by = glm::dot(dy, dy);
            if (!std::isfinite(ax))
                ax = std::numeric_limits<float>::max();
            if (!std::isfinite(by))
                by = std::numeric_limits<float>::max();
            auto score = [&](const auto& light, float distanceSquared) {
                const float radius = light.Range > 0 ? light.Range : light.Shadows.Validated().MaxDistance;
                const auto id = uint64_t(light.EntityID);
                const bool retained = id && std::find(previous.begin(), previous.end(), id) != previous.end();
                return ToCandela(light.Intensity, light.Unit) * radius * radius /
                       std::max(.01f, distanceSquared) * (retained ? 1.2f : 1.f);
            };
            const float sx = score(x, ax), sy = score(y, by);
            if (sx != sy)
                return sx > sy;
            if (ax != by)
                return ax < by;
            if (x.EntityID != y.EntityID)
                return uint64_t(x.EntityID) < uint64_t(y.EntityID);
            return a < b;
        });
        result.resize(std::min(result.size(), size_t(std::min(cap, 4u))));
        return result;
    }
    glm::mat4 SpotViewProjection(const SpotLight& light)
    {
        auto direction = glm::length(light.Direction) > 1e-6f ? glm::normalize(light.Direction) : glm::vec3(0, 0, -1);
        auto up        = light.Up;
        if (glm::length(glm::cross(direction, up)) < 1e-5f)
            up = std::abs(direction.y) < .99f ? glm::vec3(0, 1, 0) : glm::vec3(0, 0, 1);
        float range = light.Range > 0 ? light.Range : light.Shadows.Validated().MaxDistance;
        if (light.Shadows.Enabled)
            range = std::min(range, light.Shadows.Validated().MaxDistance);
        auto projection = glm::perspective(glm::radians(2 * std::clamp(light.OuterConeAngle, .01f, 89.f)),
                                           1.f,
                                           std::min(.01f, range * .01f),
                                           std::max(range, .001f));
        return DeviceProjection(projection,
                                {RenderHardware::ClipYDirection::Down,
                                 RenderHardware::DepthRange::ZeroToOne,
                                 RenderHardware::FramebufferOrigin::UpperLeft}) *
               glm::lookAt(light.Position, light.Position + direction, up);
    }
    namespace
    {
        uint32_t ShadowPowerOfTwo(uint32_t value)
        {
            uint32_t power = 1;
            while (power <= value / 2)
                power *= 2;
            return power;
        }
        ShadowLightId LightId(uint64_t entity, uint32_t index) { return {entity, entity ? 0u : index}; }
        template<class Light>
        uint64_t UniqueShadowEntity(const std::vector<Light>& lights, uint32_t index, uint32_t cap)
        {
            const auto id = uint64_t(lights[index].EntityID);
            if (!id)
                return 0;
            const auto end  = lights.begin() + std::min(lights.size(), size_t(cap));
            const auto same = [&](const auto& light) { return uint64_t(light.EntityID) == id; };
            return std::count_if(lights.begin(), end, same) == 1 ? id : 0;
        }
        std::string SpotCacheName(ShadowLightId id)
        {
            return "Spot cache " + std::to_string(id.first) + "/" + std::to_string(id.second);
        }
    } // namespace
    std::vector<SpotShadowTile>
    AllocateSpotShadows(const SceneInfo& scene, uint32_t size, uint32_t cap, SpotShadowSelection* history, const Frustum* frustum)
    {
        size = ShadowPowerOfTwo(std::clamp(size, 64u, 4096u));
        struct Candidate
        {
            uint32_t Index, Resolution;
            uint64_t              Entity;
            double                Coverage;
            float                 Distance;
            const SpotShadowTile* Previous;
        };
        std::vector<Candidate> candidates;
        for (uint32_t i = 0; i < std::min(scene.spotLights.size(), size_t(EngineSpotLightLimit)); ++i)
        {
            const auto& light = scene.spotLights[i];
            if (!light.Shadows.Enabled || !(light.Intensity > 0) || (frustum && !frustum->IntersectsSpot(light)))
                continue;
            auto  delta    = light.Position - scene.sceneCamera.Position;
            float distance = glm::dot(delta, delta);
            float radius   = (light.Range > 0 ? light.Range : light.Shadows.Validated().MaxDistance) *
                             std::tan(glm::radians(std::clamp(light.OuterConeAngle, .01f, 89.f)));
            float coverage = ToCandela(light.Intensity, light.Unit, SpotSolidAngle(light.InnerConeAngle, light.OuterConeAngle)) *
                             radius * radius / std::max(distance, .01f);
            if (!std::isfinite(distance) || !std::isfinite(coverage))
                continue;
            const auto            entity   = UniqueShadowEntity(scene.spotLights, i, EngineSpotLightLimit);
            const SpotShadowTile* previous = nullptr;
            if (history && history->AtlasSize == size)
                for (const auto& tile : history->Tiles)
                    if (LightId(tile.Entity, tile.Light) == LightId(entity, i))
                    {
                        previous = &tile;
                        break;
                    }
            const auto resolution = ShadowPowerOfTwo(std::min(size, light.Shadows.Validated().Resolution));
            // An entrant needs 20% more projected coverage to displace a selected light.
            candidates.push_back({i,
                                  resolution,
                                  entity,
                                  double(coverage) * (previous ? 1.2 : 1.0),
                                  distance,
                                  previous && previous->Resolution <= resolution ? previous : nullptr});
        }
        std::sort(candidates.begin(), candidates.end(), [&](auto a, auto b) {
            if (a.Coverage != b.Coverage)
                return a.Coverage > b.Coverage;
            if (a.Distance != b.Distance)
                return a.Distance < b.Distance;
            auto x = uint64_t(scene.spotLights[a.Index].EntityID), y = uint64_t(scene.spotLights[b.Index].EntityID);
            return x != y ? x < y : a.Index < b.Index;
        });
        candidates.resize(std::min(candidates.size(), size_t(std::min({cap, 32u, (size / 64) * (size / 64)}))));
        struct Square
        {
            uint32_t X, Y, Size;
        };
        std::vector<Square> free {{0, 0, size}};
        const auto          split = [&](Square square, uint32_t x, uint32_t y, uint32_t resolution) {
            while (square.Size > resolution)
            {
                const auto half  = square.Size / 2;
                const auto keepX = x < square.X + half ? square.X : square.X + half;
                const auto keepY = y < square.Y + half ? square.Y : square.Y + half;
                for (auto cy : {square.Y, square.Y + half})
                    for (auto cx : {square.X, square.X + half})
                        if (cx != keepX || cy != keepY)
                            free.push_back({cx, cy, half});
                square = {keepX, keepY, half};
            }
            return square;
        };
        std::vector<SpotShadowTile> result(candidates.size());
        std::vector<size_t>         order;
        const uint64_t              capacity = uint64_t(size) * size;
        uint64_t                    available = capacity;
        uint64_t                    requested = 0;
        for (size_t i = 0; i < candidates.size(); ++i)
        {
            const auto& c = candidates[i];
            if (!c.Previous)
            {
                order.push_back(i);
                requested += uint64_t(c.Resolution) * c.Resolution;
                continue;
            }
            auto tile         = *c.Previous;
            tile.Light        = c.Index;
            result[i]         = tile;
            const auto region = std::find_if(free.begin(), free.end(), [&](const auto& square) {
                return tile.X >= square.X && tile.Y >= square.Y && tile.X < square.X + square.Size &&
                       tile.Y < square.Y + square.Size;
            });
            const auto square = *region;
            free.erase(region);
            split(square, tile.X, tile.Y, tile.Resolution);
            available -= uint64_t(tile.Resolution) * tile.Resolution;
        }
        // Growing a full atlas must reclaim pixels from incumbents too.
        if (available < order.size() * 64ull * 64)
        {
            free = {{0, 0, size}};
            available = uint64_t(size) * size;
            order.clear();
            requested = 0;
            for (size_t i = 0; i < candidates.size(); ++i)
            {
                order.push_back(i);
                requested += uint64_t(candidates[i].Resolution) * candidates[i].Resolution;
            }
        }
        while (requested > available)
        {
            // Reduce the largest entrant, with reverse priority breaking ties.
            const auto largest    = std::max_element(order.rbegin(), order.rend(), [&](auto a, auto b) {
                return candidates[a].Resolution < candidates[b].Resolution;
            });
            auto&      resolution = candidates[*largest].Resolution;
            requested -= uint64_t(resolution) * resolution;
            if (resolution == 64)
                order.erase(std::next(largest).base());
            else
            {
                resolution /= 2;
                requested += uint64_t(resolution) * resolution;
            }
        }
        std::stable_sort(order.begin(), order.end(), [&](auto a, auto b) {
            return candidates[a].Resolution > candidates[b].Resolution;
        });
        for (auto index : order)
        {
            const auto& c      = candidates[index];
            const auto  region = std::min_element(free.begin(), free.end(), [&](auto a, auto b) {
                // Prefer the smallest square that fits, then the largest remaining square.
                const auto key = [&](const auto& square) {
                    const bool tooSmall = square.Size < c.Resolution;
                    return std::tuple(tooSmall, tooSmall ? size - square.Size : square.Size, square.Y, square.X);
                };
                return key(a) < key(b);
            });
            if (region == free.end())
                break;
            const auto square = *region;
            free.erase(region);
            const auto tile = split(square, square.X, square.Y, std::min(square.Size, c.Resolution));
            result[index]   = {c.Index, tile.X, tile.Y, tile.Size, c.Entity};
            available -= uint64_t(tile.Size) * tile.Size;
        }
        // Free area need not be contiguous. Keep each incumbent in place until a larger
        // aligned square is clear. A move can open space for a higher priority light.
        bool grew;
        do
        {
            grew = false;
            for (size_t i = 0; i < result.size(); ++i)
            {
                auto& tile = result[i];
                if (!tile.Resolution)
                    continue;
                const auto area = uint64_t(tile.Resolution) * tile.Resolution;
                for (auto side = candidates[i].Resolution; side > tile.Resolution; side /= 2)
                {
                    const auto extra = uint64_t(side) * side - area;
                    if (extra > available)
                        continue;
                    const auto columns  = size / side;
                    auto       cell     = tile.Y / side * columns + tile.X / side;
                    const auto occupied = [&](uint32_t index) {
                        const auto x = index % columns * side, y = index / columns * side;
                        return std::any_of(result.begin(), result.end(), [&](const SpotShadowTile& other) {
                            return &other != &tile && other.Resolution && other.X < x + side && other.Y < y + side &&
                                   other.X + other.Resolution > x && other.Y + other.Resolution > y;
                        });
                    };
                    if (occupied(cell))
                    {
                        cell = 0;
                        while (cell < columns * columns && occupied(cell))
                            ++cell;
                        if (cell == columns * columns)
                            continue;
                    }
                    tile.X = cell % columns * side;
                    tile.Y = cell / columns * side;
                    tile.Resolution = side;
                    available -= extra;
                    grew = true;
                    break;
                }
            }
        } while (grew);
        result.erase(std::remove_if(result.begin(), result.end(), [](auto t) { return t.Resolution == 0; }),
                     result.end());
        if (history)
            *history = {size, result};
        return result;
    }
    namespace
    {
        using namespace RenderHardware;
        constexpr uint32_t ShadowStillFrames        = 2;
        constexpr uint64_t SpotCacheRetentionFrames = 8;
        constexpr uint64_t SpotCacheRetentionBytes  = 16ull * 1024 * 1024;

        template<class Light, class Pose>
        void UpdateShadowMotion(std::map<ShadowLightId, ShadowLightMotion>& history,
                                const std::vector<Light>&                   lights,
                                uint32_t                                    count,
                                Pose                                        pose)
        {
            std::map<ShadowLightId, ShadowLightMotion> next;
            for (uint32_t i = 0; i < std::min(lights.size(), size_t(count)); ++i)
            {
                const auto& light = lights[i];
                if (!light.Shadows.Enabled)
                    continue;
                const auto id      = LightId(UniqueShadowEntity(lights, i, count), i);
                auto       current = pose(light);
                if (const auto last = history.find(id); last != history.end())
                {
                    const auto& previous = last->second;
                    current.StillFrames = previous.Position == current.Position &&
                                                  previous.Direction == current.Direction && previous.Up == current.Up ?
                                              std::min(previous.StillFrames + 1, ShadowStillFrames) :
                                              0;
                }
                next.emplace(id, current);
            }
            history = std::move(next);
        }

        glm::ivec2 CascadeScroll(const StaticShadowCache& cache, const StaticShadowKey& key, bool dithered)
        {
            if (!cache.Valid)
                return {};
            auto translated          = cache.Key;
            translated.Matrix[3].x   = key.Matrix[3].x;
            translated.Matrix[3].y   = key.Matrix[3].y;
            translated.TexelCenter.x = key.TexelCenter.x;
            translated.TexelCenter.y = key.TexelCenter.y;
            if (!(translated == key))
                return {};

            // The Vulkan projection flips light-space Y. A depth step changes both the stored
            // values and the clipped caster set and is rejected by the key comparison above.
            const auto delta = glm::dvec2(key.TexelCenter) - glm::dvec2(cache.Key.TexelCenter);
            if (!(std::abs(delta.x) < key.Settings.Resolution && std::abs(delta.y) < key.Settings.Resolution))
                return {};
            const glm::ivec2 offset(-int(delta.x), int(delta.y));
            const auto       projectedOffset =
                glm::dvec2(key.Matrix[3] - cache.Key.Matrix[3]) * (0.5 * key.Settings.Resolution);
            if (glm::any(glm::greaterThan(glm::abs(projectedOffset - glm::dvec2(offset)), glm::dvec2(1.0 / 32))))
                return {};
            // Standard dither is anchored to the atlas on a 4-by-4 lattice.
            return dithered && (offset.x % 4 || offset.y % 4) ? glm::ivec2(0) : offset;
        }

        glm::mat4 ShadowBorderFrustum(const glm::mat4& matrix, const Scissor& border, uint32_t size)
        {
            glm::mat4 crop(1);
            crop[0][0] = float(size) / border.Width;
            crop[1][1] = float(size) / border.Height;
            crop[3][0] = (float(size) - 2.f * border.X - border.Width) / border.Width;
            crop[3][1] = (float(size) - 2.f * border.Y - border.Height) / border.Height;
            return crop * matrix;
        }

        const char*                     DepthVertex         = R"(#version 450
#include <Kans3D/Engine.glsl>
#include <Kans3D/VertexInput.glsl>
#include <Kans3D/MaterialInstance.glsl>
#include <Kans3D/SpriteVertex.glsl>
layout(location=0) out vec2 v_UV;
layout(location=1) out vec3 v_WorldPosition;
layout(location=2) out vec4 v_Color;
invariant gl_Position;
void main() {
    v_UV = a_UV; v_Color = a_Color;
    KansSpriteVertex(v_UV,v_Color);
    KansSetMaterialIndex();
    v_WorldPosition = vec3(KANS_MATERIAL_TRANSFORM * vec4(a_Position,1));
    gl_Position = u_Frame.ViewProjection * vec4(v_WorldPosition,1);
})";
        const char*                     DepthFragment       = R"(#version 450
#define KANS_STANDARD_ALPHA_ONLY
#include <Kans3D/StandardMaterial.glsl>
#include <Kans3D/ShadowCaster.glsl>
#include <Kans3D/SpriteFragment.glsl>
#ifdef KANS_LAYER_OUTPUT
layout(location=0) out vec4 layerMask;
#endif
layout(location=0) in vec2 v_UV;
layout(location=1) in vec3 v_WorldPosition;
layout(location=2) in vec4 v_Color;
void main() {
    vec2 uv = KansSpriteUV(v_UV) * KANS_STANDARD_PARAMETERS.UVTiling + KANS_STANDARD_PARAMETERS.UVOffset;
    float tint = kans_SpriteMode < 0.0 ? v_Color.a : mix(1.0,v_Color.a,KANS_STANDARD_PARAMETERS.VertexColorStrength);
    vec2 span = (kans_SpriteRect.zw-kans_SpriteRect.xy)*KANS_STANDARD_PARAMETERS.UVTiling;
    float opacity = any(notEqual(kans_SpriteRect,vec4(0))) ?
        textureGrad(BaseColorMap,uv,dFdx(v_UV)*span,dFdy(v_UV)*span).a : texture(BaseColorMap,uv).a;
    float alpha = (KansSpriteFlag(4) ? 1.0 : KANS_STANDARD_PARAMETERS.BaseColor.a) * tint * opacity;
    if (kans_SpriteMode < 0.0 && (u_Object.MaterialRender.x == 2.0 || u_Object.MaterialRender.x >= 6.0) && alpha <= 0.0) discard;
    KansAlphaClip(alpha);
    KansWriteShadowDepth(v_WorldPosition);
#ifdef KANS_LAYER_OUTPUT
    layerMask = unpackUnorm4x8(floatBitsToUint(u_Object.MaterialRender.w));
#endif
})";
        const char*                     OpaqueDepthVertex   = R"(#version 450
#include <Kans3D/Frame.glsl>
layout(location=0) in vec3 a_Position;
layout(location=8) in mat4 a_World;
layout(location=15) in vec4 a_InstanceFlags;
layout(location=0) out vec3 v_WorldPosition;
layout(location=1) flat out float v_DoubleSided;
void main() {
    v_WorldPosition = vec3(a_World * vec4(a_Position,1));
    v_DoubleSided = a_InstanceFlags.w;
    gl_Position = u_Frame.ViewProjection * vec4(v_WorldPosition,1);
})";
        const char*                     OpaqueDepthFragment = R"(#version 450
#include <Kans3D/Frame.glsl>
#include <Kans3D/ShadowDepth.glsl>
layout(location=0) in vec3 v_WorldPosition;
layout(location=1) flat in float v_DoubleSided;
void main() {
    KansWriteShadowDepth(v_WorldPosition);
    // A mixed submission shares a rasterizer state; the mesh's sidedness travels with its instances.
    if (!gl_FrontFacing && v_DoubleSided == 0.0) discard;
})";

        bool UsesCanonicalPosition(const GpuMesh& mesh)
        {
            return std::any_of(mesh.VertexBindings.begin(),
                               mesh.VertexBindings.end(),
                               [](const auto& binding) {
                                   return binding.Slot == 0 && binding.Stride == sizeof(MeshVertexData) &&
                                          !binding.PerInstance;
                               }) &&
                   std::any_of(mesh.Attributes.begin(), mesh.Attributes.end(), [](const auto& attribute) {
                       return attribute.Location == 0 && attribute.BufferSlot == 0 && attribute.Offset == 0 &&
                              attribute.Type == VertexFormat::Float3;
                   });
        }

        Handle<RenderHardware::Texture> DepthTexture(Device& device, uint32_t size, bool cube)
        {
            TextureDesc desc;
            desc.Width = desc.Height = size;
            desc.Dimension           = cube ? TextureDimension::Cube : TextureDimension::Texture2D;
            desc.PixelFormat         = Format::Depth32Float;
            desc.Usage = RenderHardware::TextureUsage::DepthStencil | RenderHardware::TextureUsage::Sampled |
                         RenderHardware::TextureUsage::CopyDestination | RenderHardware::TextureUsage::CopySource;
            return device.CreateTexture(desc);
        }
    } // namespace
    std::shared_ptr<ShadowResources> CreateShadowFallback(RenderHardware::Device& device)
    {
        auto        result = std::make_shared<ShadowResources>();
        SamplerDesc sampler;
        sampler.U = sampler.V = sampler.W = AddressMode::ClampToEdge;
        sampler.Mip                       = Filter::Nearest;
        sampler.MaxLod                    = 0;
        sampler.CompareEnabled            = true;
        result->Compare                   = device.CreateSampler(sampler);
        sampler.CompareEnabled            = false;
        sampler.Min = sampler.Mag = Filter::Nearest;
        result->Raw               = device.CreateSampler(sampler);
        sampler.Min = sampler.Mag = Filter::Linear;
        result->CookieSampler     = device.CreateSampler(sampler);
        result->Directional       = DepthTexture(device, 1, false);
        result->Spots             = result->Directional;
        // Inactive cookie rectangles return white without sampling. Alias the
        // initialized raw depth fallback instead of adding an unused image to
        // every ordinary scene's graph; active cookies allocate a color atlas.
        result->Cookies = result->Directional;
        result->Points.fill(DepthTexture(device, 1, true));
        float lit    = 1;
        auto  buffer = device.CreateBuffer({sizeof(lit), BufferUsage::CopySource, MemoryUsage::Upload});
        buffer->Write(0, &lit, sizeof(lit));
        auto commands = device.CreateCommandList();
        commands->CopyBufferToTexture(buffer, 0, result->Directional);
        for (uint32_t face = 0; face < 6; ++face)
            commands->CopyBufferToTexture(buffer, 0, result->Points[0], {0, face});
        device.Submit(commands);
        return result;
    }
} // namespace Kans

namespace Kans
{
    static GraphTexture BuildDepthPass(RenderGraph& graph, RenderFrame& frame, bool layers, RenderFrame* display)
    {
        using namespace RenderHardware;
        auto        device = frame.GetDevice();
        TextureDesc desc;
        desc.Width        = frame.View.Viewport.x;
        desc.Height       = frame.View.Viewport.y;
        desc.PixelFormat  = Format::Depth24Stencil8;
        desc.Usage        = RenderHardware::TextureUsage::DepthStencil | RenderHardware::TextureUsage::Sampled;
        const auto target = display ? graph.ImportTexture("SceneDepthStencil", display->Output.GetDepth()) :
                                      graph.CreateTexture(layers ? "Layer depth" : "CustomDepthStencil", desc);
        const auto extent = display ? display->View.Viewport : frame.View.Viewport;
        GraphTexture masks  = 0;
        if (layers)
        {
            desc.PixelFormat = Format::RGBA8Unorm;
            desc.Usage       = RenderHardware::TextureUsage::RenderTarget | RenderHardware::TextureUsage::Sampled;
            masks            = graph.CreateTexture("Scene render layers", desc);
        }
        struct Draw
        {
            std::shared_ptr<GpuShader>           Shader;
            std::shared_ptr<GpuMaterialBindings> Bindings;
            const GpuMesh*                       Mesh;
            MaterialPassData                     Data;
            size_t                               Pass = SIZE_MAX;
            std::vector<InstanceMatrices>        Matrices;
        };
        std::vector<Draw>     draws;
        std::vector<GraphUse> uses {{target, GraphAccess::DepthWrite}};
        if (layers)
            uses.push_back({masks, GraphAccess::ColorWrite});
        auto                  sampled = [&](const auto& texture) {
            if (!texture)
                return;
            const auto id = graph.ImportTexture("CustomDepth material input", texture);
            if (std::none_of(uses.begin(), uses.end(), [&](auto u) { return u.Texture == id; }))
                uses.push_back({id, GraphAccess::SampledRead});
        };
        auto uniforms              = frame.View.LightingUniforms.value_or(MakeLightingUniforms(frame.View.Scene));
        uniforms.View              = frame.View.Scene.sceneCamera.viewMatrix;
        uniforms.Projection        = DeviceProjection(frame.View.Scene.sceneCamera.camera.GetProjectionMatrix(),
                                                      device->GetCoordinateConventions());
        uniforms.ViewProjection    = uniforms.Projection * uniforms.View;
        uniforms.InverseView       = glm::inverse(uniforms.View);
        uniforms.InverseProjection = glm::inverse(uniforms.Projection);
        uniforms.Time              = frame.View.Time;
        uniforms.ShadowPass        = glm::vec4(0);
        const auto frameUpload     = frame.AllocateUniforms(sizeof(uniforms));
        auto       buffer          = frameUpload.Buffer;
        buffer->Write(frameUpload.Offset, &uniforms, sizeof(uniforms));
        // MaterialOrder has the main camera's frustum culling, independent of depth visibility.
        // Keeping adjacent runs preserves stencil precedence at equal depth.
        MeshInstanceBatches batches;
        for (size_t i = 0; i < frame.View.MaterialOrder.size(); ++i)
        {
            const auto& item = frame.View.MaterialOrder[i];
            if (!item.Text && !item.UI)
            {
                const auto& draw = frame.View.Draws[item.DrawIndex];
                if ((layers || display) ? !IsTransparentMaterial(item.Render.AlphaMode) : draw.RenderCustomDepth)
                    batches.Add(i,
                                {layers ? nullptr : draw.InstanceMesh,
                                 draw.InstanceBindings,
                                 draw.Section,
                                 uint32_t(display ? draw.Stencil == ModelStencilMode::WriteReference : draw.CustomStencil) |
                                     uint32_t(draw.Lod) << 8},
                                true);
            }
        }
        for (const auto& batch : batches.Groups)
        {
            const auto& draw     = frame.View.Draws[frame.View.MaterialOrder[batch.First].DrawIndex];
            const auto* mesh     = frame.GetMesh(draw.Mesh, false);
            const auto* bindings = frame.GetBindings(draw.Material, false);
            const auto* shader   = bindings ? frame.GetShader(draw.Material, bindings->Shader) : nullptr;
            if (!mesh || !bindings || !shader || shader->Domain != ShaderDomain::Surface)
                continue;
            size_t selected = SIZE_MAX;
            if (display)
            {
                for (size_t i = 0; i < shader->Passes.size(); ++i)
                    if (shader->Passes[i].Tag == "DepthOnly" && bindings->PassEnabled(shader->Passes[i].Name))
                    {
                        selected = i;
                        break;
                    }
            }
            else if (!layers)
                selected = CustomDepthPass(shader->Passes, bindings->DisabledPasses);
            if (selected == SIZE_MAX)
            {
                if (!IsStandardShader(bindings->Shader))
                {
                    bindings = frame.Assets()->GetMaterialBindings(draw.Material, true);
                    shader   = bindings ? frame.Assets()->GetShader(bindings->Shader) : nullptr;
                }
                if (!bindings || !shader)
                    continue;
            }
            EngineObjectUniforms object;
            object.Transform      = draw.Transform;
            object.NormalMatrix   = draw.NormalMatrix();
            object.MaterialRender = {float(bindings->Render.AlphaMode),
                                     bindings->Render.AlphaCutoff,
                                     bindings->Render.DoubleSided ? 1.0f : 0.0f,
                                     0};
            if (layers)
            {
                const uint32_t bits = frame.World.LayersOf(draw.EntityID);
                std::memcpy(&object.MaterialRender.w, &bits, sizeof(bits));
            }
            const auto objectUpload = frame.AllocateUniforms(sizeof(object));
            auto       ob           = objectUpload.Buffer;
            ob->Write(objectUpload.Offset, &object, sizeof(object));
            MaterialPassData data;
            data.MaterialParameters = frame.View.MaterialParameters;
            data.UniformStorage = frame.UniformStorage;
            data.FrameOffset    = frameUpload.Offset;
            data.ObjectOffset   = objectUpload.Offset;
            data.Frame         = buffer;
            data.Object        = ob;
            data.CustomDepth   = true;
            data.CustomStencil = display ? uint8_t(draw.Stencil == ModelStencilMode::WriteReference) :
                                 layers ? 0 : draw.CustomStencil;
            data.ColorFormats.clear();
            if (layers)
            {
                data.ColorFormats.push_back(Format::RGBA8Unorm);
                data.WriteCoverage = true;
            }
            data.Section            = draw.Section;
            data.Lod                = draw.Lod;
            data.Render             = display ? frame.View.MaterialOrder[batch.First].Render : bindings->Render;
            data.Parameters         = draw.Parameters;
            data.Environment        = frame.GetMaterialEnvironment();
            data.EnvironmentSampler = frame.Services.GetMaterialEnvironmentSampler();
            data.Shadows            = frame.View.Shadows ? frame.View.Shadows : frame.Assets()->GetShadowFallback();
            data.Palette =
                mesh->Skin ? frame.Assets()->GetSkinningPalette(draw.SkinPose, mesh) : Handle<RenderHardware::Buffer>();
            if (layers)
            {
                const auto source = Shaders::ShadowDepth(1);
                data.DepthProgram =
                    data.Palette ? GetSkinnedInternalProgram(*device, source.Label, source.Vertex, source.Fragment) :
                                   source.Program(frame.Services);
            }
            else if (selected == SIZE_MAX)
                data.DepthProgram = data.Palette ?
                                        GetSkinnedInternalProgram(*device, "ShadowDepth", DepthVertex, DepthFragment) :
                                        Shaders::ShadowDepth().Program(frame.Services);
            const bool smooth =
                selected == SIZE_MAX ? shader->UsesSmoothNormals : shader->Passes[selected].UsesSmoothNormals;
            // Warm the owning shader before snapshotting; MSAA records its main draws later.
            if (data.Palette && !shader->PrepareSkinning(smooth && !mesh->SmoothNormals))
            {
                frame.Complete = false;
                continue;
            }
            const auto* instance = frame.Assets()->GetInstanceMaterialBindings(*bindings, draw.Parameters);
            bool        complete = true;
            data.MaterialGroup   = frame.Assets()->GetMaterialGroup(*shader, *instance, &complete);
            frame.Complete &= complete;
            if (!data.MaterialGroup)
                continue;
            for (const auto& image : instance->Images)
                sampled(image);
            for (const auto& image : data.Environment)
                sampled(image);
            if (data.Shadows)
            {
                sampled(data.Shadows->Directional);
                sampled(data.Shadows->Spots);
                sampled(data.Shadows->Cookies);
                for (const auto& image : data.Shadows->Points)
                    sampled(image);
            }
            std::vector<InstanceMatrices> matrices;
            if (!batch.Rest.empty())
            {
                data.Instances =
                    UploadInstanceMatrices(*frame.UniformStorage, *device, batch, matrices, [&](size_t index) {
                        const auto& matrix = frame.View.Draws[frame.View.MaterialOrder[index].DrawIndex].Transform;
                        return InstanceMatrices {matrix, frame.View.Draws[frame.View.MaterialOrder[index].DrawIndex].NormalMatrix()};
                    });
                data.InstanceRender = object.MaterialRender;
            }
            draws.push_back({std::make_shared<GpuShader>(shader->Snapshot()),
                             std::make_shared<GpuMaterialBindings>(instance->Snapshot()),
                             mesh,
                             data,
                             selected,
                             std::move(matrices)});
        }
        const auto pass = graph.AddPass(
            display ? "Editor overlay depth" : layers ? "Render layers" : "Custom depth/stencil",
            std::move(uses),
            [&frame, target, masks, layers, extent, draws = std::move(draws)](auto& c) mutable {
                RenderingDesc rendering;
                if (layers)
                    rendering.Colors.push_back({c.Texture(masks), {}, LoadOp::Clear});
                rendering.Depth.Target = c.Texture(target);
                rendering.Depth.Load   = LoadOp::Clear; // Device depth=1, stencil=0.
                c.Commands.BeginRendering(rendering);
                c.Commands.SetViewport({0, 0, float(extent.x), float(extent.y)});
                c.Commands.SetScissor({0, 0, extent.x, extent.y});
                for (auto& draw : draws)
                {
                    uint32_t calls         = 0;
                    draw.Data.InstanceData = &draw.Matrices;
                    frame.Complete &=
                        RecordMaterialDraw(*frame.Assets(),
                                           c.Commands,
                                           *draw.Shader,
                                           *draw.Bindings,
                                           *draw.Mesh,
                                           draw.Data,
                                           draw.Pass == SIZE_MAX ? nullptr : &draw.Shader->Passes[draw.Pass],
                                           nullptr,
                                           &calls);
                    frame.Stats.DrawCalls += calls;
                    if (calls)
                        frame.Stats.Triangles +=
                            uint64_t(draw.Mesh->IndexRange(draw.Data.Section, draw.Data.Lod).IndexCount / 3) *
                            (draw.Matrices.empty() ? 1 : draw.Matrices.size());
                }
                c.Commands.EndRendering();
            });
        if (pass)
            graph.OrderAfter(pass, pass - 1);
        return layers ? masks : target;
    }

    GraphTexture BuildCustomDepthPass(RenderGraph& graph, RenderFrame& frame, bool layers)
    {
        return BuildDepthPass(graph, frame, layers, nullptr);
    }

    void BuildOverlayDepth(RenderGraph& graph, RenderFrame& display)
    {
        // Rasterize at display pixel centres. Jittered samples cannot resolve depth at silhouettes.
        BuildDepthPass(graph, display.RenderSource ? *display.RenderSource : display, false, &display);
    }

    static void
    BuildSpotCookies(RenderGraph& graph, RenderFrame& frame, ShadowResources& resources, EngineFrameUniforms& uniforms)
    {
        using namespace RenderHardware;
        std::vector<Handle<RenderHardware::Texture>> images;
        std::map<AssetID, uint32_t>                  slots;
        for (size_t i = 0; i < std::min(frame.View.Scene.spotLights.size(), size_t(EngineSpotLightLimit)); ++i)
        {
            auto id = frame.View.Scene.spotLights[i].Cookie;
            if (!id.IsValid() || !frame.Assets())
                continue;
            auto image = LightTexture(*frame.Assets(), id, true);
            if (!image)
            {
                frame.Complete = false;
                continue;
            }
            if (image->GetDesc().Dimension != TextureDimension::Texture2D || image->GetDesc().ArrayLayers != 1)
                continue;
            auto [it, inserted] = slots.emplace(id, uint32_t(images.size()));
            if (inserted)
            {
                frame.Assets()->WantTexture(id, 128.f, 1.f);
                images.push_back(image);
            }
            // 64 independent 128px tiles in a 1024px atlas; sampling clamps to the
            // half-texel interior, so no adjacent cookie can bleed through.
            const auto slot            = it->second;
            uniforms.SpotCookieRect[i] = glm::vec4(float(slot % 8) / 8, float(slot / 8) / 8, 1.f / 8, 1.f / 8);
        }
        if (images.empty())
            return;
        auto device = frame.GetDevice();
        if (resources.Cookies->GetDesc().Width != 1024)
        {
            TextureDesc desc;
            desc.Width = desc.Height = 1024;
            desc.Usage        = RenderHardware::TextureUsage::RenderTarget | RenderHardware::TextureUsage::Sampled;
            resources.Cookies = device->CreateTexture(desc);
        }
        const auto            target = graph.ImportTexture("Spot cookie atlas", resources.Cookies);
        std::vector<GraphUse> uses {{target, GraphAccess::ColorWrite}};
        for (auto image : images)
            uses.push_back({graph.ImportTexture("Spot cookie source", image), GraphAccess::SampledRead});
        auto         program = Shaders::Cookie().Program(frame.Services);
        auto         layout  = device->CreateBindGroupLayout({0, {{0, BindingType::CombinedTextureSampler}}});
        PipelineDesc desc;
        desc.Program           = program;
        desc.GroupLayouts      = {layout};
        desc.PushConstantBytes = 8;
        desc.ColorFormats      = {Format::RGBA8Unorm};
        desc.Rasterizer.Cull   = CullMode::None;
        desc.Blends.resize(1);
        auto pipeline = frame.Services.CachedPipeline(desc);
        graph.AddPass(
            "Spot cookie projection atlas",
            std::move(uses),
            [target, images, layout, pipeline, sampler = resources.CookieSampler](auto& c) {
                RenderingDesc render;
                render.Colors.push_back({c.Texture(target)});
                c.Commands.BeginRendering(render);
                c.Commands.BindPipeline(pipeline);
                for (uint32_t slot = 0; slot < images.size(); ++slot)
                {
                    uint32_t x = slot % 8 * 128, y = slot / 8 * 128;
                    c.Commands.SetViewport({float(x), float(y), 128, 128});
                    c.Commands.SetScissor({int32_t(x), int32_t(y), 128, 128});
                    glm::vec2 origin(x, y);
                    c.Commands.PushConstants(0, &origin, sizeof(origin));
                    BindGroupDesc group;
                    group.Layout = layout;
                    group.Entries.push_back({0, {}, 0, 0, images[slot], sampler});
                    c.Commands.BindGroup(c.Device.CreateBindGroup(group));
                    c.Commands.Draw(3);
                }
                c.Commands.EndRendering();
            },
            false,
            GraphPassKind::Graphics,
            RenderGraph::Recording::Parallel);
    }
    void BuildShadowPasses(RenderGraph& graph, RenderFrame& frame)
    {
        KANS_PROFILE_SCOPE("Shadow pass setup");
        auto& view = frame.View;
        auto        cameraWork     = view.SharedCameraWork;
        const auto  cameraRevision = frame.Assets() ? frame.Assets()->GetAssetManager().GetChangeRevision() : 0;
        const auto& cameraEye      = view.Scene.sceneCamera;
        if (frame.TraceShadows || !frame.RayShadowSlots.empty() || frame.RenderSource)
            cameraWork.reset();
        if (cameraWork)
            for (const auto& prior : cameraWork->Shadows)
                if (prior.View == cameraEye.viewMatrix && prior.Projection == cameraEye.camera.GetProjectionMatrix() &&
                    prior.Size == view.Viewport && prior.Layers == view.RenderLayers &&
                    prior.Revision == cameraRevision)
                {
                    view.Shadows                    = prior.Maps;
                    view.LightingUniforms           = prior.Lighting;
                    frame.ClusterPointShadowIndices = prior.Indices;
                    return;
                }
        bool retainSpotDepth = false;
        if (view.Scene.pointLights.empty() && view.Scene.pointLight.Shadows.Enabled)
            view.Scene.pointLights.push_back(view.Scene.pointLight);
        const auto directional = view.Scene.dirLight.Shadows.Validated();
        auto&      storage     = frame.Output.GetShadowStorage();
        if (storage && storage->World != frame.World.GetIdentity())
            storage.reset();
        const auto selected = storage ? SelectPointShadows(view.Scene, view.MaxShadowedPointLights, storage->PointSelection)
                                      : SelectPointShadows(view.Scene, view.MaxShadowedPointLights);
        const auto& camera = view.Scene.sceneCamera;
        const Frustum visible(DeviceProjection(camera.camera.GetProjectionMatrix(),
                                                frame.GetDevice()->GetCoordinateConventions()) * camera.viewMatrix);
        const auto oldTiles = storage && view.HalfRateSpotShadows ? storage->SpotSelection.Tiles :
                                                                   std::vector<SpotShadowTile>{};
        const auto spots       = AllocateSpotShadows(view.Scene,
                                                     view.SpotShadowAtlasSize,
                                                     view.MaxShadowedSpotLights,
                                                     storage ? &storage->SpotSelection : nullptr, &visible);
        const bool cookies = std::any_of(view.Scene.spotLights.begin(), view.Scene.spotLights.end(), [](const auto& l) {
            return l.Cookie.IsValid();
        });
        const bool dirEnabled  = directional.Enabled && glm::length(view.Scene.dirLight.Dirction) > 1e-6f;
        view.Shadows.reset();
        view.ShadowStats = {};
        auto requested = [](const auto& lights) {
            return std::count_if(lights.begin(), lights.end(), [](const auto& l) { return l.Shadows.Enabled; });
        };
        view.ShadowStats.SpotMapsRequested = uint32_t(requested(view.Scene.spotLights));
        view.ShadowStats.SpotMapsAssigned = uint32_t(spots.size());
        // Count the union. Fog and transparent receivers may retain a map for a traced light.
        uint32_t skipped = uint32_t(requested(view.Scene.pointLights) + requested(view.Scene.spotLights) +
                                    requested(view.Scene.areaLights) - selected.size() - spots.size());
        const auto initiallySkipped = skipped;
        for (uint32_t slot : frame.RayShadowSlots)
        {
            if (!slot) continue;
            if (slot >= 321)
                --skipped;
            else if (slot < 257 && view.Scene.pointLights[slot-1].Shadows.Enabled &&
                     std::find(selected.begin(), selected.end(), slot-1) == selected.end())
                --skipped;
            else if (slot >= 257 && view.Scene.spotLights[slot-257].Shadows.Enabled &&
                     std::none_of(spots.begin(), spots.end(), [&](auto& tile) { return tile.Light == slot-257; }))
                --skipped;
        }
        frame.AdditionalRayShadows = initiallySkipped - skipped + view.RayTracedShadows.MapsSkipped;
        view.ShadowStats.SkippedShadowLights = skipped;
        if (view.LightingUniforms)
        {
            view.LightingUniforms->ShadowInfo = glm::vec4(0);
            view.LightingUniforms->ShadowPass = glm::vec4(0);
            for (auto& rect : view.LightingUniforms->SpotShadowRect)
                rect = glm::vec4(0);
            for (auto& rect : view.LightingUniforms->SpotCookieRect)
                rect = glm::vec4(0);
            for (auto& index : view.LightingUniforms->PointShadowIndices)
                index = glm::vec4(-1);
        }
        if (!dirEnabled && selected.empty() && spots.empty() && !cookies)
        {
            // Drop full-size maps when no light uses them; submitted frames retain their own handles.
            frame.Output.GetShadowStorage().reset();
            return;
        }
        auto       device   = frame.GetDevice();
        const auto fallback = frame.Assets() ? frame.Assets()->GetShadowFallback() : CreateShadowFallback(*device);
        if (!storage)
        {
            storage = std::make_shared<ShadowResources>(*fallback);
            storage->World         = frame.World.GetIdentity();
            storage->SpotSelection = {ShadowPowerOfTwo(std::clamp(view.SpotShadowAtlasSize, 64u, 4096u)), spots};
        }
        storage->PointSelection.clear();
        for (auto index : selected)
            storage->PointSelection.push_back(uint64_t(view.Scene.pointLights[index].EntityID));
        ++storage->Frame;
        UpdateShadowMotion(
            storage->SpotMotion, view.Scene.spotLights, EngineSpotLightLimit, [](const SpotLight& light) {
                return ShadowLightMotion {light.Position, light.Direction, light.Up, ShadowStillFrames};
            });
        UpdateShadowMotion(
            storage->PointMotion, view.Scene.pointLights, EnginePointLightLimit, [](const PointLight& light) {
                return ShadowLightMotion {light.Position, {}, {}, ShadowStillFrames};
            });
        if (!dirEnabled)
            storage->Directional = fallback->Directional;
        for (size_t slot = selected.size(); slot < storage->Points.size(); ++slot)
            storage->Points[slot] = fallback->Points[slot];
        if (spots.empty())
            storage->Spots = fallback->Spots;
        if (!cookies)
            storage->Cookies = fallback->Cookies;
        auto shadows = storage;
        PollShadowClusters(frame, shadows->Clusters);
        for (auto it = shadows->Feedback.begin(); it != shadows->Feedback.end();)
            it = shadows->PointMotion.count(std::get<0>(it->first)) ?
                     std::next(it) : shadows->Feedback.erase(it);
        if (frame.DrawCache)
        {
            if (!shadows->DrawPreparation)
                shadows->DrawPreparation = std::make_shared<ShadowDrawCache>();
            auto& passes = shadows->DrawPreparation->CpuPasses;
            for (auto it = passes.begin(); it != passes.end();)
                if (it->second.LastUsed + 1 < shadows->Frame)
                    it = passes.erase(it);
                else
                    ++it;
        }
        else
            shadows->DrawPreparation.reset();
        if (frame.GpuCulling && frame.GpuCulling->Latest())
        {
            const auto& sample = *frame.GpuCulling->Latest();
            for (auto& [key, cache] : shadows->StaticCaches)
                if (cache.CasterCullFrame == sample.Frame)
                {
                    const auto counts = std::find_if(sample.Shadows.begin(),
                                                     sample.Shadows.end(),
                                                     [&cache = cache](const auto& pass) {
                                                         return cache.CullName == pass.Name;
                                                     });
                    if (counts != sample.Shadows.end())
                        cache.Casters = counts->StaticCastersRendered;
                    cache.CasterCullFrame = 0;
                }
        }
        view.Shadows               = shadows;
        const auto shadowUniforms  = MakeLightingUniforms(view.Scene);
        auto       uniforms        = view.LightingUniforms.value_or(shadowUniforms);
        const auto row             = glm::transpose(view.Scene.sceneCamera.viewMatrix);
        uniforms.ShadowCameraDepth = -row[2];
        uniforms.ShadowInfo        = glm::vec4(0);
        for (auto& rect : uniforms.SpotShadowRect)
            rect = glm::vec4(0);
        for (auto& rect : uniforms.SpotCookieRect)
            rect = glm::vec4(0);
        BuildSpotCookies(graph, frame, *shadows, uniforms);
        if (std::none_of(
                std::begin(uniforms.SpotCookieRect), std::end(uniforms.SpotCookieRect), [](auto r) { return r.z > 0; }))
            shadows->Cookies = fallback->Cookies;
        for (auto& indices : uniforms.PointShadowIndices)
            indices = glm::vec4(-1);
        auto shadowHidden = [&]() {
            auto hidden = view.HiddenHierarchy;
            for (UUID id : view.ShadowOnly)
                hidden.erase(id);
            return hidden;
        };
        auto unbatched =
            frame.BatchedShadowDraws ?
                std::vector<RenderWorld::DrawProxy>() :
                frame.World.CollectDraws(0, view.ShadowOnly.empty() ? view.HiddenHierarchy : shadowHidden());
        auto& proxies   = frame.BatchedShadowDraws ? *frame.BatchedShadowDraws : unbatched;
        for (const auto& draw : view.Draws)
            if ((draw.Sprite || draw.RibbonOrder) && draw.CastShadows && draw.Ready &&
                !(draw.RibbonOrder && frame.BatchedShadowDraws &&
                  std::any_of(proxies.begin(), proxies.end(), [&](const auto& p) { return p.Mesh == draw.Mesh; })))
            {
                RenderWorld::DrawProxy proxy {draw.Mesh,
                                              draw.Material,
                                              draw.Section,
                                              draw.Transform,
                                              draw.LocalBounds,
                                              draw.LocalBounds.Transformed(draw.Transform),
                                              draw.EntityID,
                                              draw.InstanceRoot};
                if (draw.HasWorldBounds)
                    proxy.WorldBounds = draw.WorldBounds;
                proxy.SkinPose   = draw.SkinPose;
                proxy.Sprite = draw.Sprite;
                proxy.Parameters = draw.Parameters;
                if (draw.Sprite &&
                    (draw.Sprite->Facing.ShadowFacesLight || draw.Sprite->Facing.Billboard != SpriteBillboard::Off))
                {
                    const auto      pivot    = glm::vec3(draw.Sprite->EntityTransform[3]);
                    const auto      extent   = glm::abs(proxy.WorldBounds.Max - pivot);
                    const auto      opposite = glm::abs(proxy.WorldBounds.Min - pivot);
                    const glm::vec3 radius(glm::length(glm::max(extent, opposite)));
                    proxy.WorldBounds.Min = pivot - radius;
                    proxy.WorldBounds.Max = pivot + radius;
                }
                proxies.push_back(std::move(proxy));
            }
        const bool gpuShadows  = !view.LayerLights && frame.GpuCulling && GpuMeshCulling::Fits(*device, proxies.size());
        const auto environment = frame.GetMaterialEnvironment();
        const auto           cascades =
            dirEnabled ? BuildShadowCascades(view.Scene.sceneCamera, view.Scene.dirLight.Dirction, directional) :
                         std::array<ShadowCascade, 4> {};
        const glm::vec3      directions[] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        const glm::vec3      ups[]        = {{0, -1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, -1, 0}};
        std::vector<Frustum> staticFrusta;
        if (!gpuShadows && view.CacheStaticShadows && std::any_of(proxies.begin(), proxies.end(), [](const auto& p) {
                return p.RenderMobility == Mobility::Static;
            }))
        {
            if (dirEnabled)
            {
                for (uint32_t i = 0; i < directional.Cascades && cascades[i].TexelSize > 0; ++i)
                    staticFrusta.emplace_back(cascades[i].ViewProjection);
            }
            // Static depth survives spot reselection. Keep the caster signature independent of
            // the current winners while still rejecting geometry before resolving its bindings.
            if (!spots.empty())
                for (uint32_t i = 0; i < std::min(view.Scene.spotLights.size(), size_t(EngineSpotLightLimit)); ++i)
                    if (const auto& light = view.Scene.spotLights[i];
                        light.Shadows.Enabled && std::isfinite(glm::dot(light.Position, light.Position)))
                        staticFrusta.emplace_back(uniforms.SpotViewProjection[i]);
            for (const auto index : selected)
            {
                const auto& light    = view.Scene.pointLights[index];
                const auto  settings = light.Shadows.Validated();
                const auto  projection =
                    DeviceTextureProjection(glm::perspective(glm::radians(90.f), 1.f, .01f, settings.MaxDistance),
                                            device->GetCoordinateConventions());
                for (unsigned face = 0; face < 6; ++face)
                    staticFrusta.emplace_back(
                        projection * glm::lookAt(light.Position, light.Position + directions[face], ups[face]));
            }
        }
        std::vector<size_t> staticCasters, movableCasters, allCasters;
        staticCasters.reserve(proxies.size());
        movableCasters.reserve(proxies.size());
        allCasters.reserve(proxies.size());
        std::string casterKey;
        std::vector<std::shared_ptr<const void>> casterResources;
        std::unordered_set<const void*>    retained;
        const auto                         add = [&](const auto& value) {
            casterKey.append(reinterpret_cast<const char*>(&value), sizeof(value));
        };
        const auto resource = [&](const auto& value) {
            add(value.get());
            if (value && retained.insert(value.get()).second)
                casterResources.push_back(value);
        };
        // Resolve material identity once per frame, never once per light. Custom vertex/shadow programs,
        // parameter drivers and render textures may change without an entity transform notification.
        std::unordered_map<AssetID, bool> staticMaterials;
        struct CasterMeshResource
        {
            const GpuMesh*                                 Mesh = nullptr;
            std::optional<std::shared_ptr<StaticGeometry>> Geometry;
        };
        std::map<MeshKey, CasterMeshResource>        casterMeshes;
        std::unordered_map<const GpuMesh*, uint32_t> staticMeshIndices;
        const auto casterMeshResource = [&](const MeshKey& key) -> CasterMeshResource& {
            const auto [entry, inserted] = casterMeshes.try_emplace(key);
            if (inserted)
                entry->second.Mesh = frame.GetMesh(key, false);
            return entry->second;
        };
        const auto casterMesh     = [&](const MeshKey& key) { return casterMeshResource(key).Mesh; };
        std::vector<uint8_t> lods;
        const auto           lodOf          = [&](size_t index) { return lods.empty() ? uint8_t(0) : lods[index]; };
        bool staticDithered = false;
        auto*      selection      = shadows->DrawPreparation ? &shadows->DrawPreparation->StaticCasters : nullptr;
        // CPU frusta can change which candidates reach resource resolution. For GPU
        // culling the frusta only affect the individual views, leaving this key camera-independent.
        bool cacheSelection =
            selection && gpuShadows && view.CacheStaticShadows && frame.Assets() && view.Highlights.Isolate.empty() &&
            view.MaterialResources.empty() &&
            (view.MeshResources.empty() ||
             (frame.BatchedShadowDraws &&
              std::all_of(view.MeshResources.begin(), view.MeshResources.end(), [](const auto& entry) {
                  const auto& key = entry.first;
                  return key.IsValid() && !key.Asset.IsValid() && !key.Runtime && !key.Stream;
              })));
        const auto assetRevision   = cacheSelection ? frame.Assets()->GetAssetManager().GetChangeRevision() : 0;
        const auto samplerRevision = cacheSelection ? frame.Assets()->GetMaterialSamplerRevision() : 0;
        bool       sameSelection   = cacheSelection && selection->Owner.lock() == view.Assets &&
                                     selection->Assets == assetRevision && selection->Samplers == samplerRevision &&
                                     selection->MipBias == frame.MaterialMipBias &&
                                     selection->BatchedMeshes == view.MeshResources;
        std::vector<size_t> candidates;
        candidates.reserve(proxies.size());
        {
            KANS_PROFILE_SCOPE("Validate static shadow caster inputs");
            for (size_t i = 0; i < proxies.size(); ++i)
            {
                const auto& proxy = proxies[i];
                if (!proxy.CastShadows)
                    continue;
                if (frame.MeshLodsEnabled)
                {
                    const auto* mesh = casterMesh(proxy.Mesh);
                    if (proxy.CullScreenSize > 0.f &&
                        frame.DetailCulled(proxy.CullScreenSize,
                                           mesh && !proxy.SkinPose ? mesh->LocalBounds.Transformed(proxy.Transform) :
                                                                     proxy.WorldBounds))
                        continue;
                    const auto lod = mesh ? frame.ShadowLodFor(*mesh, proxy) : 0;
                    if (lod)
                    {
                        if (lods.empty())
                            lods.resize(proxies.size());
                        lods[i] = uint8_t(lod);
                    }
                }
                allCasters.push_back(i);
                if (!view.CacheStaticShadows || !frame.Assets() || proxy.RenderMobility != Mobility::Static ||
                    (!gpuShadows && std::none_of(staticFrusta.begin(),
                                                 staticFrusta.end(),
                                                 [&](const auto& f) { return f.Intersects(proxy.WorldBounds); })) ||
                    !frame.IsStaticShadowCaster(proxy))
                    continue;
                cacheSelection &= !proxy.Mesh.Runtime && !proxy.Mesh.Stream;
                const auto slot = candidates.size();
                sameSelection   = sameSelection && cacheSelection && slot < selection->Candidates.size() &&
                                  selection->Candidates[slot].Matches(i, proxy);
                candidates.push_back(i);
            }
        }
        const bool reusedSelection = sameSelection && candidates.size() == selection->Candidates.size() &&
                                     assetRevision == frame.Assets()->GetAssetManager().GetChangeRevision();
        if (reusedSelection)
        {
            staticCasters  = selection->Casters;
            staticDithered = selection->Dithered;
            ++frame.DrawPreparation.ShadowCasterKeyHits;
        }
        else
        {
            KANS_PROFILE_SCOPE("Classify static shadow casters and build depth key");
            casterKey.reserve(candidates.size() * 128);
            add(frame.MaterialMipBias);
            for (const auto i : candidates)
            {
                const auto&    proxy    = proxies[i];
                const GpuMesh* mesh     = casterMesh(proxy.Mesh);
                bool           eligible = mesh && !mesh->Skin && mesh->MorphTargets.empty();
                if (eligible)
                {
                    const auto [material, newMaterial] = staticMaterials.try_emplace(proxy.Material, false);
                    if (newMaterial)
                    {
                        const auto* bindings = frame.GetBindings(proxy.Material, false);
                        const auto* shader   = bindings ? frame.GetShader(proxy.Material, bindings->Shader) : nullptr;
                        if (!shader || !IsStandardShader(bindings->Shader))
                        {
                            continue;
                        }
                        bool stable = true;
                        for (const auto& texture : bindings->Textures)
                            if (texture.second.IsValid())
                            {
                                const auto asset =
                                    frame.Assets()->GetAssetManager().Request<TextureAsset>(texture.second);
                                if (!asset.IsReady() || asset.Asset->Resident().RenderTexture)
                                    stable = false;
                            }
                        const auto alphaMode = bindings->Render.AlphaMode;
                        const bool usesAlpha =
                            alphaMode == MaterialAlphaMode::Mask || alphaMode == MaterialAlphaMode::Dithered;
                        BindGroupDesc resolved;
                        bool          complete = true;
                        const auto group = stable ? frame.Assets()->GetMaterialGroup(*shader,
                                                                                     *bindings,
                                                                                     &complete,
                                                                                     frame.MaterialMipBias,
                                                                                     usesAlpha ? &resolved : nullptr,
                                                                                     bool(shadows->DrawPreparation)) :
                                                    nullptr;
                        stable &= complete && bool(group);
                        material->second = stable;
                        if (stable)
                        {
                            staticDithered |= bindings->Render.AlphaMode == MaterialAlphaMode::Dithered;
                            resource(shader->Program);
                            // Standard depth reads base-color alpha. Other sampled images and their descriptor
                            // groups can change residency without affecting the cached depth.
                            if (usesAlpha)
                                for (const auto& entry : resolved.Entries)
                                    if (entry.Slot == 1 && entry.TextureResource)
                                    {
                                        resource(entry.TextureResource);
                                        resource(entry.SamplerResource);
                                    }
                            add(bindings->Blocks.size());
                            for (const auto& block : bindings->Blocks)
                            {
                                add(block.first);
                                resource(block.second.Resource());
                                add(block.second.Revision());
                            }
                            add(bindings->Render.AlphaMode);
                            add(bindings->Render.AlphaCutoff);
                            add(bindings->Render.DoubleSided);
                        }
                    }
                    eligible = material->second;
                }
                if (!eligible)
                {
                    continue;
                }
                staticCasters.push_back(i);
                add(uint64_t(proxy.EntityID));
                add(uint64_t(proxy.InstanceRoot));
                add(proxy.Section);
                add(uint64_t(proxy.Material.GetSourceID().GetUUID()));
                add(proxy.Material.GetLocalID());
                add(frame.IncludesSection(proxy.EntityID, proxy.InstanceRoot, mesh, proxy.Section));
                add(proxy.Transform);
                add(proxy.WorldBounds.Min);
                add(proxy.WorldBounds.Max);
                const auto [index, firstUse] = staticMeshIndices.try_emplace(mesh, uint32_t(staticMeshIndices.size()));
                add(index->second);
                if (firstUse)
                {
                    add(mesh->VertexBindings.size());
                    add(mesh->Attributes.size());
                    for (const auto& binding : mesh->VertexBindings)
                    {
                        add(binding.Slot);
                        add(binding.Stride);
                        add(binding.PerInstance);
                    }
                    for (const auto& attribute : mesh->Attributes)
                    {
                        add(attribute.Location);
                        add(attribute.BufferSlot);
                        add(attribute.Offset);
                        add(attribute.Type);
                    }
                    // Keep the product generation (or supplied buffer) alive without
                    // materializing per-mesh streams just to build the shadow cache key.
                    resource(mesh->GeometryIdentity());
                    if (!mesh->DeferredSource)
                        resource(mesh->Indices);
                    add(mesh->Sections.size());
                    for (const auto& section : mesh->Sections)
                    {
                        add(section.FirstIndex);
                        add(section.IndexCount);
                    }
                }
            }
            if (selection)
            {
                *selection = {};
                if (cacheSelection && assetRevision == frame.Assets()->GetAssetManager().GetChangeRevision())
                {
                    ++frame.DrawPreparation.ShadowCasterKeyBuilds;
                    selection->Owner         = view.Assets;
                    selection->Assets        = assetRevision;
                    selection->Samplers      = samplerRevision;
                    selection->MipBias       = frame.MaterialMipBias;
                    selection->BatchedMeshes = view.MeshResources;
                    selection->Dithered      = staticDithered;
                    selection->Casters       = staticCasters;
                    selection->Candidates.reserve(candidates.size());
                    for (const auto i : candidates)
                    {
                        const auto& proxy = proxies[i];
                        selection->Candidates.push_back({i,
                                                         proxy.Mesh,
                                                         proxy.Material,
                                                         proxy.EntityID,
                                                         proxy.InstanceRoot,
                                                         proxy.Section,
                                                         proxy.Transform,
                                                         proxy.WorldBounds});
                    }
                }
            }
        }
        std::set_difference(allCasters.begin(),
                            allCasters.end(),
                            staticCasters.begin(),
                            staticCasters.end(),
                            std::back_inserter(movableCasters));
        Bounds   movableBounds;
        uint64_t movableSections    = 0;
        bool     movableBoundsKnown = true;
        for (const auto index : movableCasters)
        {
            const auto& proxy = proxies[index];
            movableBounds.Expand(proxy.WorldBounds);
            movableBoundsKnown &= proxy.WorldBounds.IsValid();
            movableSections += proxy.SectionCount;
        }
        if (!reusedSelection && casterKey != shadows->StaticCasterKey)
        {
            ++shadows->StaticRevision;
            shadows->StaticCasterKey       = std::move(casterKey);
            shadows->StaticCasterResources = std::move(casterResources);
        }
        if (!lods.empty() || !shadows->StaticCasterLods.empty())
        {
            std::vector<uint8_t> selected;
            if (!lods.empty())
            {
                selected.reserve(staticCasters.size());
                for (auto index : staticCasters)
                    selected.push_back(lodOf(index));
                if (std::none_of(selected.begin(), selected.end(), [](auto lod) { return lod != 0; }))
                    selected.clear();
            }
            if (shadows->StaticCasterLods != selected)
            {
                ++shadows->StaticRevision;
                shadows->StaticCasterLods = std::move(selected);
            }
        }
        if (staticCasters.empty())
        {
            shadows->StaticCaches.clear();
            shadows->StaticImages.clear();
            shadows->StaticCasterResources.clear();
        }
        uint32_t remainingPointFaces = view.StaticPointFaceBudget;
        std::unordered_set<std::string>                     usedCaches;
        std::unordered_set<const RenderHardware::Texture*>  usedImages;
        std::map<const RenderHardware::Texture*, GraphPass> previousLivePass;
        const auto*                                         vfx = frame.World.GetVfxWorld();
        const bool                                          movableExtras =
            (vfx && !vfx->Instances().empty()) ||
            std::any_of(view.Texts.begin(), view.Texts.end(), [](const auto& text) { return text.Style.CastShadows; });
        struct PreparedCaster
        {
            CasterMeshResource*                            MeshResource = nullptr;
            bool                                           Resolved = false;
            InstanceDrawKey                                InstanceKey;
            const GpuMesh*                                 Mesh     = nullptr;
            const GpuMaterialBindings*                     Bindings = nullptr;
            const GpuShader*                               Shader   = nullptr;
            const GpuShaderPass*                           Caster   = nullptr;
            UniformRange                                   Object;
            std::shared_ptr<StaticGeometry>                Geometry;
            std::shared_ptr<BindlessMaterial>              Bindless;
            glm::mat4                                      NormalMatrix {1};
            RenderHardware::Handle<RenderHardware::Buffer> Palette;
            std::optional<uint64_t>                        Generation;
        };
        struct CasterMaterial
        {
            const GpuMaterialBindings* Bindings = nullptr;
            const GpuShader*           Shader   = nullptr;
            const GpuShaderPass*       Pass     = nullptr;
            std::shared_ptr<BindlessMaterial> Bindless;
        };
        std::unordered_map<AssetID, CasterMaterial> casterMaterials;
        const auto                                  resolveMaterial = [&](AssetID material) -> CasterMaterial {
            const auto* bindings = frame.GetBindings(material, false);
            const auto* shader   = bindings ? frame.GetShader(material, bindings->Shader) : nullptr;
            if (!shader || shader->Domain != ShaderDomain::Surface)
                return {};
            bool authored = false;
            for (const auto& pass : shader->Passes)
                if (pass.Tag == "ShadowCaster")
                {
                    authored = true;
                    if (bindings->PassEnabled(pass.Name))
                        return {bindings, shader, &pass};
                }
            if (authored)
                return {};
            if (gpuShadows && IsStandardShader(bindings->Shader))
                return {bindings, shader, nullptr};
            // Preserve texture alpha, UV transforms and vertex colour in the Standard fallback.
            bindings = frame.GetBindings(material, true);
            shader   = bindings ? frame.GetShader(material, bindings->Shader) : nullptr;
            return shader ? CasterMaterial {bindings, shader, nullptr} : CasterMaterial {};
        };
        std::vector<PreparedCaster>    prepared(proxies.size());
        Handle<RenderHardware::Shader> depthProgram, skinnedDepthProgram, bindlessDepthProgram;
        const auto                     indirect = device->GetIndirectCapabilities();
        const bool poolGeometry     = indirect.MultiDraw && indirect.FirstInstance && indirect.MaxDrawCount > 1;
        const bool useBindlessMasks = gpuShadows && device->GetBindlessTextureLimit();
        const auto opaque           = [](const PreparedCaster& entry) {
            return entry.Bindings->Render.AlphaMode == MaterialAlphaMode::Opaque;
        };
        const auto                     materialFor      = [&](AssetID id) -> const CasterMaterial& {
            const auto [material, inserted] = casterMaterials.try_emplace(id);
            auto& value                     = material->second;
            if (inserted)
            {
                value = resolveMaterial(id);
                if (useBindlessMasks && value.Bindings && !value.Pass &&
                    value.Bindings->Render.AlphaMode == MaterialAlphaMode::Mask)
                    value.Bindless =
                        frame.Assets()->GetBindlessMaterial(*value.Shader, *value.Bindings, frame.MaterialMipBias);
            }
            return value;
        };
        MeshInstanceBatches            casterBatches;
        std::vector<InstanceMatrices>  shadowMatrices;
        FrameDeformation skinning(graph, frame.Assets(), *device, &view.ShadowStats);
        const auto*                        skinningSwitch = std::getenv("KANS_SHADOW_SKINNING");
        const bool                         shareSkinning  = !skinningSwitch || std::string_view(skinningSwitch) != "0";
        std::unordered_set<const GpuMesh*> authoredDeformation;
        if (shareSkinning)
            for (auto i : movableCasters)
            {
                const auto& proxy = proxies[i];
                const auto* mesh  = casterMesh(proxy.Mesh);
                if (mesh && mesh->Skin && materialFor(proxy.Material).Pass)
                    authoredDeformation.insert(mesh);
            }
        struct CasterList
        {
            uint64_t SceneKey = 0;
            uint32_t LargestSection = 0;
            std::shared_ptr<const ShadowDrawCache::CasterTopology> Topology;
            struct Group
            {
                Bounds Box;
                uint64_t Sections;
            };
            std::vector<Group> Groups;
            uint64_t CpuSections = 0;
            struct Table
            {
                Handle<RenderHardware::Buffer> BatchData;
                std::optional<uint32_t> BatchTableOffset;
            };
            std::map<std::vector<uint8_t>, Table> Tables;
            uint64_t                                               BoundsRevision = 0;
        };
        std::unordered_map<const std::vector<size_t>*, CasterList> lists;
        std::vector<ShadowDrawCache::CpuPass::BatchInput>          cpuBatchInputs;
        std::vector<ShadowDrawCache::CpuPass::CasterVisibility>    testedCasters;
        std::optional<GraphBuffer>                                 gpuSource;
        std::shared_ptr<GpuMeshCulling::ShadowBatch>               shadowBatch;
        std::map<std::array<uint32_t, 3>, UniformRange>            gpuObjects;
        bool                                                       triedShadowBatch = false;
        const auto                                                 prepareCaster = [&](size_t casterIndex) {
            const auto& proxy = proxies[casterIndex];
            auto&       entry = prepared[casterIndex];
            if (entry.Resolved)
                return;
            entry.Resolved   = true;
            auto&       meshResource = casterMeshResource(proxy.Mesh);
            const auto* mesh         = meshResource.Mesh;
            if (!mesh || proxy.Section >= mesh->Sections.size() ||
                !frame.IncludesSection(proxy.EntityID, proxy.InstanceRoot, mesh, proxy.Section))
                return;
            const auto& material = materialFor(proxy.Material);
            const auto* bindings = material.Bindings;
            const auto* shader   = material.Shader;
            const auto* caster   = material.Pass;
            if (!shader)
                return;
            entry.Mesh     = mesh;
            entry.MeshResource = &meshResource;
            entry.Bindings = bindings;
            entry.Shader   = shader;
            entry.Caster   = caster;
            entry.Bindless = material.Bindless;
            if (proxy.Sprite)
                entry.NormalMatrix = proxy.Sprite->Instance(proxy.Transform);
            else if (caster)
                entry.NormalMatrix = glm::transpose(glm::inverse(proxy.Transform));
            if (mesh->Skin)
                entry.Palette = frame.Assets()->GetSkinningPalette(proxy.SkinPose, mesh);
            if (!mesh->Skin && mesh->MorphTargets.empty() && !proxy.Parameters)
                entry.InstanceKey = {
                    mesh, bindings, proxy.Section, uint32_t(proxy.Sprite && proxy.Sprite->Facing.BothSides)};
        };
        using CasterInput = ShadowDrawCache::CasterInput;
        std::vector<std::optional<CasterInput>> frameInputs;
        const auto                              makeCasterInput = [&](size_t i) -> CasterInput {
            const auto&                  proxy = proxies[i];
            ShadowDrawCache::CasterInput input {i, {}, 0, 0, false, false};
            if (gpuShadows)
            {
                prepareCaster(i);
                auto& entry = prepared[i];
                if (!proxy.Sprite && entry.Mesh && !entry.Caster && !entry.Mesh->Skin &&
                    entry.Mesh->MorphTargets.empty() &&
                    (opaque(entry) ? UsesCanonicalPosition(*entry.Mesh) :
                                     !proxy.Parameters && !entry.Bindings->Blocks.empty()) &&
                    !IsTransparentMaterial(entry.Bindings->Render.AlphaMode) &&
                    IsStandardShader(entry.Bindings->Shader))
                {
                    const auto&    render        = entry.Bindings->Render;
                    const bool     bindless      = bool(entry.Bindless);
                    const auto*    alphaMaterial = opaque(entry) || bindless ? nullptr : entry.Bindings;
                    const uint32_t state         = uint32_t(render.AlphaMode) |
                                                   (opaque(entry) ? 0u : uint32_t(render.DoubleSided) << 8) |
                                                   uint32_t(bindless) << 9;
                    if (poolGeometry)
                    {
                        auto& geometry = entry.MeshResource->Geometry;
                        if (!shadows->DrawPreparation || !geometry)
                            geometry = frame.Assets()->GetStaticGeometry(proxy.Mesh, *entry.Mesh);
                        entry.Geometry = *geometry;
                    }
                    input.Gpu               = true;
                    input.GpuKey            = {entry.Mesh, alphaMaterial, proxy.Section, state};
                    input.DoubleSidedOpaque = opaque(entry) && render.DoubleSided;
                    input.Geometry = entry.Geometry ? reinterpret_cast<uintptr_t>(entry.Geometry->Indices.get()) :
                                                      reinterpret_cast<uintptr_t>(entry.Mesh);
                    if (alphaMaterial)
                        std::memcpy(&input.Cutoff, &render.AlphaCutoff, sizeof(input.Cutoff));
                }
            }
            return input;
        };
        const auto casterInput = [&](size_t i) -> CasterInput {
            if (frameInputs.empty())
                return makeCasterInput(i);
            auto& input = frameInputs[i];
            if (!input)
                input = makeCasterInput(i);
            return *input;
        };
        const auto prepareList = [&](const std::vector<size_t>& indices) -> CasterList& {
            const auto [it, inserted] = lists.try_emplace(&indices);
            auto& list                = it->second;
            if (!inserted)
                return list;
            KANS_PROFILE_SCOPE("Prepare shadow caster list");
            const size_t kind   = &indices == &allCasters ? 0 : &indices == &staticCasters ? 1 : 2;
            auto*        cached = shadows->DrawPreparation ? &shadows->DrawPreparation->Lists[kind] : nullptr;
            if (cached && gpuShadows && frameInputs.empty())
                frameInputs.resize(proxies.size());
            const bool haveAssets = bool(frame.Assets());
            const auto matches    = [&] {
                KANS_PROFILE_SCOPE("Validate shadow list inputs");
                return cached && *cached && haveAssets && (*cached)->Inputs.size() == indices.size() &&
                       std::equal(indices.begin(),
                                  indices.end(),
                                  (*cached)->Inputs.begin(),
                                  [&](size_t index, const CasterInput& input) { return casterInput(index) == input; });
            }();
            {
                KANS_PROFILE_SCOPE("Validate or build shadow topology");
                if (matches)
                    list.Topology = *cached;
                else
                {
                    auto topology = std::make_shared<ShadowDrawCache::CasterTopology>();
                    if (haveAssets)
                    {
                        topology->Inputs.reserve(indices.size());
                        for (const auto i : indices)
                            topology->Inputs.push_back(casterInput(i));
                    }
                    for (const auto& input : topology->Inputs)
                    {
                        if (input.Gpu)
                        {
                            topology->Gpu.Add(input.Index, input.GpuKey);
                            topology->DoubleSidedOpaque |= input.DoubleSidedOpaque;
                            ++topology->Instances;
                        }
                        else
                            topology->Cpu.push_back(input.Index);
                    }

                    // These shaders write depth only. Group their arguments by buffers and pipeline state.
                    using SubmissionKey = std::tuple<uintptr_t, uintptr_t, uint32_t, uint32_t>;
                    std::map<SubmissionKey, size_t>           submissions;
                    std::unordered_set<const StaticGeometry*> retained;
                    auto                                      candidate = topology->Inputs.begin();
                    for (size_t i = 0; i < topology->Gpu.Groups.size(); ++i)
                    {
                        const auto first = topology->Gpu.Groups[i].First;
                        while (candidate->Index != first)
                            ++candidate;
                        const SubmissionKey key {candidate->Geometry,
                                                 reinterpret_cast<uintptr_t>(candidate->GpuKey.Material),
                                                 candidate->GpuKey.State,
                                                 candidate->Cutoff};
                        const auto [group, fresh] = submissions.try_emplace(key, topology->Submissions.size());
                        if (fresh)
                            topology->Submissions.emplace_back();
                        topology->Submissions[group->second].push_back(i);
                        const auto& entry = prepared[first];
                        if (entry.Geometry && retained.insert(entry.Geometry.get()).second)
                        {
                            if (!topology->Geometry)
                                topology->Geometry = std::make_shared<std::vector<std::shared_ptr<StaticGeometry>>>();
                            topology->Geometry->push_back(entry.Geometry);
                        }
                    }
                    list.Topology = std::move(topology);
                    if (cached)
                        *cached = list.Topology;
                }
            }
            if (cached)
            {
                // A moving CPU caster can change visibility without invalidating GPU submissions.
                auto&       bounds = shadows->DrawPreparation->BoundsByList[kind];
                const auto& cpu    = list.Topology->Cpu;
                if (!std::equal(cpu.begin(),
                                cpu.end(),
                                bounds.Inputs.begin(),
                                bounds.Inputs.end(),
                                [&](size_t index, const auto& input) { return input.Matches(proxies[index]); }))
                {
                    bounds.Inputs.clear();
                    bounds.Inputs.reserve(cpu.size());
                    for (const auto i : cpu)
                        bounds.Inputs.push_back({proxies[i].WorldBounds, proxies[i].SectionCount});
                    ++bounds.Revision;
                }
                list.BoundsRevision = bounds.Revision;
            }
            for (auto i : list.Topology->Cpu)
                list.CpuSections += proxies[i].SectionCount;
            for (const auto& batch : list.Topology->Gpu.Groups)
            {
                Bounds combined = proxies[batch.First].WorldBounds;
                uint64_t sections = proxies[batch.First].SectionCount;
                for (auto i : batch.Rest)
                {
                    sections += proxies[i].SectionCount;
                    if (!combined.IsValid() || !proxies[i].WorldBounds.IsValid())
                    {
                        combined = {};
                        continue;
                    }
                    combined.Expand(proxies[i].WorldBounds);
                }
                list.Groups.push_back({combined, sections});
            }
            // Compute one density estimate and scene fingerprint for all faces sharing this list.
            if (view.ClusterCulling == ClusterMode::Auto && !selected.empty() && list.Topology->Instances)
            {
                list.SceneKey = shadows->StaticRevision;
                const auto mix = [&](uint64_t word) {
                    list.SceneKey = (list.SceneKey ^ word) * 1099511628211ull;
                };
                for (const auto& input : list.Topology->Inputs)
                {
                    if (!input.Gpu)
                        continue;
                    const auto i = input.Index;
                    const auto& proxy = proxies[i];
                    const auto* mesh = prepared[i].Mesh;
                    if (!mesh->MeshletCount && mesh->DeferredSource)
                        mesh->UploadMeshlets(BuildMeshlets(mesh->DeferredSource->GetGeometry()));
                    list.LargestSection = (std::max)(list.LargestSection, mesh->SectionMeshlets(proxy.Section, lodOf(i)));
                    mix(reinterpret_cast<uintptr_t>(mesh));
                    mix(reinterpret_cast<uintptr_t>(mesh->Meshlets.get()));
                    mix(proxy.Section);
                    mix(lodOf(i));
                    mix(input.GpuKey.State);
                    for (unsigned col = 0; col < 4; ++col)
                        for (unsigned row = 0; row < 4; ++row)
                            mix(glm::floatBitsToUint(proxy.Transform[col][row]));
                }
            }
            if ((list.Topology->Instances || (gpuShadows && view.ClusterCulling == ClusterMode::On)) && !gpuSource)
            {
                KANS_PROFILE_SCOPE("Upload shadow cull source");
                auto&                        source = frame.GpuCulling->Shadows;
                std::vector<GpuMeshInstance> instances(proxies.size());
                for (const auto i : allCasters)
                {
                    const auto& proxy = proxies[i];
                    instances[i]      = GpuMeshInstance::Make(
                        proxy.Transform, proxy.WorldBounds, proxy.SectionCount, source.Previous(i));
                    const auto& material = materialFor(proxy.Material);
                    if (material.Bindless)
                        instances[i].Matrices.NormalMatrix[3][3] = float(material.Bindless->Index);
                    else if (material.Bindings && material.Bindings->Render.AlphaMode == MaterialAlphaMode::Opaque)
                        instances[i].Matrices.NormalMatrix[3][3] = material.Bindings->Render.DoubleSided ? 1.f : 0.f;
                }
                gpuSource = source.Update(graph, *device, std::move(instances));
            }
            return list;
        };
        const auto environmentSampler = frame.Services.GetMaterialEnvironmentSampler();
        std::map<std::tuple<bool, bool, float, float>, Handle<RenderHardware::Pipeline>> opaquePipelines;
        std::map<const RenderHardware::Pipeline*, Handle<RenderHardware::BindGroup>> opaqueGroups;
        const auto alignment = device->GetBufferBindingAlignment(BindingType::UniformBuffer);
        const auto stride = (sizeof(shadowUniforms) + alignment - 1) / alignment * alignment;
        UniformRange faceBlock;
        size_t remainingFaces = 0;
        size_t pointSlot = 0;
        bool skippedFace = false, emptyStaticFace = false;
        std::optional<uint64_t> staticSections;
        auto       recordGeometry     = [&](std::string                            name,
                                            const Handle<RenderHardware::Texture>& texture,
                                            uint32_t                               face,
                                            uint32_t                               cascade,
                                            const glm::mat4&                       matrix,
                                            ShadowSettings                         settings,
                                            glm::vec4                              position,
                                            bool                                   point,
                                            const SpotShadowTile*                  spot,
                                            const std::vector<size_t>&             indices,
                                            bool                                   staticOnly,
                                            bool                                   preserveDepth,
                                            ShadowPassStatistics&                  stats,
                                            const StaticShadowKey&                 viewKey,
                                            ShadowLightId                          light,
                                            const Scissor*                         border = nullptr) {
            auto& list = prepareList(indices);
            const auto cullMatrix = border ? ShadowBorderFrustum(matrix, *border, settings.Resolution) : matrix;
            const Frustum faceFrustum(cullMatrix);
            std::vector<uint8_t> mask;
            mask.reserve(list.Groups.size());
            size_t instances = 0;
            uint64_t rejected = 0;
            for (const auto& [box, sections] : list.Groups)
            {
                const bool keep = !box.IsValid() || (faceFrustum.Intersects(box) &&
                    (!point || glm::distance(glm::vec3(position), glm::clamp(glm::vec3(position), box.Min, box.Max)) <= position.w));
                if (keep)
                    instances += list.Topology->Gpu.Groups[mask.size()].Count();
                else
                    rejected += sections;
                mask.push_back(keep);
            }
            const bool emptyPoint = point && !instances && (staticOnly || !movableExtras) &&
                std::none_of(list.Topology->Cpu.begin(), list.Topology->Cpu.end(), [&](auto i) {
                    return faceFrustum.Intersects(proxies[i].WorldBounds);
                });
            if (point && staticOnly)
                emptyStaticFace = emptyPoint;
            const bool clearOnly = emptyPoint && (!preserveDepth || staticOnly);
            if (clearOnly)
                rejected += list.CpuSections;
            stats.CastersCulled += rejected;
            view.ShadowStats.CastersCulled += rejected;
            if (clearOnly)
            {
                auto& cleared = shadows->ClearFaces[pointSlot * 6 + face];
                if (!staticOnly && cleared.lock() == texture)
                {
                    skippedFace = true;
                    return GraphPass {};
                }
                if (!staticOnly)
                    cleared = texture;
                RenderingDesc clear;
                clear.Depth.Target = texture;
                clear.Depth.Subresource.Face = face;
                clear.Depth.Load = LoadOp::Clear;
                PreparedGraphicsCommands empty;
                empty.BeginRendering(clear);
                empty.EndRendering();
                auto target = graph.ImportTexture(name, texture);
                auto pass = std::move(empty).AddPass(graph, std::move(name), {{target, GraphAccess::DepthReadWrite}}, 0);
                if (pass)
                    graph.OrderAfter(pass, pass - 1);
                return pass;
            }
            if (point)
                shadows->ClearFaces[pointSlot * 6 + face].reset();
            auto& table = list.Tables[mask];
            std::vector<ShadowClusterInput> candidates;
            std::vector<size_t> ends;
            auto& work = point ? frame.Stats.PointFaces : spot ? frame.Stats.Spots : frame.Stats.Cascades;
            const bool eligible = instances && poolGeometry;
            bool clustered = eligible && view.ClusterCulling == ClusterMode::On;
            std::shared_ptr<uint32_t> lowSamples;
            if (view.ClusterCulling == ClusterMode::Auto)
            {
                if (!point)
                    ++work.Policy;
                else if (!eligible)
                    ++work.Unsupported;
                else if (list.LargestSection < (std::max)(128u, view.ClusterThreshold))
                    ++work.Sparse;
                else
                {
                    const unsigned kind = staticOnly ? 1u : preserveDepth ? 2u : 0u;
                    auto& feedback = shadows->Feedback[{light, face, kind}];
                    auto key = viewKey;
                    key.Casters = list.SceneKey;
                    if (!feedback.LowSamples || !(feedback.Key == key))
                    {
                        feedback.Key = key;
                        feedback.LowSamples = std::make_shared<uint32_t>(0);
                    }
                    lowSamples = feedback.LowSamples;
                    clustered = *lowSamples < ClusterFeedbackSamples;
                    if (!clustered)
                        ++work.LowRejection;
                }
            }
            if (clustered)
            {
                candidates.reserve(instances);
                const auto append = [&](size_t i) {
                    const auto& entry = prepared[i];
                    auto& mesh = *entry.Mesh;
                    if (!mesh.MeshletCount && mesh.DeferredSource)
                        mesh.UploadMeshlets(BuildMeshlets(mesh.DeferredSource->GetGeometry()));
                    const auto section = proxies[i].Section;
                    const auto lod = lodOf(i);
                    if (!mesh.Meshlets || !mesh.SectionMeshlets(section, lod))
                    {
                        if (clustered)
                            ++work.Unsupported;
                        clustered = false;
                    }
                    candidates.push_back({&mesh, uint32_t(i), section, lod,
                                          entry.Geometry ? uint32_t(entry.Geometry->VertexOffset) : 0u,
                                          !entry.Bindings->Render.DoubleSided});
                };
                for (auto& submission : list.Topology->Submissions)
                {
                    for (auto index : submission)
                    {
                        if (!mask[index]) continue;
                        auto& batch = list.Topology->Gpu.Groups[index];
                        append(batch.First);
                        for (auto instance : batch.Rest)
                            append(instance);
                    }
                    ends.push_back(candidates.size());
                }
            }
            if (!clustered && instances && !triedShadowBatch)
            {
                const auto views = (dirEnabled ? directional.Cascades * 2u : 0u) + spots.size() + selected.size() * 6;
                shadowBatch = frame.GpuCulling->BeginShadowBatch(
                    graph, *device, *gpuSource, allCasters.size(), views, view.CacheStaticShadows);
                triedShadowBatch = true;
            }
            KANS_PROFILE_SCOPE("Record shadow geometry");
            KANS_PROFILE_TEXT(name.data(), name.size());
            const auto           recordStart = RenderClockMilliseconds();

            PreparedGraphicsCommands preparedCommands;
            auto*                    commands = &preparedCommands;
            if (list.Topology->Geometry)
                commands->Retain(list.Topology->Geometry);
            KANS_FRAME_STAT(commands->SetDrawCategory(DrawCategory::Shadow);)
            RenderingDesc rendering;
            rendering.Depth.Target           = texture;
            rendering.Depth.Subresource.Face = face;
            const uint32_t x = spot ? spot->X : point ? 0 : (cascade & 1) * settings.Resolution;
            const uint32_t y = spot ? spot->Y : point ? 0 : (cascade >> 1) * settings.Resolution;
            rendering.Depth.Load =
                !(spot && retainSpotDepth) && !preserveDepth && !border && (point || (staticOnly ? spot != nullptr : cascade == 0)) ? LoadOp::Clear :
                                                                                                        LoadOp::Load;
            commands->BeginRendering(rendering);
            commands->SetViewport({float(x), float(y), float(settings.Resolution), float(settings.Resolution)});
            commands->SetScissor(
                border ? Scissor {int32_t(x) + border->X, int32_t(y) + border->Y, border->Width, border->Height} :
                         Scissor {int32_t(x), int32_t(y), settings.Resolution, settings.Resolution});
            if ((staticOnly && !point && (!spot || preserveDepth)) || (spot && retainSpotDepth && !preserveDepth))
            {
                // A scissored far-depth draw clears only the dirty tile, preserving its neighbours.
                KANS_FRAME_STAT(commands->SetDrawCategory(DrawCategory::Auxiliary);)
                // Ray-only frames release the view's maps. Keep this format-invariant
                // pipeline in the asset cache so returning receivers need no recompile.
                auto& clearPipeline = fallback->DepthPipelines["Static cache tile clear"];
                if (!clearPipeline)
                {
                    PipelineDesc desc;
                    desc.Program = Shaders::ClearShadow().Program(frame.Services);
                    desc.ColorFormats.clear();
                    desc.HasDepthStencil        = true;
                    desc.Rasterizer.Cull        = CullMode::None;
                    desc.DepthStencil.DepthTest = desc.DepthStencil.DepthWrite = true;
                    desc.DepthStencil.DepthCompare                             = CompareOp::Always;
                    clearPipeline                                              = device->CreatePipeline(desc);
                }
                commands->BindPipeline(clearPipeline);
                commands->Draw(3);
                KANS_FRAME_STAT(commands->SetDrawCategory(DrawCategory::Shadow);)
                ++frame.Stats.DrawCalls;
            }
            auto data               = shadowUniforms;
            data.ViewProjection     = matrix;
            data.Time               = view.Time;
            data.CameraPosition     = glm::vec4(view.Scene.sceneCamera.Position, 1);
            data.ShadowPass         = {point ? 2.0f : 1.0f, settings.ConstantBias, settings.SlopeBias, 0};
            data.ShadowPassPosition = position;
            if (!remainingFaces)
            {
                remainingFaces = selected.size() * 6 + spots.size() + directional.Cascades;
                if (!remainingFaces)
                    remainingFaces = 1;
                opaqueGroups.clear();
                faceBlock = frame.AllocateUniforms(stride * remainingFaces);
            }
            commands->Retain(frame.UniformStorage);
            const auto frameUpload = faceBlock;
            faceBlock.Offset += stride;
            --remainingFaces;
            auto       buffer       = frameUpload.Buffer;
            buffer->Write(frameUpload.Offset, &data, sizeof(data));
            std::vector<GraphUse> uses;
            auto                  resource = graph.ImportTexture(name, texture);
            uses.push_back({resource, GraphAccess::DepthReadWrite});
            std::unordered_set<const RenderHardware::Texture*> sampledImages;
            std::unordered_set<const BindlessMaterial*>        trackedMaterials;
            std::unordered_set<uint32_t>                       deformedInputs;
            const auto sample = [&](const Handle<RenderHardware::Texture>& image) {
                if (sampledImages.insert(image.get()).second)
                    uses.push_back({graph.ImportTexture("ShadowCasterMaterial", image), GraphAccess::SampledRead});
            };
            GpuMeshCullPass cull;
            ShadowClusterDraw expanded;
            if (!clustered && instances)
                cull = shadowBatch ?
                           frame.GpuCulling->PrepareShadowView(
                               *device, instances, *shadowBatch, table.BatchTableOffset.has_value()) :
                           frame.GpuCulling->Prepare(*device, instances, bool(table.BatchData));
            ShadowDrawCache::CpuPass temporary;
            // Scrolled borders are transient projections and can occur twice for a single cascade.
            uint32_t layers = view.Scene.dirLight.RenderLayers;
            if (view.LayerLights && spot)
                layers = view.Scene.spotLights[spot->Light].RenderLayers;
            else if (view.LayerLights && point)
                for (size_t i = 0; i < view.Scene.pointLights.size(); ++i)
                    if (LightId(UniqueShadowEntity(view.Scene.pointLights, uint32_t(i), EnginePointLightLimit),
                                uint32_t(i)) == light)
                    {
                        layers = view.Scene.pointLights[i].RenderLayers;
                        break;
                    }
            const bool keepPreparation   = !view.LayerLights && shadows->DrawPreparation && !border;
            auto&      visible           = keepPreparation ? shadows->DrawPreparation->CpuPasses[name] : temporary;
            const bool projectionChanged = !(visible.Key == viewKey) || visible.Light != light;
            const bool rebuildView       = visible.List.lock() != list.Topology || projectionChanged ||
                                           visible.BoundsRevision != list.BoundsRevision;
            if (projectionChanged)
                visible.Draws.clear();
            if (rebuildView)
            {
                KANS_PROFILE_SCOPE("Cull CPU shadow casters");
                const Frustum frustum(cullMatrix);
                visible.Visible.clear();
                visible.Culled = 0;
                testedCasters.clear();
                auto previous = visible.TestedCasters.begin();
                for (const auto casterIndex : list.Topology->Cpu)
                {
                    const auto& proxy = proxies[casterIndex];
                    while (previous != visible.TestedCasters.end() && previous->Index < casterIndex)
                        ++previous;
                    const bool unchanged = !projectionChanged && previous != visible.TestedCasters.end() &&
                                           previous->Index == casterIndex &&
                                           previous->World.Min == proxy.WorldBounds.Min &&
                                           previous->World.Max == proxy.WorldBounds.Max;
                    const bool selected = (!view.LayerLights || (layers & frame.World.LayersOf(proxy.EntityID))) &&
                                          (unchanged ? previous->Visible : frustum.Intersects(proxy.WorldBounds));
                    if (keepPreparation)
                        testedCasters.push_back({casterIndex, proxy.WorldBounds, selected});
                    if (selected)
                        visible.Visible.push_back(casterIndex);
                    else
                        visible.Culled += proxy.SectionCount;
                }
                visible.TestedCasters.swap(testedCasters);
                visible.List           = list.Topology;
                visible.BoundsRevision = list.BoundsRevision;
                visible.Key            = viewKey;
                visible.Light          = light;
            }
            view.ShadowStats.CastersCulled += visible.Culled;
            stats.CastersCulled += visible.Culled;
            {
                KANS_PROFILE_SCOPE("Validate CPU shadow batches");
                cpuBatchInputs.clear();
                if (!keepPreparation)
                    casterBatches.Clear();
                for (const auto casterIndex : visible.Visible)
                {
                    prepareCaster(casterIndex);
                    const auto& entry = prepared[casterIndex];
                    if (!entry.Mesh)
                        continue;
                    if (keepPreparation)
                        cpuBatchInputs.push_back({casterIndex, entry.InstanceKey, entry.Caster != nullptr});
                    else
                        casterBatches.Add(casterIndex, entry.InstanceKey, entry.Caster != nullptr);
                }
                if (keepPreparation &&
                    (projectionChanged || !visible.LastUsed || visible.BatchInputs != cpuBatchInputs))
                {
                    KANS_PROFILE_SCOPE("Group CPU shadow casters");
                    casterBatches.Clear();
                    for (const auto& input : cpuBatchInputs)
                        casterBatches.Add(input.Index, input.Key, input.Ordered);
                    visible.BatchInputs = cpuBatchInputs;
                    visible.Batches     = std::move(casterBatches.Groups);
                    ++frame.DrawPreparation.ShadowViewBuilds;
                }
                else if (keepPreparation)
                    ++frame.DrawPreparation.ShadowViewHits;
                visible.LastUsed = shadows->Frame;
            }
            std::unordered_map<size_t, size_t> skinnedCommands;
            if (gpuSource && shareSkinning && view.ClusterCulling == ClusterMode::On &&
                (clustered || !list.Topology->Instances))
            {
                for (auto i : visible.Visible)
                {
                    const auto& entry = prepared[i];
                    const auto* mesh = entry.Mesh;
                    const auto& proxy = proxies[i];
                    if (!mesh || !entry.Palette || entry.Caster || !mesh->Meshlets ||
                        !IsStandardShader(entry.Bindings->Shader) || !mesh->SectionMeshlets(proxy.Section, lodOf(i)))
                        continue;
                    const auto stream = skinning.Get(*mesh, entry.Palette, proxy.SkinPose, authoredDeformation.count(mesh) != 0);
                    if (!stream.Vertices)
                        continue;
                    skinnedCommands[i] = candidates.size();
                    candidates.push_back({mesh, uint32_t(i), proxy.Section, lodOf(i), 0u, false, stream.Vertices, stream.Stride});
                }
            }
            if (clustered || !skinnedCommands.empty())
            {
                const glm::vec4 eye = point ? glm::vec4(glm::vec3(position), 1) :
                                      spot ? glm::vec4(view.Scene.spotLights[spot->Light].Position, 1) :
                                             glm::vec4(view.Scene.dirLight.Dirction, 0);
                expanded = CullShadowClusters(graph, frame, shadows->Clusters, *gpuSource, candidates,
                                              cullMatrix, eye, point ? 2 : spot ? 1 : 0, uses, lowSamples);
            }
            const auto trackMaterial = [&](size_t index) {
                const auto& slot = prepared[index].Bindless;
                if (!slot || !trackedMaterials.insert(slot.get()).second)
                    return;
                commands->Retain(slot);
                for (const auto& image : slot->Images)
                {
                    commands->UseBindlessTexture(image);
                    sample(image);
                }
            };
            const auto shadowPose = [&](size_t index) {
                const auto&      draw = proxies[index];
                InstanceMatrices matrices {draw.Transform, prepared[index].NormalMatrix};
                if (!draw.Sprite)
                    return matrices;
                const auto& sprite = *draw.Sprite;
                const auto& facing = sprite.Facing;
                if (!facing.ShadowFacesLight ||
                    glm::determinant(sprite.EntityTransform) == 0)
                    return matrices;
                const auto      pivot  = glm::vec3(sprite.EntityTransform[3]);
                const glm::vec3 toward = point ? glm::vec3(position) - pivot :
                                                      spot  ? view.Scene.spotLights[spot->Light].Position - pivot :
                                                              -view.Scene.dirLight.Dirction;
                const auto up = glm::vec3(sprite.SourceTransform[1]);
                const auto pose       = FaceSprite(sprite.SourceTransform, toward, up);
                matrices.Transform    = pose * glm::inverse(sprite.EntityTransform) * draw.Transform;
                matrices.NormalMatrix = sprite.Instance(matrices.Transform);
                return matrices;
            };
            const auto drawBatch = [&](const auto& batch, const GpuMeshCullPass::Draw* indirectDraw) {
                KANS_PROFILE_SCOPE("Prepare shadow batch resources and draw");
                const bool      gpu      = indirectDraw != nullptr;
                const auto&     proxy    = proxies[batch.First];
                auto&           entry    = prepared[batch.First];
                const auto*     mesh     = entry.Mesh;
                const auto*     bindings = entry.Bindings;
                const auto*     shader   = entry.Shader;
                const auto*     caster   = entry.Caster;
                const glm::vec4 render {float(bindings->Render.AlphaMode),
                                        bindings->Render.AlphaCutoff,
                                        bindings->Render.DoubleSided ? 1.0f : 0.0f,
                                        0};
                if (proxy.Sprite && proxy.Sprite->Facing.ShadowFacesLight)
                    entry.Object = {};
                if (!entry.Object.Buffer)
                {
                    KANS_PROFILE_SCOPE("Prepare shadow object uniform");
                    auto* objectRange = &entry.Object;
                    if (gpu)
                    {
                        // Instanced ShadowDepth reads its matrices from the vertex stream. Only
                        // shared material render state needs an object uniform for these draws.
                        const auto& state = bindings->Render;
                        uint32_t    cutoff;
                        static_assert(sizeof(cutoff) == sizeof(state.AlphaCutoff));
                        std::memcpy(&cutoff, &state.AlphaCutoff, sizeof(cutoff));
                        const std::array key {uint32_t(state.AlphaMode), cutoff, uint32_t(state.DoubleSided)};
                        objectRange = &gpuObjects[key];
                    }
                    if (!objectRange->Buffer)
                    {
                        const auto                 matrices = shadowPose(batch.First);
                        const EngineObjectUniforms object {matrices.Transform, matrices.NormalMatrix, render};
                        *objectRange = frame.AllocateUniforms(*commands, sizeof(object));
                        objectRange->Buffer->Write(objectRange->Offset, &object, sizeof(object));
                    }
                    entry.Object = *objectRange;
                }
                MaterialPassData pass;
                if (gpu)
                {
                    pass.SetCullDraw(*indirectDraw);
                    pass.ClusterIndices = expanded.Indices;
                    pass.Geometry = entry.Geometry;
                }
                else if (!batch.Rest.empty())
                {
                    pass.Instances = UploadInstanceMatrices(
                        *frame.UniformStorage, *device, batch, shadowMatrices, [&](size_t i) { return shadowPose(i); });
                    pass.InstanceData   = &shadowMatrices;
                    pass.InstanceRender = render;
                }
                // GD2's fourth command range uses local vertices and firstInstance zero.
                // Keep the ordinary skinned vertex bindings and object uniforms.
                if (auto it = skinnedCommands.find(batch.First); it != skinnedCommands.end() && batch.Rest.empty())
                {
                    pass.ClusterIndices = expanded.Indices;
                    pass.IndirectArguments = expanded.Draw.Arguments;
                    pass.IndirectOffset = (3 * candidates.size() + it->second) * expanded.Draw.Stride;
                    pass.IndirectCount = pass.IndirectOffset + 20;
                    pass.IndirectCommands = 1;
                    pass.IndirectStride = expanded.Draw.Stride;
                }
                pass.MaterialParameters = frame.View.MaterialParameters;
                pass.UniformStorage     = frame.UniformStorage;
                pass.MaterialMipBias    = frame.MaterialMipBias;
                pass.Palette            = entry.Palette;
                pass.Frame              = buffer;
                pass.FrameOffset        = frameUpload.Offset;
                pass.Object             = entry.Object.Buffer;
                pass.ObjectOffset       = entry.Object.Offset;
                pass.Environment        = environment;
                pass.EnvironmentSampler = environmentSampler;
                pass.Shadows            = fallback;
                pass.ShadowDepth        = true;
                pass.DepthFront         = point ? FrontFace::Clockwise : FrontFace::CounterClockwise;
                if (shareSkinning && pass.Palette)
                {
                    const auto& deformation =
                        skinning.Get(*mesh, pass.Palette, proxy.SkinPose, authoredDeformation.count(mesh) != 0);
                    if (deformation.Vertices)
                    {
                        pass.Palette                = {};
                        pass.DeformedPositions      = deformation.Vertices;
                        pass.DeformedPositionStride = deformation.Stride;
                        if (deformedInputs.insert(deformation.Resource.Index).second)
                            uses.push_back({deformation.Resource, GraphAccess::VertexRead});
                        if (caster)
                        {
                            if (!caster->DeformedShadowProgram)
                            {
                                ShaderData source;
                                source.DebugName    = caster->Program->DebugName;
                                source.Code         = *caster->Program->GetProgramCode();
                                const auto deformed = MakeDeformedShadowShader(source);
                                if (const auto* error = std::get_if<AssetError>(&deformed))
                                    throw std::runtime_error(error->Message);
                                caster->DeformedShadowProgram = device->CreateShader(std::get<ShaderData>(deformed));
                            }
                            pass.DepthProgram = caster->DeformedShadowProgram;
                        }
                    }
                }
                const auto material     = gpu ? entry.Bindless : nullptr;
                if (material)
                {
                    if (!bindlessDepthProgram)
                    {
                        const auto& product = []() -> const ShaderResult& {
                            static const auto source = Shaders::ShadowDepth();
                            if (auto library = GetShaderLibrary())
                                return LookupCachedShader(*library, ShaderSourceKey(ShaderOperation::Bindless, source.Vertex, source.Fragment),
                                                          "ShadowDepth/Bindless", false);
#ifdef KANS_COOKED_PLAYER
                            throw std::logic_error("A shader library is required");
#else
                            static const auto compiled = CompileBindlessStandardShader("ShadowDepth/Bindless", source.Vertex, source.Fragment);
                            return compiled;
#endif
                        }();
                        if (const auto* error = std::get_if<AssetError>(&product))
                            throw std::runtime_error(error->Message);
                        bindlessDepthProgram = frame.Assets()->GetBindlessShadowProgram(std::get<ShaderData>(product));
                    }
                    pass.DepthProgram  = bindlessDepthProgram;
                    pass.BindlessGroup = frame.Assets()->GetBindlessMaterialGroup();
                    pass.MaterialGroup = material->ClassicGroup;
                }
                else if (!caster)
                {
                    auto& program = pass.Palette ? skinnedDepthProgram : depthProgram;
                    if (!program)
                        program = pass.Palette ?
                                      GetSkinnedInternalProgram(*device, "ShadowDepth", DepthVertex, DepthFragment) :
                                      Shaders::ShadowDepth().Program(frame.Services);
                    pass.DepthProgram = program;
                }
                pass.ColorFormats.clear();
                pass.Section      = proxy.Section;
                pass.Lod                      = lodOf(batch.First);
                pass.Render       = bindings->Render;
                if (proxy.Sprite)
                    pass.Render.DoubleSided = proxy.Sprite->Facing.BothSides;
                pass.Parameters   = proxy.Parameters;
                pass.ConstantBias = settings.ConstantBias;
                pass.SlopeBias    = settings.SlopeBias;
                pass.ReuseMaterialPreparation = keepPreparation && !proxy.Parameters;
                if (keepPreparation && !proxy.Sprite && proxy.EntityID && !proxy.Mesh.Stream && !proxy.SkinPose &&
                    !proxy.Parameters && !mesh->Skin && mesh->MorphTargets.empty())
                {
                    KANS_PROFILE_SCOPE("Validate prepared shadow draw");
                    if (!entry.Generation)
                        entry.Generation = frame.World.TemporalIdentity(proxy.EntityID, proxy.InstanceRoot);
                    const size_t                           variant = gpu ? 2 : bool(pass.Instances.Buffer);
                    auto&                                  cached  = visible.Draws[batch.First * 3 + variant];
                    ShadowDrawCache::CpuPass::PreparedDraw current {proxy.EntityID,
                                                                    proxy.InstanceRoot,
                                                                    *entry.Generation,
                                                                    proxy.Section,
                                                                    proxy.Material,
                                                                    bindings,
                                                                    mesh->GeometryIdentity(),
                                                                    shader->Program,
                                                                    caster && !pass.DepthProgram ? caster->Program :
                                                                                                   pass.DepthProgram,
                                                                    pass.Render.AlphaMode,
                                                                    pass.Render.DoubleSided,
                                                                    proxy.Transform};
                    if (cached.Pipeline && cached.Matches(current))
                        ++frame.DrawPreparation.ShadowPipelineHits;
                    else
                    {
                        cached = std::move(current);
                        ++frame.DrawPreparation.ShadowPipelineBuilds;
                    }
                    pass.PreparedPipeline = &cached.Pipeline;
                    cached.LastUsed       = shadows->Frame;
                }
                bool     recorded = false;
                uint32_t calls    = 0;
                {
                    KANS_PROFILE_SCOPE("Bind and record shadow material draw");
                    frame.Complete &= RecordMaterialDraw(
                        *frame.Assets(), *commands, *shader, *bindings, *mesh, pass, caster, &recorded, &calls);
                }
                if (!gpu)
                    view.ShadowStats.DrawCalls += calls;
                if (recorded && !gpu)
                {
                    stats.CastersDrawn += proxy.SectionCount;
                    for (auto i : batch.Rest)
                        stats.CastersDrawn += proxies[i].SectionCount;
                    frame.Stats.DrawCalls += calls;
                    const auto triangles =
                        uint64_t(mesh->IndexRange(proxy.Section, pass.Lod).IndexCount / 3) * batch.Count();
                    frame.Stats.Triangles += triangles;
                    frame.Stats.TrianglesByLod[pass.Lod] += triangles;
                    if (!staticOnly)
                        stats.MovableTriangles += triangles;
                    if (entry.Palette)
                    {
                        stats.SkinnedCasters += proxy.SectionCount;
                        stats.SkinnedTriangles += triangles;
                    }
                }
                if (!material)
                    for (const auto& image : bindings->Images)
                        sample(image);
            };
            auto& opaquePipeline = opaquePipelines[{point, list.Topology->DoubleSidedOpaque,
                                                    settings.ConstantBias, settings.SlopeBias}];
            const auto drawOpaque = [&](const PreparedCaster& entry, const GpuMeshCullPass::Draw& draw) {
                if (!opaquePipeline)
                {
                    PipelineDesc desc;
                    desc.Program        = Shaders::OpaqueShadow().Program(frame.Services);
                    desc.GroupLayouts   = {device->CreateBindGroupLayout({0, {{0, BindingType::UniformBuffer}}})};
                    ConfigureOpaqueShadow(
                        desc, point, list.Topology->DoubleSidedOpaque, settings.ConstantBias, settings.SlopeBias);
                    opaquePipeline = frame.Services.CachedPipeline(desc);
                }
                commands->BindPipeline(opaquePipeline);
                const auto& layout = opaquePipeline->GetDesc().GroupLayouts[0];
                auto& group = opaqueGroups[opaquePipeline.get()];
                if (!group)
                    group = frame.UniformStorage->Group(*device, {layout, {{0, buffer, 0, sizeof(data)}}});
                const auto  offset = uint32_t(frameUpload.Offset);
                commands->BindGroup(group, &offset, 1);
                const auto& mesh     = *entry.Mesh;
                if (!entry.Geometry && !mesh.EnsureBuffers())
                    return;
                const auto& vertices = entry.Geometry    ? entry.Geometry->Vertices :
                                       mesh.BindVertices ? mesh.BindVertices :
                                                           mesh.Vertices;
                commands->BindVertexBuffers({{0, vertices, 0}, {3, draw.Instances.Buffer, draw.Instances.Offset}});
                commands->BindIndexBuffer(expanded.Indices ? expanded.Indices : entry.Geometry ? entry.Geometry->Indices : entry.Mesh->Indices,
                                          IndexType::Uint32);
                commands->DrawIndexedIndirectCount(
                    draw.Arguments, draw.ArgumentOffset, draw.Arguments, draw.CountOffset, draw.Commands, draw.Stride);
            };
            if (clustered)
            {
                size_t first = 0;
                for (auto end : ends)
                    while (first < end)
                    {
                        auto draw = expanded.Draw;
                        draw.Commands = uint32_t((std::min)(end - first, size_t(indirect.MaxDrawCount)));
                        draw.ArgumentOffset = first * draw.Stride;
                        draw.CountOffset = draw.ArgumentOffset + 20;
                        auto slot = candidates[first].Slot;
                        if (opaque(prepared[slot]))
                            drawOpaque(prepared[slot], draw);
                        else
                        {
                            for (size_t k = first; k < first + draw.Commands; ++k)
                                if (prepared[candidates[k].Slot].Bindless)
                                    trackMaterial(candidates[k].Slot);
                            drawBatch(MeshInstanceBatches::Batch {slot, {}}, &draw);
                        }
                        first += draw.Commands;
                    }
            }
            else for (const auto& submission : list.Topology->Submissions)
            {
                std::optional<size_t>             first;
                auto                              draw  = cull.BeginDraw();
                const auto                        flush = [&] {
                    if (!first)
                        return;
                    const auto& entry     = prepared[*first];
                    const auto  arguments = cull.EndDraw(draw);
                    if (opaque(entry))
                        drawOpaque(entry, arguments);
                    else
                        drawBatch(MeshInstanceBatches::Batch {*first, {}}, &arguments);
                };
                for (auto index : submission)
                {
                    if (!mask[index]) continue;
                    VisitLodBatches(list.Topology->Gpu.Groups[index], lodOf, [&](const auto& batch) {
                        const auto& entry = prepared[batch.First];
                        if (!first || draw.Commands == cull.MaxDrawCount())
                        {
                            flush();
                            draw  = cull.BeginDraw();
                            first = batch.First;
                        }
                        const auto section = entry.Mesh->IndexRange(proxies[batch.First].Section, lodOf(batch.First));
                        const bool split   = opaque(entry) || bool(entry.Bindless);
                        cull.Append(
                            draw,
                            batch,
                            [](size_t instance) { return instance; },
                            section.FirstIndex + (entry.Geometry ? entry.Geometry->FirstIndex : 0u),
                            section.IndexCount,
                            entry.Geometry ? entry.Geometry->VertexOffset : 0,
                            split,
                            lodOf(batch.First));
                        if (entry.Bindless)
                        {
                            trackMaterial(batch.First);
                            for (auto instance : batch.Rest)
                                trackMaterial(instance);
                        }
                    });
                }
                flush();
            }
            for (const auto& batch : keepPreparation ? visible.Batches : casterBatches.Groups)
                VisitLodBatches(batch, lodOf, [&](const auto& run) { drawBatch(run, nullptr); });
            for (auto it = visible.Draws.begin(); it != visible.Draws.end();)
                it = it->second.LastUsed == shadows->Frame ? std::next(it) : visible.Draws.erase(it);
            if (!staticOnly)
            {
                const Frustum frustum(cullMatrix);
                for (const auto& image : frame.Services.GetTextRenderer().Textures())
                {
                    const auto id = graph.ImportTexture("Shadow font atlas", image);
                    uses.push_back({id, GraphAccess::SampledRead});
                }
                for (auto text : view.Texts) // Collected once per frame by RenderWorld.
                {
                    if (!text.Style.CastShadows || !frustum.Intersects(text.WorldBounds) ||
                        !view.Highlights.Isolate.empty())
                        continue;
                    text.Transform = TextWorldTransform(
                        text.Style, text.Transform, view.Scene.sceneCamera.Position, view.Scene.sceneCamera.viewMatrix);
                    frame.Services.GetTextRenderer().Draw(*commands,
                                                          text,
                                                          matrix,
                                                          rendering,
                                                          true,
                                                          point ? position : glm::vec4(0),
                                                          settings.ConstantBias,
                                                          settings.SlopeBias,
                                                          point,
                                                          frame.UniformStorage);
                    ++view.ShadowStats.DrawCalls;
                    ++stats.CastersDrawn;
                    ++frame.Stats.DrawCalls;
                    const auto triangles = text.Layout->Get().Glyphs.size() * 2;
                    frame.Stats.Triangles += triangles;
                    stats.MovableTriangles += triangles;
                }
                const auto& particleDepth = Shaders::ShadowDepth().Product();
                if (auto source = std::get_if<ShaderData>(&particleDepth))
                {
                    const auto before = view.ShadowStats.DrawCalls;
                    const auto triangles = frame.Stats.Triangles;
                    ParticleRenderFeature::RecordMeshShadows(
                        graph, frame, *commands, data, *source, uses, point, settings.ConstantBias, settings.SlopeBias);
                    stats.CastersDrawn += view.ShadowStats.DrawCalls - before;
                    stats.MovableTriangles += frame.Stats.Triangles - triangles;
                }
            }
            commands->EndRendering();
            const double recordMilliseconds = RenderClockMilliseconds() - recordStart;
            if (!cull.Empty() && shadowBatch)
                frame.GpuCulling->AddShadowView(
                    *shadowBatch, std::move(cull), cullMatrix, uses, name, table.BatchTableOffset);
            else if (!cull.Empty())
                frame.GpuCulling->Schedule(graph,
                                           *device,
                                           std::move(cull),
                                           *gpuSource,
                                           cullMatrix,
                                           uses,
                                           name,
                                           DrawCategory::Shadow,
                                           GraphTexture(-1),
                                           glm::mat4(1),
                                           &table.BatchData);
            auto pass =
                std::move(preparedCommands).AddPass(graph, std::move(name), std::move(uses), recordMilliseconds);
            if (pass)
                graph.OrderAfter(pass, pass - 1);
            return pass;
        };
        const auto copyDepth = [&](const std::string&                     name,
                                   const Handle<RenderHardware::Texture>& source,
                                   const Handle<RenderHardware::Texture>& destination,
                                   uint32_t                               face,
                                   TextureCopyRegion                      region,
                                   bool                                   clearDestination) {
            KANS_PROFILE_SCOPE("Schedule shadow depth copy");
            const auto start    = RenderClockMilliseconds();
            auto       commands = device->CreateCommandList();
            if (clearDestination)
            {
                RenderingDesc clear;
                clear.Depth.Target = destination;
                commands->BeginRendering(clear);
                commands->EndRendering();
            }
            commands->CopyTextureRegion(source, {0, face}, destination, {0, face}, region);
            auto pass = graph.AddRecordedPass(name,
                                              {{graph.ImportTexture(name, source), GraphAccess::TransferRead},
                                               {graph.ImportTexture(name, destination), GraphAccess::TransferWrite}},
                                              commands,
                                              RenderClockMilliseconds() - start,
                                              GraphPassKind::Transfer);
            if (pass)
                graph.OrderAfter(pass, pass - 1);
            return pass;
        };
        auto record = [&](std::string                            name,
                          const Handle<RenderHardware::Texture>& texture,
                          uint32_t                               face,
                          uint32_t                               cascade,
                          const glm::mat4&                       matrix,
                          ShadowSettings                         settings,
                          glm::vec4                              position,
                          bool                                   point,
                          const SpotShadowTile*                  spot,
                          ShadowLightId                          light,
                          ShadowLightMotion                      motion,
                          const ShadowCascade*                   directionalCascade = nullptr) {
            skippedFace = false;
            ShadowPassStatistics stats {name, point, cascade, face};
            KANS_FRAME_STAT(stats.Light = light.first;)
            const StaticShadowKey viewKey {frame.World.GetIdentity(),
                                           0,
                                           matrix,
                                           position,
                                           settings,
                                           directionalCascade ? directionalCascade->Split : 0.f,
                                           directionalCascade ? directionalCascade->TexelCenter : glm::dvec3(0),
                                           motion.Position,
                                           motion.Direction,
                                           motion.Up,
                                           light.first};
            const bool direct    = !directionalCascade && motion.StillFrames < ShadowStillFrames;
            const auto previous  = previousLivePass.find(texture.get());
            const bool clearLive = !point && previous == previousLivePass.end() && (spot ? !retainSpotDepth : directional.Cascades < 4);
            GraphPass  firstLive, lastLive;
            if (staticCasters.empty() || direct)
            {
                stats.DirectDraw = true;
                firstLive = lastLive         = recordGeometry(name,
                                                              texture,
                                                              face,
                                                              cascade,
                                                              matrix,
                                                              settings,
                                                              position,
                                                              point,
                                                              spot,
                                                              allCasters,
                                                              false,
                                                              false,
                                                              stats,
                                                              viewKey,
                                                              light);
                stats.MovableCastersRendered = stats.CastersDrawn;
                if (direct && !staticCasters.empty())
                {
                    stats.CacheBypassed = true;
                    KANS_FRAME_STAT(stats.CacheMissReason = ShadowCacheMissReason::LightMoved;)
                    ++view.ShadowStats.CacheMisses;
                }
                if (skippedFace)
                {
                    view.ShadowStats.PerPass.push_back(stats);
                    return;
                }
            }
            else
            {
                const auto cacheName = spot ? SpotCacheName(light) : name;
                usedCaches.insert(cacheName);
                auto&          cache      = shadows->StaticCaches[cacheName];
                const uint32_t x = spot ? spot->X : point ? 0 : (cascade & 1) * settings.Resolution;
                const uint32_t y = spot ? spot->Y : point ? 0 : (cascade >> 1) * settings.Resolution;
                const auto     resolution = settings.Resolution;
                uint32_t       sourceX = 0, sourceY = 0;
                if (spot)
                {
                    if (!cache.Depth || cache.Depth->GetDesc().Width != resolution)
                    {
                        cache.Depth = DepthTexture(*device, resolution, false);
                        cache.Valid = false;
                    }
                    cache.Spot         = true;
                    cache.LastSelected = shadows->Frame;
                }
                else
                {
                    usedImages.insert(texture.get());
                    auto& image = shadows->StaticImages[texture.get()];
                    if (!image.Depth)
                    {
                        image.Live            = texture;
                        image.Depth           = DepthTexture(*device, texture->GetDesc().Width, point);
                        const auto start      = RenderClockMilliseconds();
                        auto       initialize = device->CreateCommandList();
                        for (uint32_t layer = 0; layer < (point ? 6u : 1u); ++layer)
                        {
                            RenderingDesc clear;
                            clear.Depth.Target           = image.Depth;
                            clear.Depth.Subresource.Face = layer;
                            initialize->BeginRendering(clear);
                            initialize->EndRendering();
                        }
                        auto pass = graph.AddRecordedPass(
                            name + " cache initialize",
                            {{graph.ImportTexture(name + " static atlas", image.Depth), GraphAccess::DepthWrite}},
                            initialize,
                            RenderClockMilliseconds() - start);
                        if (pass)
                            graph.OrderAfter(pass, pass - 1);
                    }
                    if (cache.Depth != image.Depth)
                        cache.Valid = false;
                    cache.Depth = image.Depth;
                    sourceX     = x;
                    sourceY     = y;
                    cache.Face  = face;
                }
                auto key    = viewKey;
                key.Casters = shadows->StaticRevision;
                if (!cache.Matches(key) && point && remainingPointFaces == 0)
                {
                    ++frame.Stats.PointFaces.Deferred;
                    // Copy the previous face (or its initialized clear depth) below.
                    // Do not publish the new key until the face has actually rendered.
                    ++view.ShadowStats.CacheMisses;
                }
                else if (!cache.Matches(key))
                {
                    if (point)
                        --remainingPointFaces;
                    stats.CacheUpdated = true;
                    const auto offset = directionalCascade ? CascadeScroll(cache, key, staticDithered) : glm::ivec2(0);
                    if (offset != glm::ivec2(0))
                    {
                        // Use the live atlas as the second image for the scroll. Copy back before
                        // drawing movable casters, so they never accumulate in the static image.
                        const auto dx    = uint32_t(std::abs(offset.x));
                        const auto dy    = uint32_t(std::abs(offset.y));
                        const auto dstX  = offset.x > 0 ? dx : 0u;
                        const auto dstY  = offset.y > 0 ? dy : 0u;
                        const auto width = resolution - dx, height = resolution - dy;
                        firstLive = copyDepth(name + " cache scroll",
                                              cache.Depth,
                                              texture,
                                              face,
                                              {x + dx - dstX, y + dy - dstY, x + dstX, y + dstY, width, height},
                                              clearLive);
                        const Scissor vertical {offset.x > 0 ? 0 : int32_t(width), 0, dx, resolution};
                        const Scissor horizontal {int32_t(dstX), offset.y > 0 ? 0 : int32_t(height), width, dy};
                        for (const auto& border : {vertical, horizontal})
                            if (border.Width && border.Height)
                                recordGeometry(name + " static cache",
                                               texture,
                                               face,
                                               cascade,
                                               matrix,
                                               settings,
                                               position,
                                               false,
                                               nullptr,
                                               staticCasters,
                                               true,
                                               true,
                                               stats,
                                               viewKey,
                                               light,
                                               &border);
                        lastLive            = copyDepth(name + " cache store",
                                                        texture,
                                                        cache.Depth,
                                                        face,
                                                        {x, y, x, y, resolution, resolution},
                                                        false);
                        stats.CacheScrolled = true;
                    }
                    else
                    {
                        KANS_FRAME_STAT(stats.CacheMissReason = cache.MissReason(key, directionalCascade != nullptr);)
                        ++view.ShadowStats.CacheMisses;
                        const auto rendered = recordGeometry(name + " static cache",
                                                             spot ? texture : cache.Depth,
                                                             face,
                                                             cascade,
                                                             matrix,
                                                             settings,
                                                             position,
                                                             point,
                                                             spot,
                                                             staticCasters,
                                                             true,
                                                             spot && !clearLive,
                                                             stats,
                                                             viewKey,
                                                             light);
                        if (spot)
                        {
                            // Rasterize with the live atlas viewport, including its pixel phase.
                            firstLive = rendered;
                            lastLive  = copyDepth(name + " cache store",
                                                  texture,
                                                  cache.Depth,
                                                  face,
                                                  {x, y, 0, 0, resolution, resolution},
                                                  false);
                        }
                        cache.Empty = point && emptyStaticFace;
                        cache.Casters         = stats.CastersDrawn;
                        cache.CasterCullFrame = gpuShadows ? frame.GpuCulling->Frame() : 0;
                        cache.CullName        = name;
                    }
                    stats.StaticCastersRendered = stats.CastersDrawn;
                    cache.Key                   = key;
                    cache.Valid                 = true;
                    KANS_FRAME_STAT(cache.HasKey = true;)
                    graph.ExportTexture(graph.ImportTexture(name + " static depth", cache.Depth));
                }
                else
                {
                    auto& work = point ? frame.Stats.PointFaces : spot ? frame.Stats.Spots : frame.Stats.Cascades;
                    ++work.Cached;
                    stats.CacheHit      = true;
                    stats.CachedCasters = cache.Casters;
                    if (point && cache.Empty)
                    {
                        if (!staticSections)
                        {
                            staticSections = 0;
                            for (auto i : staticCasters)
                                *staticSections += proxies[i].SectionCount;
                        }
                        stats.CastersCulled += *staticSections;
                        view.ShadowStats.CastersCulled += *staticSections;
                    }
                    ++view.ShadowStats.CacheHits;
                }
                const bool culled = !movableExtras && movableBoundsKnown && !Frustum(matrix).Intersects(movableBounds);
                const bool overlay = (!movableCasters.empty() && !culled) || movableExtras;
                if (culled)
                {
                    stats.CastersCulled += movableSections;
                    view.ShadowStats.CastersCulled += movableSections;
                }
                if (point)
                {
                    auto& cleared = shadows->ClearFaces[pointSlot * 6 + face];
                    if (cache.Empty && (stats.CacheHit || stats.CacheUpdated) && !overlay)
                    {
                        if (cleared.lock() == texture)
                        {
                            view.ShadowStats.PerPass.push_back(stats);
                            return;
                        }
                        cleared = texture;
                    }
                    else
                        cleared.reset();
                }
                if (!stats.CacheScrolled && !(spot && stats.CacheUpdated))
                    firstLive = lastLive = copyDepth(name + " cache copy",
                                                     cache.Depth,
                                                     texture,
                                                     face,
                                                     {sourceX, sourceY, x, y, resolution, resolution},
                                                     clearLive);
                const auto before = stats.CastersDrawn;
                if (overlay)
                    lastLive = recordGeometry(name,
                                              texture,
                                              face,
                                              cascade,
                                              matrix,
                                              settings,
                                              position,
                                              point,
                                              spot,
                                              movableCasters,
                                              false,
                                              true,
                                              stats,
                                              viewKey,
                                              light);
                stats.MovableCastersRendered = stats.CastersDrawn - before;
            }
            // Atlas operations affect only a tile. Preserve the other live tiles and their overlays.
            if (previous != previousLivePass.end())
                graph.DependsOn(firstLive, previous->second);
            previousLivePass[texture.get()] = lastLive;
            view.ShadowStats.CachedCasters += stats.CachedCasters;
            view.ShadowStats.StaticCastersRendered += stats.StaticCastersRendered;
            view.ShadowStats.MovableCastersRendered += stats.MovableCastersRendered;
            view.ShadowStats.PerPass.push_back(stats);
            ++view.ShadowStats.Passes;
        };
        if (dirEnabled)
        {
            KANS_PROFILE_SCOPE("Directional light shadow setup");
            if (cascades[0].TexelSize > 0)
            {
                if (shadows->Directional->GetDesc().Width != directional.Resolution * 2)
                    shadows->Directional = DepthTexture(*device, directional.Resolution * 2, false);
                uniforms.ShadowInfo = {float(directional.Cascades),
                                       float(directional.Filter),
                                       directional.NormalOffset,
                                       std::tan(glm::radians(directional.AngularRadius))};
                ++view.ShadowStats.ShadowedLights;
                for (uint32_t i = 0; i < directional.Cascades; ++i)
                {
                    const auto& c                     = cascades[i];
                    uniforms.CascadeViewProjection[i] = c.ViewProjection;
                    uniforms.CascadeSplits[i]         = c.Split;
                    uniforms.CascadeBlendStarts[i]    = c.BlendStart;
                    uniforms.CascadeTexel[i] = {c.TexelSize, c.DepthRange, float(directional.Resolution), c.Radius};
                    record("Directional shadow cascade " + std::to_string(i),
                           shadows->Directional,
                           0,
                           i,
                           c.ViewProjection,
                           directional,
                           {},
                           false,
                           nullptr,
                           LightId(view.Scene.dirLight.EntityID, 0),
                           {{}, view.Scene.dirLight.Dirction, {}, ShadowStillFrames},
                           &c);
                }
            }
        }
        static const auto pointNames = [] {
            std::array<std::string, 24> names;
            for (size_t i = 0; i < names.size(); ++i)
                names[i] = "Point shadow " + std::to_string(i / 6) + " face " + std::to_string(i % 6);
            return names;
        }();
        for (uint32_t slot = 0; slot < selected.size(); ++slot)
        {
            pointSlot = slot;
            KANS_PROFILE_SCOPE("Point light shadow setup");
            ++view.ShadowStats.ShadowedLights;
            auto        index    = selected[slot];
            const auto& light    = view.Scene.pointLights[index];
            auto        settings = light.Shadows.Validated();
            if (shadows->Points[slot]->GetDesc().Width != settings.Resolution)
                shadows->Points[slot] = DepthTexture(*device, settings.Resolution, true);
            frame.ClusterPointShadowIndices[slot] = index;
            if (index < EnginePointUniformLimit)
                uniforms.PointShadowIndices[index / 4][index % 4] = float(slot);
            uniforms.PointShadowPositionRange[slot]           = {light.Position, settings.MaxDistance};
            uniforms.PointShadowSourceRadius[slot]            = settings.SourceRadius;
            uniforms.PointShadowParams[slot]                  = {1.0f / settings.Resolution,
                                                                 settings.NormalOffset,
                                                                 settings.ConstantBias / (settings.Resolution * 16.0f),
                                                                 float(settings.Filter)};
            const auto projection =
                DeviceTextureProjection(glm::perspective(glm::radians(90.0f), 1.0f, .01f, settings.MaxDistance),
                                        device->GetCoordinateConventions());
            const auto id = LightId(UniqueShadowEntity(view.Scene.pointLights, index, EnginePointLightLimit), index);
            for (uint32_t face = 0; face < 6; ++face)
                record(pointNames[slot * 6 + face],
                       shadows->Points[slot],
                       face,
                       0,
                       projection * glm::lookAt(light.Position, light.Position + directions[face], ups[face]),
                       settings,
                       {light.Position, settings.MaxDistance},
                       true,
                       nullptr,
                       id,
                       shadows->PointMotion.at(id));
        }
        if (!spots.empty())
        {
            const auto atlasSize = shadows->SpotSelection.AtlasSize;
            retainSpotDepth = !oldTiles.empty() && spots.size() > 8 && shadows->Spots->GetDesc().Width == atlasSize;
            if (shadows->Spots->GetDesc().Width != atlasSize)
                shadows->Spots = DepthTexture(*device, atlasSize, false);
            for (uint32_t slot = 0; slot < spots.size(); ++slot)
            {
                KANS_PROFILE_SCOPE("Spot light shadow setup");
                const auto  tile     = spots[slot];
                const auto& light    = view.Scene.spotLights[tile.Light];
                auto        settings = light.Shadows.Validated();
                settings.Resolution  = tile.Resolution;
                uniforms.SpotShadowRect[tile.Light] =
                    glm::vec4(tile.X, tile.Y, tile.Resolution, tile.Resolution) / float(atlasSize);
                uniforms.SpotShadowParams[tile.Light] = {
                    settings.NormalOffset, 1.f / tile.Resolution, float(settings.Filter), settings.SourceRadius};
                ++view.ShadowStats.ShadowedLights;
                const auto id = LightId(tile.Entity, tile.Light);
                auto& depth = shadows->SpotDepths[tile.Light];
                const auto& projection = uniforms.SpotViewProjection[tile.Light];
                const glm::vec2 bias(settings.ConstantBias, settings.SlopeBias);
                if (retainSpotDepth && slot >= 8 && ((shadows->Frame + tile.Light) & 1) &&
                    depth.Projection == projection && depth.Bias == bias &&
                    shadows->SpotMotion.at(id).StillFrames >= ShadowStillFrames &&
                    std::find(oldTiles.begin(), oldTiles.end(), tile) != oldTiles.end())
                    continue;
                record("Spot shadow " + std::to_string(tile.Light),
                       shadows->Spots,
                       0,
                       slot,
                       projection,
                       settings,
                       {},
                       false,
                       &tile,
                       id,
                       shadows->SpotMotion.at(id));
                depth = {projection, bias};
            }
        }
        if (shadowBatch)
            frame.GpuCulling->ScheduleShadowBatch(graph, *device, *shadowBatch);
        std::unordered_set<std::string> keepableSpots;
        for (const auto& [id, motion] : shadows->SpotMotion)
            if (motion.StillFrames >= ShadowStillFrames)
                keepableSpots.insert(SpotCacheName(id));
        std::vector<decltype(shadows->StaticCaches)::iterator> idleSpots;
        for (auto it = shadows->StaticCaches.begin(); it != shadows->StaticCaches.end();)
        {
            if (usedCaches.count(it->first))
            {
                ++it;
                continue;
            }
            const auto& cache = it->second;
            if (cache.Spot && cache.Valid && keepableSpots.count(it->first) &&
                shadows->Frame - cache.LastSelected <= SpotCacheRetentionFrames)
                idleSpots.push_back(it++);
            else
                it = shadows->StaticCaches.erase(it);
        }
        std::stable_sort(idleSpots.begin(), idleSpots.end(), [](auto a, auto b) {
            return a->second.LastSelected > b->second.LastSelected;
        });
        uint64_t remaining = SpotCacheRetentionBytes;
        for (const auto it : idleSpots)
        {
            const auto resolution = it->second.Key.Settings.Resolution;
            const auto bytes      = uint64_t(resolution) * resolution * 4;
            if (bytes > remaining)
                shadows->StaticCaches.erase(it);
            else
                remaining -= bytes;
        }
        for (auto it = shadows->StaticImages.begin(); it != shadows->StaticImages.end();)
            it = usedImages.count(it->first) ? std::next(it) : shadows->StaticImages.erase(it);
        view.ShadowStats.CacheBytes = shadows->StaticCacheBytes();
        view.LightingUniforms = uniforms;
        if (cameraWork && frame.Complete)
            cameraWork->Shadows.push_back({cameraEye.viewMatrix,
                                           cameraEye.camera.GetProjectionMatrix(),
                                           view.Viewport,
                                           view.RenderLayers,
                                           cameraRevision,
                                           view.Shadows,
                                           uniforms,
                                           frame.ClusterPointShadowIndices});
    }

#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::Cookie {1, [](unsigned i) -> Shaders::Source {
                                               return {"SpotCookieAtlas",
                                                       R"(#version 450
void main() {
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p*2-1,0,1);
})",
                                                       R"(#version 450
layout(set=0,binding=0) uniform sampler2D Cookie;
layout(push_constant) uniform Tile { vec2 Origin; } tile;
layout(location=0) out vec4 Color;
void main() {
    vec2 uv = (gl_FragCoord.xy-tile.Origin)/128.0;
    // Imported textures use bottom-origin material UVs; the projection atlas
    // stores top-origin image rows, matching the light's device projection.
    uv.y = 1.0-uv.y;
    Color = vec4(textureLod(Cookie,uv,0).rgb,1);
}
)"};
                                           }};

    const Shaders::Family Shaders::ClearShadow {
        1,
        [](unsigned i) -> Shaders::Source {
            return {"StaticShadowClear",
                    "#version 450\nvoid main(){ vec2 p=vec2((gl_VertexIndex<<1)&2,gl_VertexIndex&2); "
                    "gl_Position=vec4(p*2-1,1,1); }",
                    "#version 450\nvoid main(){ gl_FragDepth=1.0; }"};
        }};

    const Shaders::Family Shaders::OpaqueShadow {
        1,
        [](unsigned i) -> Shaders::Source { return {"Opaque shadow depth", OpaqueDepthVertex, OpaqueDepthFragment}; }};

    const Shaders::Family Shaders::ShadowDepth {
        2,
        [](unsigned i) -> Shaders::Source {
            if (i == 1)
            {
                std::string fragment = DepthFragment;
                fragment.insert(fragment.find('\n') + 1, "#define KANS_LAYER_OUTPUT\n");
                return {"Render layers", DepthVertex, fragment, {}, nullptr, true};
            }
            return {"ShadowDepth", DepthVertex, DepthFragment, {}, nullptr, true, true, true};
        }};
#endif

} // namespace Kans
