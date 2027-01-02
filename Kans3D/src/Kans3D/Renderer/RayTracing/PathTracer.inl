#include "../Lighting/BeamSelection.h"
#include "../Lighting/FogMedium.h"
#include "../Geometry/OcclusionMap.h"
#include "../View/RenderWorld.h"
#include "../Resource/RenderAssetCache.h"
#include "RayTracingScene.h"
#include "RayVariants.h"

namespace Kans
{
    struct PathHistory
    {
        RenderHardware::Handle<RenderHardware::Texture>         Sum, Resolved;
        RenderHardware::Handle<RenderHardware::Buffer>          Distribution;
        RenderHardware::Handle<RenderHardware::ComputePipeline> Kernel[8];
        RenderHardware::Handle<RenderHardware::Texture>         Noise;
        RenderHardware::Handle<RenderHardware::Sampler>         NoiseSampler;
        bool                                                    BeamWarning = false;
        float                                                   FogTime     = 0;
        RenderHardware::Handle<RenderHardware::Buffer> CoverBuffer;
        std::shared_ptr<const OcclusionMap> Cover;
        uint64_t CoverRevision = 0;
        std::chrono::steady_clock::time_point                   Started;
        uint64_t                                                Hash = 0, SkyHash = 0;
        PostProcessSettings                                     Display;
    };

    bool PathOmitsBeams(const ViewTarget& target) { return target.Path && target.Path->BeamWarning; }

