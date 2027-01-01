#include "KansEditorCore/Profiling/BenchmarkRun.h"
#include <chrono>
#include <cstring>
#include <fstream>
#include <map>
#include "Kans3D/Script/ScriptEngine.h"
#include "Kans3D/Script/Bindings/ScriptInput.h"
#include <set>
#include <thread>
#include <glm/gtc/matrix_transform.hpp>
#include "Kans3D/Core/Debug/ApplicationFrameProfile.h"
#include "Kans3D/Project/Project.h"
#include "Kans3D/RHI/Vulkan/VulkanDevice.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Renderer/View/ViewTarget.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Agent/HeadlessPlayback.h"
#include "KansEditorCore/Profiling/BenchmarkProgress.h"
#include "KansEditorCore/Profiling/BenchmarkScene.h"
#include "KansEditorCore/Profiling/FrameProfilerModel.h"
#include "KansEditorCore/Scene/SceneOpenQueue.h"

#ifdef _WIN32
#include <Windows.h>
#include <intrin.h>
#elif defined(__linux__)
#include <sys/utsname.h>
#endif

namespace Kans::Benchmark
{
    namespace fs = std::filesystem;
    namespace RH = RenderHardware;
    using LoadClock = std::chrono::steady_clock;
    namespace
    {
        template<class T>
        T Checked(std::variant<T, AssetError> value)
        {
            if (const auto* error = std::get_if<AssetError>(&value))
                throw std::runtime_error(error->Message);
            return std::get<T>(std::move(value));
        }

        std::string CpuName()
        {
#if defined(_WIN32) && (defined(_M_X64) || defined(_M_IX86))
            int registers[4] {};
            __cpuid(registers, int(0x80000000u));
            if (uint32_t(registers[0]) >= 0x80000004u)
            {
                char brand[49] {};
                for (int i = 0; i < 3; ++i)
                {
                    __cpuid(registers, int(0x80000002u) + i);
                    std::memcpy(brand + i * sizeof(registers), registers, sizeof(registers));
                }
                std::string name(brand);
                const auto  start = name.find_first_not_of(' ');
                if (start != std::string::npos)
                    return name.substr(start, name.find_last_not_of(' ') - start + 1);
            }
#elif defined(__linux__)
            std::ifstream cpu("/proc/cpuinfo");
            for (std::string line; std::getline(cpu, line);)
                if (line.rfind("model name", 0) == 0 || line.rfind("Hardware", 0) == 0)
                {
                    const auto colon = line.find(':');
                    const auto start = line.find_first_not_of(" \t", colon + 1);
                    if (colon != std::string::npos && start != std::string::npos)
                        return line.substr(start);
                }
#endif
            return "unknown";
        }

        std::string OsName()
        {
#ifdef _WIN32
            const auto module     = GetModuleHandleW(L"ntdll.dll");
            using VersionFunction = LONG(WINAPI*)(OSVERSIONINFOW*);
            const auto version =
                module ? reinterpret_cast<VersionFunction>(GetProcAddress(module, "RtlGetVersion")) : nullptr;
            OSVERSIONINFOW info {};
            info.dwOSVersionInfoSize = sizeof(info);
            if (version && version(&info) == 0)
                return "Windows " + std::to_string(info.dwMajorVersion) + "." + std::to_string(info.dwMinorVersion) +
                       "." + std::to_string(info.dwBuildNumber);
            return "Windows";
#elif defined(__linux__)
            utsname info {};
            if (uname(&info) == 0)
                return std::string(info.sysname) + " " + info.release + " " + info.machine;
            return "Linux";
#else
            return "unknown";
#endif
        }

        YAML::Node Machine(const RH::Device& device)
        {
            const auto vulkan = RH::GetVulkanDeviceIdentity(device);
            YAML::Node node;
            node["gpu"]           = JsonString(vulkan.GPU);
            node["driver"]        = JsonString(vulkan.Driver);
            node["api"]           = JsonString("Vulkan");
            node["api_version"]   = JsonString(vulkan.ApiVersion);
            node["cpu"]           = JsonString(CpuName());
            node["os"]            = JsonString(OsName());
            node["build_config"]  = JsonString(KANS_BENCHMARK_BUILD);
            node["engine_commit"] = std::string_view(KANS_BENCHMARK_COMMIT).empty() ? YAML::Node(YAML::NodeType::Null) :
                                                                                      JsonString(KANS_BENCHMARK_COMMIT);
            node["vulkan_validation"] = vulkan.Validation;
            node["tracy_build"] =
#ifdef TRACY_ENABLE
                true;
#else
                false;
#endif
            return node;
        }

        std::vector<Entity> Entities(Scene& scene)
        {
            auto entities = scene.GetRootEntities();
            for (size_t i = 0; i < entities.size(); ++i)
            {
                auto children = scene.GetChildren(entities[i]);
                entities.insert(entities.end(), children.begin(), children.end());
            }
            return entities;
        }

