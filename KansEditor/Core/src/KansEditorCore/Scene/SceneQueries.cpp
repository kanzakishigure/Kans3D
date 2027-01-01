#include "SceneQueries.h"
#include "Kans3D/Plugin/PluginModule.h"
#include "Kans3D/Renderer/Preview/UIPreviewRenderer.h"
#include "Kans3D/Scene/Serialization/SceneAssetReferences.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "Kans3D/UI/StringTable.h"
#include "Kans3D/UI/UIInstance.h"
#include "KansEditorCore/Assets/AssetFields.h"
#include "KansEditorCore/Assets/SourceEditing.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include "KansEditorCore/UI/StyleExample.h"

#include <stb_image.h>
#include <cmath>
#include <fstream>
#include <regex>
#include <thread>
#include <glm/gtc/matrix_transform.hpp>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Core/FileSystem/ToolPicture.h"
#include "Kans3D/RHI/Vulkan/VulkanDevice.h"
#include "Kans3D/Renderer/Preview/MaterialPreviewRenderer.h"
#include "Kans3D/Renderer/RayTracing/RayTracingScene.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Renderer/View/ViewTarget.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Agent/HeadlessPlayback.h"
#include "KansEditorCore/Viewport/ImageMeasurements.h"

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../../../../Kans3D/vendor/GLFW/deps/stb_image_write.h"

namespace Kans::SceneQueries
{
    namespace RH = RenderHardware;
    static Json Error(std::string code, std::string message, const fs::path& path = {})
    {
        Json error = {{"code", std::move(code)}, {"message", std::move(message)}};
        if (!path.empty())
            error["path"] = path.generic_u8string();
        return {{"error", std::move(error)}};
    }
    using Clock           = std::chrono::steady_clock;
    constexpr double Step = 1.0 / 60.0;

    std::vector<Entity> Entities(Scene& scene)
    {
        auto entities = scene.GetRootEntities();
        for (size_t i = 0; i < entities.size(); ++i)
        {
            const auto children = scene.GetChildren(entities[i]);
            entities.insert(entities.end(), children.begin(), children.end());
        }
        return entities;
    }

    Json TimelineDrafts(Scene& scene, const std::function<const AssetDocument*(SourceAssetID)>& lookup)
    {
        std::vector<AssetID> roots;
        for (auto entity : Entities(scene))
            if (entity.HasComponent<TimelinePlayerComponent>())
                roots.push_back(entity.GetComponent<TimelinePlayerComponent>().Timeline);
        Json drafts = Json::object();
        TimelineDraftTree(scene.GetAssetManager(), std::move(roots), [&](AssetID id) -> Ref<const TimelineAsset> {
            if (auto* doc = lookup(id.GetSourceID()); doc && doc->Dirty())
            {
                drafts[id.ToString()] = doc->Current;
                return CreateRef<TimelineAsset>(DecodeTimelineNode(YAML::Load(doc->Current)));
            }
            return {};
        });
        return drafts;
    }

    void ApplyTimelineDrafts(Scene& scene, const Json& drafts)
    {
        if (drafts.empty())
            return;
        std::map<AssetID, Ref<const TimelineAsset>> sources;
        for (const auto& [key, text] : drafts.items())
            sources[AssetID::FromString(key)] =
                CreateRef<TimelineAsset>(DecodeTimelineNode(YAML::Load(text.get<std::string>())));
        for (auto entity : Entities(scene))
            if (entity.HasComponent<TimelinePlayerComponent>())
            {
                auto& player = entity.GetComponent<TimelinePlayerComponent>();
                if (auto it = sources.find(player.Timeline); it != sources.end())
                    player.Source = it->second;
                if (player.PlayOnStart && scene.PrepareTimeline(entity))
                    for (const auto& [id, source] : sources)
                        player.Player->Timelines[id] = source;
            }
    }

    std::string EntityID(Entity entity) { return std::to_string(static_cast<uint64_t>(entity.GetUUID())); }

    Json ToJson(const YAML::Node& node, const std::string& field) { return SceneOperations::ToJson(node, field); }

