#include <yaml-cpp/yaml.h>
#include <thread>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Scene/SceneQueries.h"
#include "Tools.h"
namespace Kans::CLI
{
    using Clock = std::chrono::steady_clock;
    using SceneQueries::Inspect;
    using SceneQueries::Render;
    using SceneQueries::Validate;
    Json HeadlessTools::Scenes(Tool tool, const Json& arguments, const std::string& snapshot, Json drafts)
    {
        auto queryStart = Clock::now();
        const auto file = m_Session.ResolveScene(fs::u8path(arguments.at("scene").get<std::string>()));
        std::vector<Json> requests;
        if (tool == Tool::RenderFrame)
        {
            Json base = arguments;
            base.erase("views");
            requests.push_back(base);
            if (arguments.contains("views"))
                for (const auto& item : arguments.at("views"))
                {
                    if (!item.is_object() || !item.contains("out") || item.contains("views") || item.contains("scene"))
                        throw std::invalid_argument("Each additional view requires out and inherits scene");
                    auto request = base;
                    request.update(item);
                    CheckArguments(Definition(tool), request);
                    requests.push_back(std::move(request));
                }
            SceneQueries::CheckPictureFiles(requests, file);
        }
        std::variant<Ref<Scene>, AssetError> loaded;
        auto running = arguments.value("snapshotOnly", false) ? m_Operations.RunningScene() : Ref<Scene>{};
        if (running)
            loaded = running;
        else if (!snapshot.empty())
            loaded = SceneSerializer::DeserializeNodeChecked(YAML::Load(snapshot));
        else if (arguments.at("scene") == "@open")
            loaded = m_Operations.Preview();
        else
            loaded = SceneSerializer::DeserializeChecked(file);
        if (const auto* error = std::get_if<AssetError>(&loaded))
            return Error(error->Code == AssetErrorCode::NotFound ? "scene_not_found" : "scene_load_failed",
                         error->Message,
                         file);
        auto& project = m_Session.GetProject();
        if (!running && tool != Tool::SceneInspect)
        {
            auto imported = LoadSceneSources(*std::get<Ref<Scene>>(loaded));
            if (tool == Tool::RenderFrame && imported.contains("error"))
            {
                imported["error"]["path"] = file.generic_u8string();
                return imported;
            }
        }
        AssetManagerSpecification spec;
        spec.Target   = EditorAssetTarget;
        auto registry = project.GetRuntimeAssetRegistry();
        if (!m_Assets)
            m_Assets = std::make_shared<AssetManager>(project.CreateAssetProvider(), registry, spec);
        else if (registry != m_Assets->GetRegistry())
        {
            auto changes = m_Assets->SetRegistry(registry);
            if (auto failure = std::get_if<AssetError>(&changes))
                return Error("asset_registry", failure->Message);
        }
        auto& assets = *m_Assets;
        auto  scene  = std::get<Ref<Scene>>(std::move(loaded));
        const auto& root = project.GetConfig().RootDirectory;
        scene->GetRenderWorld().EnvironmentRoot = root;
        scene->GetRenderWorld().EnvironmentPath =
            KansFileSystem::GetResoucesFolder() / "Environment/sea_of_clouds_2k.hdr";
        const auto map = scene->GetEnvironmentSettings().Map;
        if (tool == Tool::RenderFrame && !map.empty() && !fs::is_regular_file(root / map))
            return Error("missing_asset", "Environment.Map does not exist. Choose a project-relative map or clear it.",
                         root / map);
        if (!running)
        {
            scene->SetPrefabAssetManager(&assets);
            scene->GetRenderWorld().Settings.Piplinestate.EnableGridShader = false;
        }
        if (tool == Tool::SceneInspect)
        {
            scene->BeginLoad({}, false);
            const auto deadline = Clock::now() + std::chrono::seconds(30);
            while (Clock::now() < deadline)
            {
                scene->PumpLoad();
                const auto state = scene->GetLoadState();
                if (state.Prefabs.empty() || state.HasFailures())
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return Inspect(*scene, arguments, file);
        }
        auto started = Clock::now();
        const auto& device = m_Session.Device();
        auto ready = Clock::now();
        if (!m_Renderer)
            m_Renderer = Renderer::Acquire(device);
        if (!m_RenderCache)
            m_RenderCache = m_Renderer->AcquireAssetCache(assets);
        auto acquired = Clock::now();
        if (tool == Tool::SceneValidate)
            return Validate(*scene, assets, file, root, device, m_ImportFailures, project.GetPluginHost());
        if (!m_ImportFailures.empty())
            for (auto asset : scene->GetReferencedAssets())
                if (const auto failure = m_ImportFailures.find(asset.GetSourceID()); failure != m_ImportFailures.end())
                {
                    auto result              = Error("import_failed", failure->second, file);
                    result["error"]["asset"] = asset.ToString();
                    return result;
                }
        auto sourcePath = [&](SourceAssetID id) {
            return project.GetSourceAssetDatabase().FindByID(id).Path.ToString();
        };
        if (!running && arguments.at("scene") == "@open" && snapshot.empty())
            drafts = SceneQueries::TimelineDrafts(*scene, [&](SourceAssetID id) -> const AssetDocument* {
                auto path = project.GetSourceAssetDatabase().FindByID(id).Path;
                if (!path.IsValid())
                    return nullptr;
                return m_Operations.AssetEdits.Find(m_Session.Imports().ResolveSourcePath(path));
            });
        if (!arguments.contains("views"))
        {
            SceneQueries::ApplyTimelineDrafts(*scene, drafts);
            auto result = Render(*scene, assets, arguments, device, false, sourcePath, &project.GetPluginHost());
            if (arguments.value("snapshotOnly", false))
            {
                using Millis = std::chrono::duration<double, std::milli>;
                result["timing_ms"] = {{"scene_and_assets", Millis(started - queryStart).count()},
                                       {"device", Millis(ready - started).count()},
                                       {"renderer", Millis(acquired - ready).count()},
                                       {"draw_and_save", Millis(Clock::now() - acquired).count()}};
            }
            return result;
        }
        auto initial = scene->Capture();
        Json answer;
        for (auto& request : requests)
        {
            if (!answer.is_null())
                scene->Restore(initial);
            SceneQueries::ApplyTimelineDrafts(*scene, drafts);
            auto result = Render(*scene, assets, request, device, false, sourcePath, &project.GetPluginHost());
            if (result.contains("error"))
                return result;
            if (answer.is_null())
                answer = result;
            else
                answer["views"].push_back(result);
        }
        return answer;
    }
} // namespace Kans::CLI