        Entity FindCamera(const std::vector<Entity>& entities)
        {
            Entity camera;
            for (auto entity : entities)
                if (entity.HasComponent<CameraComponent, TagComponent>() &&
                    entity.GetComponent<TagComponent>().Tag == "BenchmarkCamera" &&
                    (!camera || uint64_t(entity.GetUUID()) < uint64_t(camera.GetUUID())))
                    camera = entity;
            return camera;
        }

        void StartTimelines(Scene& scene, const std::vector<Entity>& entities, double startSeconds)
        {
            for (auto entity : entities)
                if (entity.HasComponent<TimelinePlayerComponent>() &&
                    entity.GetComponent<TimelinePlayerComponent>().PlayOnStart)
                {
                    auto& timeline       = entity.GetComponent<TimelinePlayerComponent>();
                    timeline.ClockSource = TimelineClockSource::Timeline;
                    if (!scene.PrepareTimeline(entity) || !timeline.Player->Play())
                        throw std::runtime_error("Cannot start benchmark timeline " + timeline.Timeline.ToString() +
                                                 " on entity " + std::to_string(uint64_t(entity.GetUUID())));
                    if (startSeconds > 0 && !timeline.Player->Seek(startSeconds))
                        throw std::runtime_error("Cannot seek benchmark timeline " + timeline.Timeline.ToString());
                }
        }

        struct CameraPath
        {
            Entity Authored;
            Camera Lens;
            Bounds WorldBounds;

            void Apply(Scene& scene, RenderView& view, double phase, bool usePrimary)
            {
                if (usePrimary)
                {
                    Authored = scene.GetCameraEntity();
                    if (!Authored)
                        throw std::runtime_error("--benchmark-camera scene requires an active primary camera");
                }
                auto& camera = view.Scene.sceneCamera;
                if (Authored)
                {
                    const auto transform = scene.GetWorldTransform(Authored);
                    camera.camera        = Authored.GetComponent<CameraComponent>().SceneCamera;
                    camera.Position      = glm::vec3(transform[3]);
                    camera.viewMatrix    = glm::inverse(transform);
                    return;
                }
                camera.camera     = Lens;
                camera.Position   = OrbitPosition(WorldBounds, phase);
                const auto center = WorldBounds.IsValid() ? WorldBounds.Center() : glm::vec3(0);
                camera.viewMatrix = glm::lookAt(camera.Position, center, glm::vec3(0, 1, 0));
            }
        };

        CameraPath MakeCameraPath(Scene& scene, glm::uvec2 size, const std::vector<Entity>& entities)
        {
            CameraPath path;
            path.Authored = FindCamera(entities);
            if (path.Authored)
                return path;
            if (const auto primary = scene.GetCameraEntity())
                path.Lens = primary.GetComponent<CameraComponent>().SceneCamera;
            for (auto entity : scene.GetRootEntities())
                path.WorldBounds.Expand(scene.GetWorldBounds(entity));
            const float radius = path.WorldBounds.IsValid() ? (std::max)(path.WorldBounds.Radius(), 2.f) : 2.f;
            path.Lens.SetProjectionMatirx(glm::perspective(
                glm::radians(55.f), float(size.x) / float(size.y), (std::max)(.025f, radius / 5000.f), radius * 8.f));
            return path;
        }

        const char* AaName(AntiAliasing aa)
        {
            switch (aa)
            {
                case AntiAliasing::None:
                    return "None";
                case AntiAliasing::FXAA:
                    return "FXAA";
                case AntiAliasing::MSAA2:
                    return "MSAA2";
                case AntiAliasing::MSAA4:
                    return "MSAA4";
                case AntiAliasing::MSAA8:
                    return "MSAA8";
                case AntiAliasing::TAA:
                    return "TAA";
            }
            throw std::logic_error("Invalid anti-aliasing mode");
        }

        YAML::Node Resolution(glm::uvec2 size)
        {
            YAML::Node node;
            node["width"]  = size.x;
            node["height"] = size.y;
            return node;
        }

        YAML::Node ShadowProfiles(Scene& scene)
        {
            using Profile = std::tuple<std::string_view, uint32_t, uint32_t, uint32_t>;
            std::set<Profile> profiles;
            const auto        add = [&](std::string_view type, const ShadowSettings& input) {
                const auto shadow = input.Validated();
                if (shadow.Enabled)
                    profiles.emplace(
                        type, shadow.Resolution, uint32_t(shadow.Filter), type == "directional" ? shadow.Cascades : 0u);
            };
            for (auto entity : Entities(scene))
            {
                if (entity.HasComponent<DirLightComponent>())
                    add("directional", entity.GetComponent<DirLightComponent>().Shadows);
                if (entity.HasComponent<PointLightComponent>())
                    add("point", entity.GetComponent<PointLightComponent>().Shadows);
                if (entity.HasComponent<SpotLightComponent>())
                    add("spot", entity.GetComponent<SpotLightComponent>().Shadows);
            }
            YAML::Node nodes(YAML::NodeType::Sequence);
            for (const auto& [type, resolution, filter, cascades] : profiles)
            {
                YAML::Node node;
                node["type"]       = JsonString(type);
                node["resolution"] = resolution;
                node["filter"]     = filter;
                if (cascades)
                    node["cascades"] = cascades;
                nodes.push_back(node);
            }
            return nodes;
        }