    Json Inspect(Scene& scene, const Json& arguments, const fs::path& file)
    {
        const auto                     document = SceneSerializer::SerializeNode(scene, true);
        std::map<uint64_t, YAML::Node> components;
        for (const auto& node : document["Entities"])
            components.emplace(node["Entity"].as<uint64_t>(), node);
        const auto emit = [&](const auto& visit, Entity entity, unsigned depth) -> Json {
            const auto& node   = components.at(entity.GetUUID());
            auto        fields = Json::object();
            for (const auto& entry : node)
            {
                const auto key = entry.first.Scalar();
                if (key != "Entity" && key != "Parent")
                    fields[key] = ToJson(entry.second, key);
            }
            auto children = Json::array();
            if (depth)
                for (const auto child : scene.GetChildren(entity))
                    children.push_back(visit(visit, child, depth - 1));
            return {{"entity", EntityID(entity)},
                    {"tag", node["TagComponent"]["Tag"].Scalar()},
                    {"components", std::move(fields)},
                    {"children", std::move(children)}};
        };
        auto selected = scene.GetRootEntities();
        if (arguments.contains("entity"))
        {
            const auto entity = scene.GetEntityByUUID(std::stoull(arguments["entity"].get<std::string>()));
            if (!entity)
            {
                auto error               = Error("entity_not_found", "Scene has no entity with this UUID", file);
                error["error"]["entity"] = arguments["entity"];
                return error;
            }
            selected = {entity};
        }
        else if (arguments.contains("tag"))
        {
            selected.clear();
            for (const auto entity : Entities(scene))
                if (arguments["tag"] == components.at(entity.GetUUID())["TagComponent"]["Tag"].Scalar())
                    selected.push_back(entity);
            if (selected.empty())
                return Error("entity_not_found", "Scene has no entity with this tag", file);
        }
        auto tree = Json::array();
        for (const auto entity : selected)
            tree.push_back(emit(emit, entity, arguments.value("depth", 65535u)));
        return {{"scene", file.generic_u8string()}, {"entities", std::move(tree)}};
    }

    void AddIssue(Json&              issues,
                  const char*        code,
                  std::string        message,
                  const fs::path&    file,
                  const std::string& entity,
                  const std::string& field,
                  AssetID            asset = {})
    {
        auto item = Error(code, std::move(message), file).at("error");
        if (!entity.empty())
            item["entity"] = entity;
        if (asset.IsValid())
            item["asset"] = asset.ToString();
        item["component_path"] = field;
        if (std::find(issues.begin(), issues.end(), item) == issues.end())
            issues.push_back(std::move(item));
    }