    static bool TraceReference(RenderGraph& graph, RenderFrame& frame)
    {
        using namespace RenderHardware;
        auto&                target = frame.Output;
        auto&                view   = frame.View;
        auto&                cfg    = view.PathTracer;
        auto                 device = frame.GetDevice();
        RayTracingStatistics stats {};
        RayTracingScene::Declare(graph, frame.World, view, target, device, stats, true);
        auto scene = frame.World.ReferenceScene;
        if (view.RequireRayMaterials && !scene->MaterialHash())
            frame.Complete = false;
        if (!target.Path)
            target.Path = std::make_shared<PathHistory>();
        auto& state = *target.Path;
        const auto fog    = view.Environment.Fog.Validated();
        const bool medium = fog.Enabled && fog.Extinction > 0 && (fog.Density > 0 || !view.FogVolumes.empty());
        state.BeamWarning = !medium && !view.Scene.spotLights.empty() && !SelectVisibleSpotBeams(frame).empty();
        struct Source
        {
            glm::vec4  Position {}, Direction {}, Energy {}, AxisX {}, AxisY {}, Scales {1};
            glm::uvec4 Info {};
        };
        std::vector<Source> lights;
        auto                add = [&](const auto& l, glm::vec3 rgb, float power, uint32_t type) -> Source& {
            auto& row  = lights.emplace_back();
            row.Energy = {rgb, glm::dot(rgb, glm::vec3(.2126f, .7152f, .0722f)) * power};
            row.Scales = {l.DiffuseScale,
                          l.SpecularScale,
                          medium && std::isfinite(l.VolumetricScattering) ? std::max(0.f, l.VolumetricScattering) : 0.f,
                          0};
            if constexpr (std::is_base_of_v<ShadowedLightEmission, std::decay_t<decltype(l)>>)
                row.Scales.w = medium && !l.VolumetricShadow ? 1.f : 0.f;
            row.Info.x = type;
            row.Info.y = l.RenderLayers;
            return row;
        };
        const auto& sun = view.Scene.dirLight;
        if (view.Scene.HasDirectionalLight && glm::length(sun.Dirction) > 0)
        {
            float radius  = glm::radians(sun.Shadows.AngularRadius);
            float width   = 2 * std::pow(std::sin(radius * .5f), 2.f);
            auto  energy  = LightRadiance(sun);
            auto& row     = add(sun, energy, 1, 0);
            row.Direction = {-glm::normalize(sun.Dirction), width};
            if (width > 0)
                row.Energy = {energy / (LightPi * width * (2 - width)), row.Energy.w};
        }
        auto sphere = [&](const auto& l, float angle) -> Source& {
            auto& row       = add(l, LightRadiance(l, ToCandela(l.Intensity, l.Unit, angle)), angle, 1);
            row.Position    = {l.Position, l.Range};
            row.Direction.w = -1;
            row.AxisX.w     = l.Shadows.SourceRadius;
            return row;
        };
        for (auto& l : view.Scene.pointLights)
            sphere(l, PointSolidAngle());
        for (auto& l : view.Scene.spotLights)
        {
            auto& row     = sphere(l, SpotSolidAngle(l.InnerConeAngle, l.OuterConeAngle));
            row.Direction = {glm::normalize(l.Direction), glm::cos(glm::radians(l.OuterConeAngle))};
            row.AxisY.w   = glm::cos(glm::radians(l.InnerConeAngle));
        }
        for (auto& l : view.Scene.areaLights)
        {
            bool  disc    = l.Shape == AreaLightShape::Disc;
            float area    = AreaLightArea(l.Shape, l.Width, l.Height, l.Radius);
            auto& row     = add(l,
                                LightRadiance(l, AreaLightRadiance(l.Intensity, l.Unit, area, l.TwoSided)),
                                LightPi * area * (l.TwoSided ? 2 : 1),
                                disc ? 3 : 2);
            row.Position  = {l.Position, l.Range};
            row.Direction = {glm::normalize(glm::cross(l.Right, l.Up)), 0};
            row.AxisX     = {l.Right * (disc ? l.Radius : l.Width * .5f), area};
            row.AxisY     = {l.Up * (disc ? l.Radius : l.Height * .5f), 0};
            row.Info.w    = l.TwoSided;
        }
        uint32_t analytic = uint32_t(lights.size());
        auto     surfaces = scene->Surfaces;
        bool subsurface = false;
        uint64_t hash     = 14695981039346656037ull;
        auto     mix      = [&](const auto& value) {
            auto bytes = reinterpret_cast<const unsigned char*>(&value);
            for (size_t i = 0; i < sizeof(value); ++i)
                hash = (hash ^ bytes[i]) * 1099511628211ull;
        };
        for (uint32_t i = 0; i < surfaces.size(); ++i)
        {
            auto& g = scene->Geometries()[i];
            auto& s = surfaces[i];
            // Bindless material rows can move between descriptor heaps. Hash
            // presence, resolved parameter bytes (Data.w) and the images below,
            // while keeping the actual indices for this dispatch.
            auto geometry = g;
            auto surface = s;
            // Vertices and Indices identify the source. Posed attributes rotate with
            // the frame slot, even when the deformation revisions have not changed.
            geometry.Positions = geometry.Normals = 0;
            geometry.AlphaMaterial = uint32_t(g.AlphaMaterial != UINT32_MAX);
            geometry.SurfaceIndex = uint32_t(g.SurfaceIndex != UINT32_MAX);
            surface.Data.x = uint32_t(s.Data.x != UINT32_MAX);
            mix(geometry);
            mix(surface);
            subsurface |= (s.Data.y >> 31) != 0;
            const auto triangles = s.Data.y & 0x7fffffffu;
            glm::vec3 emission = glm::vec3(g.Emission) * g.Emission.w;
            if (glm::length(emission) <= 0)
                continue;
            s.Data.z = uint32_t(lights.size());
            for (uint32_t j = 0; j < triangles; ++j)
            {
                auto& row  = lights.emplace_back();
                row.Energy = {emission, 0};
                row.Info   = {4, i, j, 1};
            }
        }
        for (auto& instance : scene->Instances())
            mix(instance.Mask);
        if (view.LayerLights)
            for (const auto& record : scene->Records())
                mix(record.RenderLayers);
        for (auto& light : lights)
            mix(light);
        for (auto& image : scene->AlphaImages())
            mix(image.get());
        const auto maps = frame.GetMaterialEnvironment();
        auto sky = view.EnvironmentMaps.Skybox ? view.EnvironmentMaps.Skybox : maps[1];
        auto brdf = maps[2];
        auto& settings = view.Environment;
        float angle    = glm::radians(settings.Rotation);
        bool  mapped   = cfg.Environment && (view.EnvironmentMaps.Skybox || view.EnvironmentMaps.RadianceMap);
        struct Params
        {
            glm::mat4  Inverse;
            glm::vec4  Environment, Background;
            glm::uvec4 Samples, Counts;
            glm::vec4  Options;
        } params {glm::inverse(frame.SceneProjection() * view.Scene.sceneCamera.viewMatrix),
                  {mapped ? settings.DiffuseIntensity : 1.f,
                   mapped ? settings.SpecularIntensity : 1.f,
                   std::cos(angle),
                   std::sin(angle)},
                  {cfg.Environment ? settings.BackgroundColor : glm::vec3(0), mapped ? settings.SkyboxIntensity : 1.f},
                  {0, 0, cfg.MaxBounces, cfg.Seed},
                  {lights.size(), analytic, cfg.Strategy % 3, cfg.Environment},
                  {cfg.FireflyClamp, float(mapped), float(cfg.Strategy == 3), settings.SurfaceWetness}};
        frame.World.UpdateCover();
        auto cover=frame.World.Cover;
        mix(cover.get());
        if (cover) mix(cover->Revision);
        mix(brdf.get());
        mix(params);
        mix(cfg);
        mix(view.Scene.sceneCamera.Position);
        mix(sky.get());
        mix(target.GetSize());
        if (fog.Enabled)
        {
            mix(fog.Density);
            mix(fog.HeightFalloff);
            mix(fog.BaseHeight);
            mix(fog.Extinction);
            mix(fog.Albedo);
            mix(fog.Anisotropy);
            mix(fog.StartDistance);
            mix(fog.Noise);
            mix(fog.NoiseScale);
            mix(fog.NoiseAmount);
            mix(fog.NoiseScroll);
            mix(fog.FollowWind);
            bool followsWind = fog.Noise && fog.FollowWind && fog.Density > 0;
            for (const auto& volume : view.FogVolumes)
            {
                const auto& m = volume.Medium;
                mix(volume.Transform);
                mix(volume.EntityID);
                mix(m.Shape);
                mix(m.EdgeFalloff);
                mix(m.Albedo);
                mix(m.Density);
                mix(m.Noise);
                mix(m.NoiseScale);
                mix(m.NoiseAmount);
                mix(m.NoiseScroll);
                mix(m.FollowWind);
                followsWind |= m.FollowWind && (m.Noise || fog.Noise) && m.Density > 0;
            }
            if (followsWind)
                for (const auto& field : view.FogWind)
                    if (field.Kind.x == uint32_t(FieldType::Wind) && field.Kind.y == uint32_t(FieldShape::Infinite) &&
                        (field.Filter.y & uint32_t(FieldSystem::Particles)))
                    {
                        mix(field.DirectionStrength);
                        mix(field.Rotation);
                        mix(field.NoisePulse);
                    }
        }
        mix(scene->MaterialHash());
        bool reset = !state.Sum || state.Hash != hash || !target.PathSamples;
        if (reset)
        {
            state.FogTime      = view.Time;
            state.Hash         = hash;
            state.Started      = std::chrono::steady_clock::now();
            target.PathSamples = 0;
        }
        uint32_t batch = std::max(1u, cfg.SamplesPerFrame);
        if (cfg.MaxSamples)
            batch = std::min(batch, cfg.MaxSamples - target.PathSamples);
        const auto display = view.GetPostProcessSettings();
        const auto resolve = [&](GraphTexture resolved) {
            auto hdr = graph.ImportTexture("SceneHDR", target.GetHDR());
            graph.AddPass("Reference HDR resolve",
                          {{resolved, GraphAccess::TransferRead}, {hdr, GraphAccess::TransferWrite}},
                          [resolved, hdr](auto& c) { c.Commands.CopyTexture(c.Texture(resolved), {}, c.Texture(hdr)); });
            state.Display = display;
        };
        if (!batch)
        {
            if (display == state.Display && display.Exposure.Mode != ExposureMode::Automatic)
                return false;
            resolve(graph.ImportTexture("Path radiance", state.Resolved));
            return true;
        }
        params.Samples.x = target.PathSamples;
        params.Samples.y = batch;
        auto desc        = target.GetHDR()->GetDesc();
        if (!state.Sum || state.Sum->GetDesc().Width != desc.Width || state.Sum->GetDesc().Height != desc.Height)
        {
            desc.PixelFormat = Format::RGBA32Float;
            desc.Usage       = RenderHardware::TextureUsage::Storage | RenderHardware::TextureUsage::CopySource;
            state.Sum        = device->CreateTexture(desc);
            desc.PixelFormat = Format::RGBA16Float;
            state.Resolved   = device->CreateTexture(desc);
        }
        hash = 14695981039346656037ull;
        mix(sky.get());
        mix(params.Environment);
        mix(params.Background);
        mix(params.Options.z);
        mix(mapped);
        size_t bytesNeeded = (8192 + lights.size()) * sizeof(float);
        bool   allocate    = !state.Distribution || state.Distribution->GetDesc().Bytes < bytesNeeded;
        if (allocate)
            state.Distribution = device->CreateBuffer({bytesNeeded, BufferUsage::Storage});
        uint32_t phase  = allocate || hash != state.SkyHash ? 1u : 2u;
        state.SkyHash   = hash;
        auto  materials = scene->MaterialGroup();
        // Each section needs its instance for layer filtering and subsurface walks.
        {
            uint32_t owner = 0;
            for (size_t i = 0; i < surfaces.size(); ++i)
            {
                while (owner + 1 < scene->Records().size() && scene->Records()[owner + 1].Geometry <= i)
                    ++owner;
                auto& data = surfaces[i].Data;
                data.w = (owner << 1) | (data.w & 1u);
            }
        }
        const unsigned mode = (subsurface ? 4 : 0) + (medium ? 2 : 0) + (materials ? 1 : 0);
        auto& selected = state.Kernel[mode];
        if (!selected)
        {
            const auto& data = Shaders::PathDistribution(mode).Product();
            if (auto error = std::get_if<AssetError>(&data))
                throw std::runtime_error(error->Message);
            using B     = BindingType;
            BindGroupLayoutDesc descLayout {0,
                                            {{0, B::AccelerationStructure},
                                             {1, B::StorageTexture},
                                             {2, B::ReadOnlyStorageBuffer},
                                             {3, B::ReadOnlyStorageBuffer},
                                             {4, B::ReadOnlyStorageBuffer},
                                             {5, B::StorageTexture},
                                             {6, B::CombinedTextureSampler},
                                             {7, B::ReadOnlyStorageBuffer},
                                             {8, B::StorageBuffer},
                                             {9, B::UniformBuffer},
                                             {10, B::CombinedTextureSampler},
                                             {11, B::ReadOnlyStorageBuffer}}};
            if (medium)
            {
                descLayout.Entries.push_back({12, B::UniformBuffer});
                descLayout.Entries.push_back({13, B::UniformBuffer});
                descLayout.Entries.push_back({14, B::CombinedTextureSampler});
            }
            auto                                 layout = device->CreateBindGroupLayout(descLayout);
            std::vector<Handle<BindGroupLayout>> layouts {layout};
            if (materials)
                layouts.push_back(view.Assets->GetBindlessMaterialLayout());
            selected = device->CreateComputePipeline(
                {device->CreateShader(std::get<ShaderData>(data)), layouts, 4, "Reference path tracing"});
        }
        auto upload = [&](const void* data, size_t bytes, BufferUsage usage = BufferUsage::Storage) {
            auto buffer = device->CreateBuffer({std::max<size_t>(bytes, 16), usage, MemoryUsage::Upload});
            if (bytes)
                buffer->Write(0, data, bytes);
            return buffer;
        };
        if (!state.CoverBuffer || cover != state.Cover || (cover && cover->Revision != state.CoverRevision))
        {
            state.Cover = cover;
            state.CoverRevision = cover ? cover->Revision : 0;
            state.CoverBuffer = cover ? upload(cover->Packed.data(),cover->Packed.size()*sizeof(float)) :
                                         device->CreateBuffer({64, BufferUsage::Storage});
        }
        auto          kernel = selected;
        BindGroupDesc group {kernel->GetDesc().GroupLayouts.front()};
        group.Entries = {{0},
                         {1},
                         {2, scene->InstanceBuffer()},
                         {3, scene->GeometryBuffer()},
                         {4, upload(surfaces.data(), surfaces.size() * sizeof(RayTracingScene::SectionInfo))},
                         {5},
                         {6, {}, 0, 0, sky, frame.Services.GetMaterialEnvironmentSampler()},
                         {7, upload(lights.data(), lights.size() * sizeof(Source))},
                         {8, state.Distribution},
                         {9, upload(&params, sizeof(params), BufferUsage::Uniform)},
                         {10, {}, 0, 0, brdf, frame.Services.GetMaterialEnvironmentSampler()},
                         {11, state.CoverBuffer}};
        if (medium)
        {
            if (!state.Noise)
                FogMedium::CreateNoise(*device, state);
            struct MediumParameters
            {
                glm::vec4 Medium, AlbedoG, Noise, Scroll, Eye;
            } p;
            p.Eye        = glm::vec4(view.Scene.sceneCamera.Position, 1);
            auto volumes = FogMedium::Pack(p, fog, view, state.FogTime);
            group.Entries.push_back({12, upload(&p, sizeof(p), BufferUsage::Uniform)});
            group.Entries.push_back({13, upload(volumes.data(), sizeof(volumes), BufferUsage::Uniform)});
            group.Entries.push_back({14, {}, 0, 0, state.Noise, state.NoiseSampler});
        }
        group.Entries[0].Structure       = scene->TopLevel();
        group.Entries[1].TextureResource = state.Resolved;
        group.Entries[5].TextureResource = state.Sum;
        group.Entries[1].Subresource = group.Entries[5].Subresource = TextureSubresource {};
        auto bindings                                               = device->CreateBindGroup(group);
        auto cdf      = graph.ImportBuffer("Path sampling distribution", state.Distribution);
        auto rt = scene->Trace(kernel, RayTracingScene::TraceKind::Path, uint32_t(medium) | (uint32_t(subsurface) << 1));
        auto dispatch = [=](RenderGraphContext& c, uint32_t phase) {
            if (!phase)
                c.Commands.BindRayTracingPipeline(rt.Pipeline);
            else
                c.Commands.BindComputePipeline(kernel);
            c.Commands.BindGroup(bindings);
            if (materials)
                c.Commands.BindGroup(materials);
            for (auto& image : scene->AlphaImages())
                if (image)
                    c.Commands.UseBindlessTexture(image);
            c.Commands.PushConstants(0, &phase, sizeof(phase));
            if (!phase)
                c.Commands.TraceRays(rt.Table, desc.Width, desc.Height, 1);
            else
                c.Commands.Dispatch(1, 1);
        };
        auto                  table    = graph.ImportBuffer("Ray tracing TLAS", scene->InstanceBuffer());
        auto                  geometry = graph.ImportBuffer("Ray tracing geometry", scene->GeometryBuffer());
        auto                  map      = graph.ImportTexture("Path environment", sky);
        std::vector<GraphUse> uses {
            {table, GraphAccess::StorageRead}, {geometry, GraphAccess::StorageRead}, {map, GraphAccess::SampledRead}};
        if (medium)
            uses.push_back({graph.ImportTexture("Path density noise", state.Noise), GraphAccess::SampledRead});
        if (reset)
        {
            auto init = uses;
            init.push_back({cdf, phase == 1 ? GraphAccess::StorageWrite : GraphAccess::StorageReadWrite});
            graph.AddPass(
                "Reference light distribution", GraphPassKind::Compute, init, [=](auto& c) { dispatch(c, phase); });
        }
        uses.push_back({graph.ImportTexture("Reference BRDF LUT", brdf), GraphAccess::SampledRead});
        uses.push_back({cdf, GraphAccess::StorageRead});
        uses.push_back({graph.ImportTexture("Path accumulation", state.Sum), GraphAccess::StorageReadWrite});
        auto resolved = graph.ImportTexture("Path radiance", state.Resolved);
        uses.push_back({resolved, GraphAccess::StorageWrite});
        graph.AddPass("Reference paths", GraphPassKind::Compute, uses, [=](auto& c) { dispatch(c, 0); });
        resolve(resolved);
        // Display temporary shading, but never count it toward a sample cap
        // or blend it into the next dispatch, even across views or kernels.
        frame.PendingPathSamples = rt.Provisional || !scene->MaterialHash() ? 0 : target.PathSamples + batch;
        target.PathSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - state.Started).count();
        return true;
    }
#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::PathDistribution {8, [](unsigned mode) -> Shaders::Source {
        auto source = PathShader(mode & 2, mode & 4, mode & 1);
        source.insert(source.find('\n', source.find("#version")) + 1, "#define KANS_CDF\n#define KANS_PIPELINE\n");
        return {"Reference path tracing", {}, {}, std::move(source)};
    }};

    std::string PathShader(bool medium, bool subsurface, bool materials)
    {
        std::string shader =
#include "PathSurface.inl"
            ;
        if (medium)
            shader +=
#include "PathMedium.inl"
                ;
        // Scattering reads the bindless Standard material table.
        if (subsurface && materials)
        {
            shader.insert(shader.find('#', shader.find("460")), "#define PATH_SUBSURFACE\n");
            shader +=
#include "PathSubsurface.inl"
                ;
        }
        shader +=
#include "PathLighting.inl"
            ;
        if (materials)
            shader.insert(shader.find('#', shader.find("460")), "#define MATERIALS\n");
        return shader;
    }
#endif
} // namespace Kans