        YAML::Node Settings(const Options&         options,
                            const CameraPath&      path,
                            const RenderView&      view,
                            Scene&                 scene,
                            const FrameStatistics& effective)
        {
            YAML::Node node;
            node["scene"]                  = JsonString(options.Scene);
            node["resolution"]             = Resolution(view.Viewport);
            node["render_resolution"]      = Resolution(effective.RenderSize);
            node["frames"]                 = options.Frames;
            node["warmup"]                 = options.Warmup;
            node["start_seconds"]          = options.StartSeconds;
            node["frames_in_flight"]       = options.FramesInFlight;
            node["fixed_timestep_seconds"] = FixedStepSeconds;
            node["mode"]                   = JsonString("offscreen_render_only");
            node["vsync"]                  = false;
            node["camera_path"] = JsonString(options.SceneCamera ? "scene" : path.Authored ? "BenchmarkCamera" : "bounds_orbit");
            if (path.Authored)
            {
                node["camera_entity"] = uint64_t(path.Authored.GetUUID());
                node["camera_name"] = JsonString(path.Authored.GetComponent<TagComponent>().Tag);
            }
            const auto& lens                   = view.Scene.sceneCamera.camera;
            node["anti_aliasing"]["requested"] = JsonString(AaName(lens.GetAntiAliasing()));
            node["anti_aliasing"]["effective"] = JsonString(AaName(effective.EffectiveAA));
            node["anti_aliasing"]["samples"]   = effective.EffectiveSamples;
            constexpr const char* modes[] {
                "Native", "Quality", "Balanced", "Performance", "UltraPerformance", "Custom"};
            const auto upscale                      = lens.GetUpscaling();
            const bool taa                          = effective.EffectiveAA == AntiAliasing::TAA;
            node["upscaler"]["name"]                = JsonString(taa ? "FSR3" : "None");
            node["upscaler"]["requested_mode"]      = JsonString(modes[size_t(upscale.Mode)]);
            node["upscaler"]["effective_ratio"]     = taa ? upscale.Ratio() : 1.f;
            if (taa && options.TargetGpuMilliseconds > 0)
            {
                node["upscaler"]["target_gpu_ms"]   = options.TargetGpuMilliseconds;
                node["upscaler"]["effective_ratio"] = float(view.Viewport.x) / effective.RenderSize.x;
            }
            RenderView qualityView;
            qualityView.Quality             = view.Quality;
            qualityView.Environment         = scene.GetEnvironmentSettings();
            qualityView.SpotShadowAtlasSize = view.SpotShadowAtlasSize;
            qualityView.BeamHalfResolution  = view.BeamHalfResolution;
            qualityView.ApplyScalability();
            const auto& environment                 = qualityView.Environment;
            const auto  post                        = view.GetPostProcessSettings();
            auto        quality                     = node["quality"];
            quality["scalability"]                  = JsonString(ScalabilityTierNames[uint32_t(view.Quality)]);
            quality["half_resolution_effects"]      = qualityView.HalfResolutionEffects;
            quality["pipeline"]                     = JsonString(view.Pipeline);
            quality["shadow_profiles"]              = ShadowProfiles(scene);
            quality["depth_prepass"]                = view.DepthPrepass;
            quality["cache_static_shadows"]         = view.CacheStaticShadows;
            quality["batch_static_meshes"]          = view.BatchStaticMeshes;
            quality["spot_shadow_atlas_size"]       = qualityView.SpotShadowAtlasSize;
            quality["max_shadowed_point_lights"]    = view.MaxShadowedPointLights;
            quality["max_shadowed_spot_lights"]     = view.MaxShadowedSpotLights;
            quality["beam_half_resolution"]         = qualityView.BeamHalfResolution;
            quality["environment_map"]              = JsonString(environment.Map.generic_u8string());
            quality["skybox"]                       = environment.ShowSkybox;
            quality["fog"]                          = environment.Fog.Enabled;
            quality["fog_grid_pixel_size"]          = environment.Fog.GridPixelSize;
            quality["fog_depth_slices"]             = environment.Fog.DepthSlices;
            quality["gtao"]                         = environment.AmbientOcclusion.Enabled;
            quality["gtao_full_resolution"]         = environment.AmbientOcclusion.FullResolution;
            quality["gtao_slices"]                  = environment.AmbientOcclusion.Slices;
            quality["gtao_steps"]                   = environment.AmbientOcclusion.Steps;
            quality["ssr"]                          = environment.ScreenSpaceReflections.Enabled;
            quality["ssr_half_resolution"]          = environment.ScreenSpaceReflections.HalfResolution;
            quality["ssr_steps"]                    = environment.ScreenSpaceReflections.MaxSteps;
            quality["bloom"]                        = post.Bloom.Enabled;
            quality["bloom_mip_count"]              = effective.BloomMipCount;
            quality["bloom_high_quality_filtering"] = post.Bloom.HighQualityFiltering;
            quality["depth_of_field"]               = post.DepthOfField.Active();
            quality["depth_of_field_samples"]       = post.DepthOfField.Samples;
            quality["tone_mapping"]                 = uint32_t(post.ToneMapping);
            quality["exposure_mode"]                = uint32_t(post.Exposure.Mode);
            return node;
        }