    Json Validate(Scene&                                      scene,
                  AssetManager&                               assets,
                  const fs::path&                             file,
                  const fs::path&                             root,
                  const std::shared_ptr<RH::Device>&          device,
                  const std::map<SourceAssetID, std::string>& importFailures,
                  const PluginHost&                           plugins)
    {
        auto       issues   = Json::array();
        const auto deadline = Clock::now() + std::chrono::seconds(120);
        scene.BeginLoad(device);
        auto           renderer = Renderer::Acquire(device);
        auto           cache    = renderer->AcquireAssetCache(assets);
        ViewTarget     target(device, 1);
        plugins.InstallRenderFeatures(target.GetDefaultFeatures());
        SceneLoadState state;
        RenderResult   result;
        const auto     pending = [](const AssetLoadRequests& requests) {
            return std::any_of(
                requests.Items.begin(), requests.Items.end(), [](const auto& request) { return !request.second; });
        };
        const auto failed = [](const AssetLoadRequests& requests) {
            return std::any_of(requests.Items.begin(), requests.Items.end(), [](const auto& request) {
                return request.second.has_value();
            });
        };
        // Pump all requests even if a reference has failed, to retain independent diagnostics.
        do
        {
            scene.PumpLoad();
            auto view     = MakeRuntimeView(scene, {64, 64}).value_or(RenderView {});
            view.Viewport = {64, 64};
            view.Assets   = cache;
            RH::PrepareVulkanHeadlessFrame(*device);
            try
            {
                result = renderer->Render(scene.GetRenderWorld(), view, target);
            }
            catch (const std::exception& error)
            {
                AddIssue(issues, "pipeline_failed", error.what(), file, {}, "Render");
                break;
            }
            state = scene.GetLoadState();
            if (state.Prefabs.empty() && !pending(state.Assets) && !pending(result.MissingAssets) &&
                (state.HasFailures() || failed(result.MissingAssets) || (!state.PendingVfx && result.Complete)))
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (Clock::now() < deadline);
        device->WaitIdle();

        const auto        document = SceneSerializer::SerializeNode(scene, true, false, true);
        const auto        registry = assets.GetRegistry();
        std::set<AssetID> attributed;
        const auto        assetIssue = [&](AssetID id, const std::string& entity, const std::string& field) {
            std::set<AssetID> visited;
            const auto        check = [&](const auto& self, AssetID asset, const std::string& path) -> void {
                if (!visited.insert(asset).second || IsBuiltinAsset(asset))
                    return;
                attributed.insert(asset);
                const auto error   = importFailures.find(asset.GetSourceID());
                const auto product = registry->Find(asset, EditorAssetTarget);
                if (error != importFailures.end())
                    AddIssue(issues, "import_failed", error->second, file, entity, path, asset);
                else if (!product)
                    AddIssue(issues, "missing_asset", "Asset has no published product", file, entity, path, asset);
                for (const auto* requests : {&state.Assets, &result.MissingAssets})
                    for (const auto& [request, failure] : requests->Items)
                        if (request.first == asset && failure)
                            AddIssue(issues, "asset_load_failed", failure->Message, file, entity, path, asset);
                if (product)
                    for (const auto dependency : product->Metadata.Dependencies)
                        self(self, dependency, path + ".dependencies[" + dependency.ToString() + "]");
            };
            check(check, id, field);
        };
        VisitSceneReferences(document, [&](const SceneReference& ref) { assetIssue(ref.ID, ref.Owner(), ref.Field); });
        const auto visit = [&](const auto&        self,
                               const YAML::Node&  node,
                               const std::string& entity,
                               const std::string& component,
                               const std::string& field,
                               const std::string& key,
                               bool               binding) -> void {
            if (!node)
                return;
            if (node.IsMap())
            {
                for (const auto& entry : node)
                {
                    const auto child = entry.first.Scalar();
                    self(self,
                         entry.second,
                         entity,
                         component,
                         field + "." + child,
                         child,
                         component == "TimelinePlayerComponent" && key == "Bindings");
                }
            }
            else if (node.IsSequence())
                for (size_t index = 0; index < node.size(); ++index)
                    self(self, node[index], entity, component, field + "[" + std::to_string(index) + "]", key, binding);
            else if (node.IsScalar())
            {
                if (binding || SceneOperations::EntityReference(field))
                {
                    const auto id = node.as<uint64_t>(0);
                    if (id && !scene.GetEntityByUUID(id))
                        AddIssue(issues,
                                 "dangling_entity",
                                 "Entity " + std::to_string(id) + " does not exist",
                                 file,
                                 entity,
                                 field);
                }
            }
        };
        for (const auto& node : document["Entities"])
        {
            const auto entity = node["Entity"].Scalar();
            for (const auto& entry : node)
            {
                const auto key = entry.first.Scalar();
                if (key != "Entity")
                    visit(visit, entry.second, entity, key, key, key, false);
            }
        }
        for (const auto* key : {"Environment", "PostProcess", "MaterialParameterCollections"})
            visit(visit, document[key], {}, key, key, key, false);
        const auto map = scene.GetEnvironmentSettings().Map;
        if (!map.empty() && !fs::is_regular_file(root / map))
            AddIssue(issues, "missing_asset", "Environment map does not exist", file, {}, "Environment.Map");
        for (const auto& [entity, asset] : state.Prefabs)
            AddIssue(issues,
                     "prefab_unresolved",
                     "Prefab did not expand",
                     file,
                     std::to_string(uint64_t(entity)),
                     "PrefabInstanceComponent.Prefab",
                     asset);
        for (const auto* requests : {&state.Assets, &result.MissingAssets})
            for (const auto& [request, failure] : requests->Items)
                if (failure && !attributed.count(request.first))
                    AddIssue(issues, "asset_load_failed", failure->Message, file, {}, "Render", request.first);
        if (state.VfxError)
            AddIssue(issues, "pipeline_failed", state.VfxError->Message, file, {}, "ParticleSystemComponent");
        if (!result.Complete && issues.empty())
            AddIssue(issues, "pipeline_failed", "Scene render did not complete", file, {}, "Render");
        auto answer      = issues.empty() ? Json::object() : Error("scene_invalid", "Scene validation failed", file);
        answer["scene"]  = file.generic_u8string();
        answer["valid"]  = issues.empty();
        answer["issues"] = std::move(issues);
        return answer;
    }

    void CheckPictureFiles(const std::vector<Json>& requests, const fs::path& scene)
    {
        std::vector<fs::path> inputs, outputs;
        if (!scene.empty())
            inputs.push_back(scene);
        for (const auto& request : requests)
        {
            auto file = fs::absolute(fs::u8path(request.at("out").get<std::string>())).lexically_normal();
            outputs.push_back(file);
            if (request.contains("reference"))
            {
                inputs.push_back(fs::u8path(request.at("reference").get<std::string>()));
                file += ".diff.png";
                outputs.push_back(file);
            }
        }
        for (const auto& file : outputs)
        {
            CheckPngOutput(file, inputs);
            inputs.push_back(file);
        }
    }

    Json WritePng(RH::Device&                    device,
                  const RH::Handle<RH::Texture>& texture,
                  glm::uvec2                     size,
                  const fs::path&                file,
                  const Json&                    arguments)
    {
        const size_t stride = size_t(size.x) * 4;
        const auto   bytes  = stride * size.y;
        auto         buffer = device.CreateBuffer({bytes, RH::BufferUsage::CopyDestination, RH::MemoryUsage::Readback});
        auto         commands = device.CreateCommandList();
        commands->CopyTextureToBuffer(texture, {}, buffer);
        device.Submit(commands);
        device.WaitIdle();
        auto pixels = buffer->Read(0, bytes);
        if (device.GetCoordinateConventions().Origin == RH::FramebufferOrigin::LowerLeft)
            for (uint32_t y = 0; y < size.y / 2; ++y)
                std::swap_ranges(pixels.begin() + y * stride,
                                 pixels.begin() + (y + 1) * stride,
                                 pixels.begin() + (size.y - 1 - y) * stride);
        auto save = [&](const fs::path& destination, const void* data) {
            SavePngOutput(destination, stbi_write_png_to_func, int(size.x), int(size.y), 4, data, int(stride));
        };
        Json stats;
        auto rgba = reinterpret_cast<const uint8_t*>(pixels.data());
        if (arguments.contains("reference"))
        {
            std::ifstream        input(fs::u8path(arguments.at("reference").get<std::string>()), std::ios::binary);
            std::vector<uint8_t> encoded {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
            int                  w = 0, h = 0, channels = 0;
            if (encoded.empty() || !stbi_info_from_memory(encoded.data(), int(encoded.size()), &w, &h, &channels) ||
                w != int(size.x) || h != int(size.y))
                throw std::invalid_argument("reference must match render dimensions");
            std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> ref(
                stbi_load_from_memory(encoded.data(), int(encoded.size()), &w, &h, &channels, 4), stbi_image_free);
            if (!ref)
                throw std::invalid_argument("Cannot decode reference");
            std::vector<uint8_t> diff;
            stats       = MeasureFrame(rgba, bytes / 4, ref.get(), &diff);
            auto output = file;
            output += ".diff.png";
            save(output, diff.data());
            stats["difference"] = output.generic_u8string();
        }
        else if (arguments.value("measure", false))
            stats = MeasureFrame(rgba, bytes / 4);
        save(file, rgba);
        return stats;
    }

    Json MaterialPicture(const std::shared_ptr<Renderer>&         renderer,
                         const std::shared_ptr<RenderAssetCache>& cache,
                         const MaterialData&                      material,
                         const ShaderData*                        shader,
                         const Json&                              args)
    {
        MaterialPreviewOptions options;
        const auto             shape = args.value("shape", "sphere");
        if (shape == "cube")
            options.Shape = MaterialPreviewShape::Cube;
        else if (shape == "plane")
            options.Shape = MaterialPreviewShape::Plane;
        else if (shape != "sphere")
            throw std::invalid_argument("Choose sphere, cube or plane");
        const auto size = args.value("size", "256x256");
        if (!std::regex_match(size, std::regex("[1-9][0-9]{0,3}x[1-9][0-9]{0,3}")) || std::stoul(size) > 8192 ||
            std::stoul(size.substr(size.find('x') + 1)) > 8192)
            throw std::invalid_argument("Choose a preview size from 1x1 to 8192x8192");
        options.Size    = {std::stoul(size), std::stoul(size.substr(size.find('x') + 1))};
        const auto file = fs::absolute(fs::u8path(args.value("out", "material.png")));
        CheckPictureFiles({{{"out", file.generic_u8string()}}});
        MaterialPreviewRenderer preview(renderer, cache);
        auto                    image = preview.RenderImage(material, shader, options);
        if (!image.Target || !image.Complete)
            throw std::runtime_error("Material preview incomplete. Check the shader and texture imports");
        WritePng(*renderer->GetDevice(), preview.GetViewTarget().GetColors().at(0), options.Size, file, Json::object());
        return {{"path", file.generic_u8string()}, {"shape", shape}, {"size", size}};
    }

    RenderView CaptureView(Scene& scene, glm::uvec2 size)
    {
        RenderView view;
        ApplyProjectSpotShadows(view);
        view.Viewport          = size;
        view.Scene.PostProcess = scene.GetPostProcessSettings();
        return view;
    }

    Json Render(Scene&                             scene,
                AssetManager&                      assets,
                const Json&                        arguments,
                const std::shared_ptr<RH::Device>& device,
                bool                               windowDevice,
                const SourcePath&                  sourcePath,
                const PluginHost*                  plugins)
    {
        CheckPictureFiles({arguments});
        const auto       dimensions = arguments["size"].get<std::string>();
        const glm::uvec2 size {unsigned(std::stoul(dimensions)),
                               unsigned(std::stoul(dimensions.substr(dimensions.find('x') + 1)))};
        const double     time    = arguments.at("time").get<double>();
        const double     start   = std::clamp(time - arguments.value("settle", 2.0), 0.0, time);
        const auto       frames  = arguments.value("frames", 8u);
        const auto       preset  = arguments.value("quality", std::string("high"));
        const auto       quality = preset == "low"    ? ScalabilityTier::Low :
                                   preset == "medium" ? ScalabilityTier::Medium :
                                   preset == "epic"   ? ScalabilityTier::Epic :
                                                        ScalabilityTier::High;
        const bool live = arguments.value("snapshotOnly", false);
        std::optional<HeadlessPlayback> playback;
        if (!live)
        {
            scene.OnViewportResize(size.x, size.y);
            playback.emplace(scene);
        }
        if (start > 0 && playback)
        {
            const auto steps = static_cast<uint64_t>(start / Step);
            for (uint64_t step = 0; playback && step < steps; ++step)
                playback->UpdateAnimations(Step);
            playback->UpdateAnimations(start - double(steps) * Step);
            playback->Seek(start);
        }
        const auto steps = static_cast<uint64_t>((time - start) / Step);
        for (uint64_t step = 0; playback && step < steps; ++step)
            playback->Update(Step);
        const double tail = time - start - double(steps) * Step;
        if (playback)
            playback->Update(tail);
        if (!live)
        {
            scene.UpdateMaterialParameterDrivers();
            if (const auto error = scene.WaitForVideoFrames(Clock::now() + std::chrono::seconds(30)))
                return Error("video_failed", error->Message);
        }
        auto camera = arguments.contains("camera") ?
                          scene.GetEntityByUUID(std::stoull(arguments.at("camera").get<std::string>())) :
                          scene.GetCameraEntity();
        if (!live && !camera && arguments.contains("view"))
        {
            camera = scene.CreateEntity("Free view");
            camera.AddComponent<CameraComponent>();
        }
        if (!camera || !camera.HasComponent<CameraComponent>())
        {
            auto error = Error("camera_not_found", "No primary camera. Set CameraComponent.Primary on an active camera.");
            if (arguments.contains("camera"))
                error["error"]["entity"] = arguments.at("camera");
            return error;
        }
        const auto transform = scene.GetWorldTransform(camera);
        auto       renderer  = Renderer::Acquire(device);
        auto       view                   = CaptureView(scene, size);
        view.Quality                      = quality;
        view.Time                         = arguments.value("snapshotTime", float(time));
        view.FrameTimeDelta               = TimeStep(Step);
        auto projection = camera.GetComponent<CameraComponent>().SceneCamera;
        if (live)
        {
            view.FrameTimeDelta = TimeStep(0);
            view.UpdatePrefabs = false;
            if (!camera.GetComponent<CameraComponent>().FixedAspectRatio)
                projection.SetViewportSize(size.x, size.y);
        }
        view.Scene.sceneCamera.camera = projection;
        view.GameCameras                    = !arguments.contains("camera") && !arguments.contains("view");
        if (!arguments.contains("view"))
        {
            view.Picture          = scene.GetPicture();
            view.ConstrainPicture = camera.GetComponent<CameraComponent>().FixedAspectRatio;
        }
        view.Scene.sceneCamera.SourceEntity = camera.GetUUID();
        const auto& cameraSettings          = camera.GetComponent<CameraComponent>();
        if (!view.GameCameras && !arguments.contains("view") && cameraSettings.Clear != CameraClear::Sky)
        {
            view.DrawEnvironment = false;
            view.ClearColour = cameraSettings.Clear == CameraClear::Colour ? cameraSettings.ClearColour : glm::vec4(0);
        }
        view.Scene.sceneCamera.Position   = glm::vec3(transform[3]);
        view.Scene.sceneCamera.viewMatrix = glm::inverse(transform);
        if (arguments.contains("view"))
        {
            auto triple = [&](const char* key) {
                auto v = arguments.at("view").at(key).get<std::array<float, 3>>();
                return glm::vec3(v[0], v[1], v[2]);
            };
            auto eye = triple("position"), targetPoint = triple("target");
            if (!(glm::distance(eye, targetPoint) > 1e-6f))
                throw std::invalid_argument("view requires distinct position and target");
            auto up = std::abs(glm::normalize(eye - targetPoint).y) > .999f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
            view.Scene.sceneCamera.Position   = eye;
            view.Scene.sceneCamera.viewMatrix = glm::lookAt(eye, targetPoint, up);
        }
        if (live)
        {
            // Layout at capture resolution must not move the game's hit targets.
            auto& world = scene.GetRenderWorld();
            world.Synchronize(false);
            view.ExtractWorldUI = false;
            view.Fade           = scene.TimelineFade();
            view.UIs            = world.CollectUIs(view.Scene.sceneCamera, world.ResolveVisibility(view));
            for (auto& ui : view.UIs)
                if (ui.Instance)
                    ui.Instance = ui.Instance->CreatePreviewSnapshot();
            view.ReadOnlyParticles = windowDevice;
        }
        view.Assets   = renderer->AcquireAssetCache(assets);
        auto makeTarget = [&] {
            auto target = std::make_unique<ViewTarget>(device, 1);
            if (plugins)
            {
                view.Features = &target->GetDefaultFeatures();
                plugins->InstallRenderFeatures(*view.Features);
            }
            return target;
        };
        auto   target = makeTarget();
        double upload = 0;
        // The renderer's asset cache is new here, so fonts, UI and pipelines may still be loading
        // on the first frames. An incomplete frame starts over on a fresh target, so the image
        // never holds history from frames drawn while loading and stays the same between runs;
        // only a failed asset or the deadline is an error.
        std::optional<Clock::time_point> deadline;
        for (unsigned frame = 0; frame < frames;)
        {
            if (!windowDevice)
                RH::PrepareVulkanHeadlessFrame(*device);
            view.RenderTextureFrame = frame + 1;
            const auto rendered     = renderer->Render(scene.GetRenderWorld(), view, *target);
            upload += scene.GetVideoPlayerStats().UploadMilliseconds;
            if (rendered.Complete)
            {
                ++frame;
                continue;
            }
            const bool failed = std::any_of(rendered.MissingAssets.Items.begin(),
                                            rendered.MissingAssets.Items.end(),
                                            [](const auto& request) { return request.second.has_value(); });
            if (failed || (deadline && Clock::now() >= *deadline))
            {
                SceneLoadState state;
                state.Assets      = rendered.MissingAssets;
                const auto detail = state.Describe();
                return Error("render_incomplete",
                             "Scene render incomplete:" +
                                 (detail.empty() ? std::string(" assets were still loading after 30 s") : detail));
            }
            device->WaitIdle();
            // The first submission can still be preparing the sky after Render returns.
            // Start the single asset retry budget once that submission has finished.
            if (!deadline)
                deadline = Clock::now() + std::chrono::seconds(30);
            target = makeTarget();
            frame  = 0;
            upload = 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        auto warnings = Json::array();
        // GI and reflections can use the ray scene even without shadow statistics.
        if (const auto& rays = scene.GetRenderWorld().RayTracing)
        {
            std::set<AssetID> reported;
            for (const auto& hit : rays->MaterialHits())
            {
                const auto& program = hit.Program;
                if (!program || (program->HasSurface && program->RayTracingWarning.empty()) ||
                    !reported.insert(hit.Material).second)
                    continue;
                auto       name     = hit.Material.ToString();
                auto       file     = program->DebugName;
                const auto material = assets.Request<MaterialDataAsset>(hit.Material);
                if (material.IsReady())
                {
                    const auto& data = material.Asset->GetData();
                    if (!data.Name.empty())
                        name = data.Name;
                    if (sourcePath)
                    {
                        auto path = sourcePath(data.Shader.GetSourceID());
                        if (path.empty())
                            path = sourcePath(hit.Material.GetSourceID());
                        if (!path.empty())
                            file = path;
                    }
                }
                const auto reason = program->RayTracingWarning.empty() ? "Shader has no ray tracing surface" :
                                                                         program->RayTracingWarning;
                if (arguments.value("strictRayMaterials", false))
                    return Error("ray_material", file + " (" + name + "): " + reason);
                warnings.push_back(
                    {{"file", file}, {"material", name}, {"id", hit.Material.ToString()}, {"message", reason}});
            }
        }
        auto videos = Json::array(), timelines = Json::array();
        for (const auto entity : Entities(scene))
        {
            if (entity.HasComponent<VideoPlayerComponent>())
                if (const auto presented = scene.GetVideoFrameTime(entity))
                    videos.push_back({{"entity", EntityID(entity)},
                                      {"seconds", *presented},
                                      {"texture", entity.GetComponent<VideoPlayerComponent>().Target.ToString()}});
            if (entity.HasComponent<TimelinePlayerComponent>())
                if (const auto& timeline = entity.GetComponent<TimelinePlayerComponent>().Player)
                    timelines.push_back({{"entity", EntityID(entity)}, {"seconds", timeline->Time()}});
        }
        const auto file     = fs::absolute(fs::u8path(arguments["out"].get<std::string>())).lexically_normal();
        auto*      capture  = arguments.value("picture", false) ? target->PictureTarget() : nullptr;
        auto       stats    = WritePng(*device,
                                       (capture ? capture->GetColors() : target->GetColors()).at(0),
                                       capture ? capture->GetSize() : size,
                                       file,
                                       arguments);
        const auto position = view.Scene.sceneCamera.Position;
        Json       answer   = {{"path", file.generic_u8string()},
                               {"time", arguments.value("snapshotTime", time)},
                               {"camera", EntityID(camera)},
                               {"frames", target->GetFrameNumber()},
                               {"camera_position", {position.x, position.y, position.z}},
                               {"width", capture ? capture->GetSize().x : size.x},
                               {"height", capture ? capture->GetSize().y : size.y},
                               {"timelines", std::move(timelines)},
                               {"video_frames", std::move(videos)},
                               {"video_upload_ms", upload}};
        if (!warnings.empty())
            answer["warnings"] = std::move(warnings);
        if (!stats.is_null())
            answer["measurements"] = stats;
        return answer;
    }
} // namespace Kans::SceneQueries

namespace Kans::SourceEditing
{
    namespace
    {
        void InspectLayout(const std::vector<UIRuntimeWidget>& nodes, glm::vec2 size, float scale, J& result)
        {
            auto report =
                [&](const char* key, const char* total, const std::string& path, const std::string* other = nullptr) {
                    auto& count = result.at(total).get_ref<J::number_unsigned_t&>();
                    if (++count <= 50)
                        result.at(key).push_back(other ? J::array({path, *other}) : J(path));
                };
            std::vector<const UIRuntimeWidget*> visible;
            for (const auto& node : nodes)
            {
                if (!node.Visible)
                    continue;
                const auto box = node.Bounds;
                if (box.x < -.01f || box.y < -.01f || box.z > size.x + .01f || box.w > size.y + .01f)
                    report("outside", "outsideTotal", node.Path);
                if (node.Data.Type == UIWidgetType::Text || node.Data.Type == UIWidgetType::InputField)
                {
                    auto bounds  = node.Text.Bounds;
                    auto request = node.TextRequest(node.Size, scale);
                    if (request.Overflow == TextOverflow::Ellipsis)
                    {
                        request.Overflow = TextOverflow::Overflow;
                        request.Font     = node.Font;
                        bounds           = Layout(request).Bounds;
                    }
                    if (bounds.x < -.01f || bounds.y < -.01f || bounds.z > node.Size.x + .01f ||
                        bounds.w > node.Size.y + .01f)
                        report("overflow", "overflowTotal", node.Path);
                }
                visible.push_back(&node);
                InspectLayout(node.Children, size, scale, result);
            }
            // Compare siblings, excluding intentional containment of a label in its control.
            std::sort(
                visible.begin(), visible.end(), [](const auto* a, const auto* b) { return a->Bounds.y < b->Bounds.y; });
            for (size_t i = 0; i < visible.size(); ++i)
            {
                const auto& a = *visible[i];
                for (size_t j = i + 1; j < visible.size() && visible[j]->Bounds.y < a.Bounds.w; ++j)
                {
                    const auto& b      = *visible[j];
                    const auto  left   = std::max({a.Bounds.x, b.Bounds.x, a.Clip.x, b.Clip.x});
                    const auto  top    = std::max({a.Bounds.y, b.Bounds.y, a.Clip.y, b.Clip.y});
                    const auto  right  = std::min({a.Bounds.z, b.Bounds.z, a.Clip.z, b.Clip.z});
                    const auto  bottom = std::min({a.Bounds.w, b.Bounds.w, a.Clip.w, b.Clip.w});
                    if (right - left > .01f && bottom - top > .01f)
                        report("overlaps", "overlapsTotal", a.Path, &b.Path);
                }
            }
        }
    } // namespace

    void PreviewUI(const Access& access, const std::string& op, const J& args, const J& model, J& result)
    {
        using AssetFields::Check;
        Check(op == "capture", "Use capture for a UI preview");
        const bool style = access.File.extension() == ".kuistyle";
        const auto size  = args.value("size", style ? "160x68" : "1920x1080");
        Check(std::regex_match(size, std::regex("[1-9][0-9]{0,3}x[1-9][0-9]{0,3}")) && std::stoul(size) <= 4096 &&
                  std::stoul(size.substr(size.find('x') + 1)) <= 4096,
              "Choose a UI preview size from 1x1 to 4096x4096");
        UIPreviewOptions options;
        options.Size = {std::stoul(size), std::stoul(size.substr(size.find('x') + 1))};
        auto file    = std::filesystem::absolute(std::filesystem::u8path(args.value("out", "ui.png")));
        SceneQueries::CheckPictureFiles({{{"out", file.generic_u8string()}}}, access.File);
        auto* assets = access.Tools.Assets ? access.Tools.Assets() : nullptr;
        Check(assets && access.Tools.PreviewDevice, "Open the project before capturing UI");
        const auto                            text = model.dump();
        std::shared_ptr<UIInstance>           screen;
        std::map<AssetID, Ref<const UIAsset>> nested;
        auto                                  resolve = [&](AssetID id) {
            auto& item = nested[id];
            if (!item)
                item = Checked(assets->Load<UIAsset>(id));
            return item;
        };
        if (style)
        {
            auto type = UIWidgetType::Button;
            if (model.contains("WidgetTypes") && !model.at("WidgetTypes").empty())
                for (int i = 0; i <= int(UIWidgetType::Tabs); ++i)
                    if (model.at("WidgetTypes").front() == UITypeName(UIWidgetType(i)))
                        type = UIWidgetType(i);
            screen             = StyleExample(type, YAML::Load(text));
            options.LayoutSize = glm::uvec2(160, 68);
        }
        else
        {
            auto data = Checked(ParseUISource(reinterpret_cast<const std::byte*>(text.data()), text.size()));
            screen    = std::make_shared<UIInstance>(CreateRef<UIAsset>(data), resolve);
            screen->SetStyles([assets](AssetID id) { return Checked(assets->Load<UIStyle>(id)); });
            for (const auto& [id, type] : UIDependencies(data, [&](AssetID id) { return &resolve(id)->GetData(); }))
                if (type == AssetType::StringTable)
                    Checked(assets->Load<StringTableAsset>(id));
        }
        screen->SetTableAssets(assets);
        const auto locale = args.value("locale", "");
        if (!locale.empty())
            screen->SetPreviewLocale(locale);
        Checked(screen->Refresh());
        if (args.contains("state") || args.contains("widget"))
        {
            static const std::map<std::string, UIVisualState> states {{"Normal", UIVisualState::Normal},
                                                                      {"Hovered", UIVisualState::Hover},
                                                                      {"Pressed", UIVisualState::Pressed},
                                                                      {"Selected", UIVisualState::Selected},
                                                                      {"Disabled", UIVisualState::Disabled}};
            const auto                                        state  = args.value("state", "Normal");
            const auto                                        widget = args.value("widget", style ? "Example" : "");
            Check(screen->Find(widget) && states.count(state),
                  "Choose a widget path and Normal, Hovered, Pressed, Selected or Disabled");
            options.StateOverride = UIStateOverride {widget, states.at(state)};
        }
        auto         animation = args.value("animation", screen->Data()->OnOpen);
        const double seconds   = args.value("seconds", 0.);
        Check(std::isfinite(seconds) && seconds >= 0 && seconds <= 3600,
              "Choose a UI animation time from 0 to 3600 seconds");
        options.Time = float(seconds);
        if (!animation.empty() && (args.contains("animation") || args.contains("seconds")))
        {
            Check(screen->PlayAnimation(animation), "Unknown animation " + animation);
            screen->AdvanceAnimations(seconds);
        }
        auto              renderer = Renderer::Acquire(access.Tools.PreviewDevice());
        auto              cache    = renderer->AcquireAssetCache(*assets);
        UIPreviewRenderer preview(renderer, cache);
        auto              image = preview.Render(screen, options);
        if (!image.Complete)
        {
            FontSystem::Default().Rasterize(SIZE_MAX);
            image = preview.Render(screen, options);
        }
        Check(image.Complete && image.Texture && preview.Snapshot(),
              "UI preview incomplete. Check fonts and referenced assets");
        result = {{"path", file.generic_u8string()},
                  {"size", size},
                  {"locale", locale},
                  {"outsideTotal", 0u},
                  {"overflowTotal", 0u},
                  {"overlapsTotal", 0u},
                  {"outside", J::array()},
                  {"overlaps", J::array()},
                  {"overflow", J::array()}};
        InspectLayout(preview.Snapshot()->Widgets(),
                      glm::vec2(options.LayoutSize.value_or(image.Size)),
                      preview.Snapshot()->PixelScale(),
                      result);
        SceneQueries::WritePng(*renderer->GetDevice(), image.Texture, image.Size, file, J::object());
    }
} // namespace Kans::SourceEditing