        YAML::Node Run(Scene&                             scene,
                       AssetManager&                      assets,
                       const Options&                     options,
                       const std::shared_ptr<RH::Device>& device,
                       const ComplexSceneData*            complex,
                       LoadClock::time_point              loadStart,
                       bool                               asyncLoad = false,
                       const PluginHost*                  plugins   = nullptr)
        {
            if (options.FramesInFlight < 1 || options.FramesInFlight > MaxFramesInFlight ||
                device->GetDesc().FramesInFlight != options.FramesInFlight)
                throw std::invalid_argument("Benchmark device must match the requested frames in flight");
            const glm::uvec2 resolution {options.Width, options.Height};
            scene.SetPrefabAssetManager(&assets);
            scene.BeginLoad(device); // Queues registered Products (including Model prefabs) and their dependencies.
            scene.OnViewportResize(resolution.x, resolution.y);
            CameraPath path;
            auto&      world                             = scene.GetRenderWorld();
            world.Settings.Piplinestate.EnableGridShader = false;
            auto       renderer                          = Renderer::Acquire(device);
            ViewTarget target(device, 1);
            if (plugins)
                plugins->InstallRenderFeatures(target.GetDefaultFeatures());
            RenderView view;
            ApplyProjectSpotShadows(view);
            view.Viewport                             = resolution;
            view.Quality                              = options.Quality;
            view.DynamicResolution.TargetMilliseconds = options.TargetGpuMilliseconds;
            view.FrameTimeDelta                       = TimeStep(FixedStepSeconds);
            view.Assets                               = renderer->AcquireAssetCache(assets);
            view.Assets->SetAsyncMaterialPipelines(asyncLoad);
            view.Assets->SetHeadlessTextureWarmup(asyncLoad);
            view.UpdatePrefabs                        = !asyncLoad;
            view.SpotShadowAtlasSize                  = complex ? 1024 : view.SpotShadowAtlasSize;
            // Three consecutive complete renders span the normal frame-slot rotation
            // and allow a freshly decoded dependency to trigger another round of requests.
            constexpr uint32_t readyFrames = 3;
            uint32_t           loadFrames = 0, consecutive = 0, loadingTotal = 0;
            uint32_t           readyDraws      = 0;
            bool               firstFrameReady = false, initialized = false;
            std::optional<HeadlessPlayback> playback;
            const auto updatePlayback = [&](TimeStep step) {
                scene.OnUpdate(step);
                // A benchmark report describes one scene and its imported assets.
                if (options.SceneCamera)
                    if (auto path = ScriptInput::TakeSceneLoad())
                        throw std::runtime_error("A benchmark cannot change scenes. A script requested " + *path);
            };
            double             firstFrameSeconds = 0, lastUploadSeconds = 0, openUploadMilliseconds = 0;
            const auto         recordStreaming = [&](const FrameStatistics& stats, bool opening) {
                const auto elapsed = std::chrono::duration<double>(LoadClock::now() - loadStart).count();
                if (stats.TextureStreaming.UploadMilliseconds > 0)
                    lastUploadSeconds = elapsed;
                if (opening)
                    openUploadMilliseconds += stats.TextureStreaming.UploadMilliseconds;
                return elapsed;
            };
            ProgressWriter     progress(options.Progress);
            for (;;)
            {
                KANS_PROFILE_SCOPE("Benchmark loading frame");
                if (asyncLoad)
                    scene.PumpLoad(LoadClock::now() + std::chrono::milliseconds(4));
                else
                    scene.PumpLoad();
                auto state = scene.GetLoadState();
                if (state.HasFailures())
                    throw std::runtime_error("Benchmark scene load failed:" + state.Describe());
                // Ray material preparation may overlap camera and timeline
                // initialization. Keep the final readiness check below.
                if (!initialized && state.PendingCount() == state.PendingRayMaterials)
                {
                    const auto entities = Entities(scene);
                    if (options.SceneCamera || std::any_of(entities.begin(), entities.end(), [](Entity entity) {
                            return entity.HasComponent<VideoPlayerComponent>() &&
                                   entity.GetComponent<VideoPlayerComponent>().PlayOnStart;
                        }))
                    {
                        if (options.SceneCamera && !options.Scene.empty())
                            scene.RuntimePath = options.Scene;
                        playback.emplace(scene, options.SceneCamera);
                        if (options.StartSeconds > 0)
                            playback->Seek(options.StartSeconds);
                        updatePlayback(TimeStep(0));
                    }
                    else
                        StartTimelines(scene, entities, options.StartSeconds);
                    scene.UpdateAnimations(0);
                    scene.UpdateTransformConstraints(0);
                    if (asyncLoad)
                        scene.PumpLoad(LoadClock::now() + std::chrono::milliseconds(4));
                    else
                        scene.PumpLoad();
                    initialized = true;
                }
                if (!options.SceneCamera || !initialized)
                    path = MakeCameraPath(scene, resolution, Entities(scene));
                path.Apply(scene, view, 0, options.SceneCamera && initialized);
                if (initialized && !complex && !options.SceneCamera)
                    scene.UpdateVfxPreview(0, view.Scene.sceneCamera.Position);
                RH::PrepareVulkanHeadlessFrame(*device);
                view.Scene.PostProcess  = scene.GetPostProcessSettings();
                view.RenderTextureFrame = ++loadFrames;
                const auto result       = renderer->Render(world, view, target);
                const auto frameSeconds = recordStreaming(result.FrameStats, true);
                if (loadFrames == 1)
                    firstFrameSeconds = frameSeconds;
                state                   = scene.GetLoadState();
                for (const auto& [key, error] : result.MissingAssets.Items)
                    state.Assets.Items.insert_or_assign(key, error);
                if (state.HasFailures())
                    throw std::runtime_error("Benchmark scene load failed:" + state.Describe());
                const auto pending = state.PendingCount();
                const bool ready   = initialized && state.IsReady() && result.Complete;
                if (loadFrames == 1)
                {
                    firstFrameReady = ready;
                    if (complex && !firstFrameReady)
                        throw std::runtime_error("In-memory builtin:complex was incomplete on its first frame:" +
                                                 state.Describe());
                }
                const auto count = uint32_t(pending + (!result.Complete && !pending));
                loadingTotal     = (std::max)(loadingTotal, count);
                progress.Report(Phase::Loading, count, loadingTotal);
                const double elapsed = std::chrono::duration<double>(LoadClock::now() - loadStart).count();
                if (elapsed >= options.LoadTimeoutSeconds)
                    throw std::runtime_error("Benchmark scene load timed out:" +
                                             (state.IsReady() ? std::string(" waiting for complete render frames (") +
                                                                    std::to_string(consecutive) + " of 3 stable);" :
                                                                state.Describe()));
                consecutive = ready ? consecutive + 1 : 0;
                readyDraws  = result.Stats.DrawCalls;
                KANS_PROFILE_FRAME();
                if (consecutive == readyFrames)
                    break;
                if (!ready)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            view.Assets->SetAsyncMaterialPipelines(false);
            view.UpdatePrefabs = true;
            RH::FlushVulkanPipelineCache(*device);
            const double loadSeconds       = std::chrono::duration<double>(LoadClock::now() - loadStart).count();
            const size_t loadedAssets      = assets.GetResidentCount();
            uint32_t     firstWarmupDraws  = 0;
            double       firstTimelineTime = 0;
            constexpr size_t             PassCapacity = 512;
            FrameProfiling::FrameHistory history(options.Frames, PassCapacity, 256 * 1024);
            FrameStatistics              effective;
            std::array<uint64_t, MeshLodLimit> lodTriangles {};
            std::vector<FrameTiming>         frameTimings(options.Frames);
            std::map<uint64_t, CompileNames> compileNames;
            auto&                            profiler = target.GetFrameProfiler();
            profiler.SetCompletionCallback([&history](const CompletedGpuFrame& gpu) { history.AttachGpu(gpu); });
#ifndef KS_DIST
            struct Capture
            {
                ProfileCompileNames  Names;
                ProfileCompileNames* Previous = ProfileCompileCapture();
                ~Capture() { ProfileCompileCapture() = Previous; }
            } capture;
#endif

            const uint64_t end = uint64_t(options.Warmup) + options.Frames;
            TextureStreamingStats streaming;
            VideoPlayerStats      video;
            uint64_t              initialDrops = 0, framesUploaded = 0;
            for (uint64_t i = 0; i < end; ++i)
            {
                // Written between frames, outside the measured CPU time.
                if (i < options.Warmup)
                    progress.Report(Phase::Warmup, uint32_t(i), options.Warmup);
                else
                    progress.Report(Phase::Measuring, uint32_t(i - options.Warmup), options.Frames);
                KANS_PROFILE_SCOPE("Benchmark frame");
                const bool measured    = i >= options.Warmup;
                if (i == options.Warmup)
                    view.Assets->SetHeadlessTextureWarmup(false);
                const auto frame       = i + 1;
                const auto before      = device->GetFrameCounters();
                const auto submitsBefore = RH::GetVulkanQueueSubmits(*device);
                uint64_t   shaderStart = 0;
                KANS_FRAME_STAT(shaderStart = ProfileShaderCompiles();)
#ifndef KS_DIST
                capture.Names.Count = capture.Names.Omitted = 0;
                ProfileCompileCapture()                     = measured ? &capture.Names : capture.Previous;
#endif
                const auto   start = RenderClockMilliseconds();
                const double fenceWait   = RH::PrepareVulkanHeadlessFrame(*device);
                const auto   updateStart = RenderClockMilliseconds();
                const double step        = i == 0 ? 0 : FixedStepSeconds;
                const double time        = double(i) * FixedStepSeconds;
                if (complex)
                    complex->Advance(double(frame) * FixedStepSeconds);
                else if (playback)
                {
                    if (i == options.Warmup)
                        initialDrops = scene.GetVideoPlayerStats().DroppedFrames;
                    playback->MixAudio(step);
                    updatePlayback(TimeStep(step));
                    scene.UpdateMaterialParameterDrivers();
                }
                else
                {
                    scene.UpdatePrefabs();
                    scene.UpdateTimelines(step);
                    scene.UpdateAnimations(step);
                    scene.UpdateTransformConstraints(step);
                    scene.UpdateMaterialParameterDrivers();
                }
                const double phase =
                    measured ? double(i - options.Warmup) / double(options.Frames) : double(i) / double(options.Warmup);
                path.Apply(scene, view, phase, options.SceneCamera);
                if (!complex && !playback)
                    scene.UpdateVfxPreview(float(step), view.Scene.sceneCamera.Position);
                view.Scene.PostProcess  = scene.GetPostProcessSettings();
                view.Time               = float(time);
                view.RenderTextureFrame = loadFrames + frame;
                const auto update       = RenderClockMilliseconds() - updateStart;
                const auto result       = renderer->Render(world, view, target);
                const auto cpu          = RenderClockMilliseconds() - start;
                recordStreaming(result.FrameStats, !measured);
                streaming = result.FrameStats.TextureStreaming;
                if (i == 0)
                {
                    firstWarmupDraws = result.Stats.DrawCalls;
                    for (auto entity : Entities(scene))
                        if (entity.HasComponent<TimelinePlayerComponent>())
                        {
                            const auto& timeline = entity.GetComponent<TimelinePlayerComponent>();
                            if (timeline.Player && timeline.PlayOnStart)
                                firstTimelineTime = (std::max)(firstTimelineTime, timeline.Player->Time());
                        }
                }
#ifndef KS_DIST
                ProfileCompileCapture() = capture.Previous;
#endif
                if (measured)
                {
                    if (playback)
                    {
                        const auto sample   = scene.GetVideoPlayerStats();
                        video.ActivePlayers = (std::max)(video.ActivePlayers, sample.ActivePlayers);
                        video.DecodedFPS += sample.DecodedFPS;
                        video.DroppedFrames = (std::max)(video.DroppedFrames, sample.DroppedFrames);
                        video.UploadMilliseconds += sample.UploadMilliseconds;
                        framesUploaded += sample.UploadMilliseconds > 0;
                    }
                    if (!result.Complete)
                    {
                        SceneLoadState state;
                        state.Assets = result.MissingAssets;
                        throw std::runtime_error("Scene render incomplete during measurement:" + state.Describe());
                    }
                    if (result.FrameStats.Passes.size() > PassCapacity)
                        throw std::runtime_error(PassCapacityError(result.FrameStats.Passes, PassCapacity));
                    uint64_t shaderCompiles = 0;
                    KANS_FRAME_STAT(shaderCompiles = ProfileShaderCompiles() - shaderStart;)
                    (void)shaderStart;
                    history.Record(frame, &result.FrameStats);
                    for (size_t level = 0; level < lodTriangles.size(); ++level)
                        lodTriangles[level] += result.Stats.TrianglesByLod[level];
                    auto work                 = device->GetFrameCounters().Since(before);
                    work.FenceWaitNanoseconds = uint64_t(fenceWait * 1e6);
                    history.AttachApplication({frame, cpu, 1, shaderCompiles, work});
                    frameTimings[i - options.Warmup] = {
                        update, fenceWait, RH::GetVulkanQueueSubmits(*device) - submitsBefore};
#ifndef KS_DIST
                    if (capture.Names.Count || capture.Names.Omitted)
                    {
                        auto& names   = compileNames[frame];
                        names.Omitted = capture.Names.Omitted;
                        for (size_t entryIndex = 0; entryIndex < capture.Names.Count; ++entryIndex)
                        {
                            const auto& entry = capture.Names.Entries[entryIndex];
                            auto&       list  = entry.Pipeline ? names.Pipelines : names.Shaders;
                            list.emplace_back(entry.Name.data(), entry.Length);
                        }
                    }
#endif
                    if (i == options.Warmup)
                    {
                        effective.RenderSize       = result.FrameStats.RenderSize;
                        effective.EffectiveAA      = result.FrameStats.EffectiveAA;
                        effective.EffectiveSamples = result.FrameStats.EffectiveSamples;
                        effective.BloomMipCount    = result.FrameStats.BloomMipCount;
                    }
                }
                KANS_PROFILE_FRAME();
            }

            progress.Report(Phase::Measuring, options.Frames, options.Frames);
            // Drain only after measurement and attach the remaining samples without rendering tail frames.
            device->WaitIdle();
            profiler.Poll(target.GetFrameNumber() + 1);
            auto report = MakeReport(history,
                                     Machine(*device),
                                     Settings(options, path, view, scene, effective),
                                     frameTimings,
                                     compileNames,
                                     options.PassFrames);
            report["video"]["active_players"]  = video.ActivePlayers;
            report["video"]["decoded_fps"]     = video.DecodedFPS / options.Frames;
            report["video"]["dropped_frames"]  = video.DroppedFrames - (std::min)(initialDrops, video.DroppedFrames);
            report["video"]["upload_ms"]       = video.UploadMilliseconds;
            report["video"]["frames_uploaded"] = framesUploaded;
            for (auto triangles : lodTriangles)
                report["average_counters"]["mesh_triangles_by_lod"].push_back(double(triangles) / options.Frames);
            report["load"]["seconds"]                       = loadSeconds;
            report["load"]["frames"]                        = loadFrames;
            report["load"]["assets"]                        = loadedAssets;
            report["load"]["first_frame_ready"]             = firstFrameReady;
            report["load"]["ready_draws"]                   = readyDraws;
            report["load"]["warmup_start_draws"]            = firstWarmupDraws;
            report["load"]["warmup_start_timeline_seconds"] = firstTimelineTime;
            report["load"]["first_frame_seconds"]           = firstFrameSeconds;
            report["load"]["open_texture_upload_ms"]        = openUploadMilliseconds;
            report["load"]["last_texture_upload_seconds"]   = lastUploadSeconds;
            const auto memory                               = device->GetMemoryProfile();
            uint64_t   heapBudget = 0, allocationBytes = 0, usageBytes = 0;
            for (uint32_t i = 0; i < memory.HeapCount; ++i)
                if (memory.Heaps[i].DeviceLocal)
                {
                    heapBudget += memory.Heaps[i].BudgetBytes;
                    allocationBytes += memory.Heaps[i].AllocationBytes;
                    usageBytes += memory.Heaps[i].UsageBytes;
                }
            auto vram                      = report["vram"];
            vram["heap_budget_bytes"]      = heapBudget;
            vram["heap_used_bytes"]        = usageBytes;
            vram["product_textures_bytes"] = memory.ProductTextureBytes;
            vram["meshes_bytes"]           = memory.MeshBytes;
            vram["render_targets_bytes"]   = memory.RenderTargetBytes;
            const auto categorized         = memory.ProductTextureBytes + memory.MeshBytes + memory.RenderTargetBytes;
            vram["other_allocation_bytes"] = allocationBytes > categorized ? allocationBytes - categorized : 0;
            auto residency                 = report["streaming"];
            residency["budget_bytes"]      = streaming.BudgetBytes;
            residency["resident_bytes"]    = streaming.ResidentBytes;
            residency["pending_uploads"]   = streaming.PendingUploads;
            residency["texture_count"]     = streaming.TextureCount;
            residency["estimated_sampled_mips"] = streaming.EstimatedSampledMips;
            residency["total_mips"]             = streaming.TotalMips;
            return report;
        }

        YAML::Node BuildReferencedSources(Project& project, const std::vector<AssetID>& references)
        {
            std::set<SourceAssetID> pending;
            const auto              registry = project.GetRuntimeAssetRegistry();
            for (auto id : references)
            {
                const auto source = project.GetSourceAssetDatabase().FindByID(id.GetSourceID());
                const auto product = registry->Find(id, EditorAssetTarget);
                if (source.Exists && (!product || product->Metadata.Type == AssetType::Model ||
                                      product->Metadata.Type == AssetType::Prefab ||
                                      product->Metadata.Type == AssetType::StaticMesh))
                    pending.insert(id.GetSourceID());
            }
            AssetBuildOptions build;
            build.Target = EditorAssetTarget;
            YAML::Node published(YAML::NodeType::Map);
            for (const auto id : pending)
            {
                const auto start  = LoadClock::now();
                const auto result = Checked(project.BuildAsset(id, build));
                if (result.Root.Disposition == AssetBuildDisposition::Published)
                    published[project.GetSourceAssetDatabase().FindByID(id).Path.ToString()] =
                        std::chrono::duration<double, std::milli>(LoadClock::now() - start).count();
            }
            return published;
        }

    } // namespace

    std::string PassCapacityError(const std::vector<PassStatistics>& passes, size_t limit)
    {
        std::map<std::string, size_t> counts;
        for (const auto& pass : passes)
            ++counts[pass.Name];
        std::vector<std::pair<std::string, size_t>> ranking(counts.begin(), counts.end());
        const size_t top = (std::min)(size_t(10), ranking.size());
        std::partial_sort(ranking.begin(), ranking.begin() + top, ranking.end(), [](const auto& a, const auto& b) {
            return a.second == b.second ? a.first < b.first : a.second > b.second;
        });
        auto message = fmt::format("Benchmark exceeded frame history pass capacity ({} passes, limit {})", passes.size(), limit);
        for (size_t i = 0; i < top; ++i)
            message += fmt::format("\n{} x {}", ranking[i].second, ranking[i].first);
        return message;
    }

    YAML::Node RunComplex(const Options& options, const std::shared_ptr<RH::Device>& device)
    {
        auto assets                 = PrepareComplexAssets();
        const auto loadStart              = LoadClock::now();
        auto scene                  = BuildComplex(options.Complex);
        auto       report                 = Run(*scene.World, *assets, options, device, &scene, loadStart);
        auto settings               = report["settings"]["complex"];
        settings["instances"]       = options.Complex.Instances;
        settings["lights"]          = options.Complex.Lights;
        settings["shadowed_lights"] = options.Complex.ShadowedLights;
        settings["seed"]            = options.Complex.Seed;
        return report;
    }

    YAML::Node RunProjectScene(Project&                           project,
                               const fs::path&                    sceneFile,
                               const Options&                     options,
                               const std::shared_ptr<RH::Device>& device)
    {
        const auto                  loadStart = LoadClock::now();
        std::optional<AssetManager> assets;
        auto                        scene      = Checked(SceneSerializer::DeserializeChecked(sceneFile));
        const auto                  references = scene->GetReferencedAssets();
        const auto                  published  = BuildReferencedSources(project, references);
        AssetManagerSpecification spec;
        spec.Target = EditorAssetTarget;
        const bool asyncLoad = AsyncSceneOpenEnabled();
        if (asyncLoad)
            spec.WorkerCount = 4;
        assets.emplace(project.CreateAssetProvider(), project.GetRuntimeAssetRegistry(), spec);
        scene->GetRenderWorld().EnvironmentRoot = project.GetConfig().RootDirectory;
        auto       reportOptions                = options;
        const auto relative                     = sceneFile.lexically_relative(project.GetConfig().RootDirectory);
        reportOptions.Scene                     = (relative.empty() ? sceneFile : relative).generic_u8string();
        FileDigestCache digests;
        const auto      digest             = Checked(digests.Digest(sceneFile));
        struct ScriptLifetime
        {
            bool Owned = false;
            ~ScriptLifetime()
            {
                if (Owned)
                    ScriptEngine::ShutDown();
            }
        } scripts;
        if (options.SceneCamera)
        {
            const auto assembly = project.GetConfig().RootDirectory / "Scripts/bin/Debug/net10.0/GameScripts.dll";
            const auto entities = Entities(*scene);
            if (fs::is_regular_file(assembly) || std::any_of(entities.begin(), entities.end(), [](Entity entity) {
                    return entity.HasComponent<ScriptComponent>();
                }))
            {
                if (!ScriptEngine::IsInitialized())
                    scripts.Owned = ScriptEngine::Init();
                if (!ScriptEngine::IsInitialized() || !ScriptEngine::LoadAppAssembly(assembly))
                    throw std::runtime_error("Cannot load benchmark scripts " + assembly.string() + " " + ScriptEngine::GetLastError());
            }
        }
        auto report =
            Run(*scene, *assets, reportOptions, device, nullptr, loadStart, asyncLoad, &project.GetPluginHost());
        report["settings"]["scene_digest"] = JsonString(digest);
        report["load"]["source_build_ms"]  = published;
        return report;
    }

    YAML::Node
    RunScene(Scene& scene, AssetManager& assets, const Options& options, const std::shared_ptr<RH::Device>& device)
    {
        return Run(scene, assets, options, device, nullptr, LoadClock::now());
    }

    int Finish(const Options& options, YAML::Node report)
    {
        int code = 0;
        if (const auto load = report["load"]; load && load["seconds"])
            CORE_INFO("Scene loaded in {:.3f} s across {} loading frames ({} CPU assets, {} draws at warmup start)",
                      load["seconds"].as<double>(),
                      load["frames"].as<uint32_t>(),
                      load["assets"].as<size_t>(),
                      load["warmup_start_draws"].as<uint32_t>());
        if (!options.Baseline.empty())
        {
            const auto result = Compare(ReadReport(options.Baseline), report, options.ThresholdPercent);
            for (const auto& mismatch : result.Mismatches)
                CORE_WARN("BENCHMARK COMPARISON IS NOT LIKE FOR LIKE: {} differs", mismatch);
            CORE_INFO("{:<38} {:<15} {:>10} {:>10} {:>11} {:>10}  {}",
                      "Frame/pass",
                      "Mean metric",
                      "Baseline",
                      "Current",
                      "Delta ms",
                      "Delta %",
                      "Status");
            const auto format = [](std::optional<double> value) {
                return value ? fmt::format("{:+.3f}", *value) : std::string("-");
            };
            for (const auto& row : result.Rows)
                CORE_INFO("{:<38} {:<15} {:>10} {:>10} {:>11} {:>10}  {}",
                          row.Name,
                          row.Metric,
                          format(row.BaselineMs),
                          format(row.CurrentMs),
                          format(row.DeltaMs),
                          format(row.DeltaPercent),
                          row.Status);
            report["comparison"] = ComparisonJson(result, options.ThresholdPercent);
            code                 = result.ExitCode();
        }
        WriteReport(options.Output, report);
        const auto compiles = report["compiles"];
        if (compiles["shaders"].as<uint64_t>() || compiles["pipelines"].as<uint64_t>())
            CORE_WARN("Benchmark measured {} shader-stage and {} pipeline compiles",
                      compiles["shaders"].as<uint64_t>(),
                      compiles["pipelines"].as<uint64_t>());
        CORE_INFO("Benchmark report written to {}", options.Output.u8string());
        return code;
    }
} // namespace Kans::Benchmark
