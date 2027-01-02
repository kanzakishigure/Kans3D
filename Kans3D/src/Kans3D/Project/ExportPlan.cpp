#include "kspch.h"
#include "ExportPlan.h"
#include <algorithm>
#include <deque>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Importer/Texture/TextureSource.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Product/ModelProduct.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Asset/SourceAssetMetaSerializer.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Scene/Prefab/AuthoredPrefab.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Scene/Serialization/SceneAssetReferences.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"
#include "Kans3D/Text/ScopedFontSystem.h"
#include "../../../vendor/json/single_include/nlohmann/json.hpp"
#include "ExportCache.h"
#include "Kans3D/Plugin/PluginBinary.h"
#include "ScriptPublish.h"

namespace Kans
{
    SceneRequirements
    ResolveSceneRequirements(Scene& scene, AssetManager& assets, const std::function<void(Entity)>& resolved)
    {
        SceneRequirements result;
        auto              visit = [&](auto&& self, Entity entity, bool prepare) -> void {
            if (prepare && entity.HasComponent<PrefabInstanceComponent>())
            {
                auto id = entity.GetComponent<PrefabInstanceComponent>().Prefab;
                if (id.IsValid())
                    if (auto error = PreparePrefab(assets, id))
                        throw std::runtime_error(error->Message);
            }
            if (!prepare && entity.HasComponent<PrefabInstanceComponent>())
            {
                const auto& instance = entity.GetComponent<PrefabInstanceComponent>();
                if (!instance.Expanded || instance.Missing)
                    throw std::runtime_error("Cannot expand prefab " + instance.Prefab.ToString());
            }
            if (!prepare)
            {
                if (entity.HasComponent<PrefabOwnedComponent>() || entity.HasComponent<PrefabInstanceComponent>())
                {
                    // Preserve the effective component rows, including added components and nested overrides.
                    auto row = SceneSerializer::SerializeRow(entity);
                    row.remove("PrefabInstanceComponent");
                    if (!result.Expanded)
                        result.Expanded = std::make_shared<YAML::Node>();
                    (*result.Expanded)["Entities"].push_back(row);
                }
                result.Probes |= entity.HasComponent<ReflectionProbeComponent>();
                result.Scripts |= entity.HasComponent<ScriptComponent>();
                if (entity.HasComponent<MeshComponent>())
                    result.Post |= !entity.GetComponent<MeshComponent>().Deformation.Stack.empty();
                if (entity.HasComponent<CameraComponent>())
                {
                    const auto& camera = entity.GetComponent<CameraComponent>();
                    result.Cameras.insert(camera.SceneCamera.GetAntiAliasing());
                    result.CameraCoverage |= camera.Clear != CameraClear::Sky;
                    if (camera.Output.IsValid() && !camera.FullQuality)
                        result.Cameras.insert(AntiAliasing::None);
                }
                auto add = [&](const ShadowSettings& source) {
                    auto settings = source.Validated();
                    if (settings.Enabled)
                        result.Biases.emplace(settings.ConstantBias, settings.SlopeBias);
                    result.RayShadows |= settings.Enabled && settings.Method == ShadowMethod::RayTraced;
                };
                if (entity.HasComponent<DirLightComponent>())
                    add(entity.GetComponent<DirLightComponent>().Shadows);
                if (entity.HasComponent<SpotLightComponent>())
                    add(entity.GetComponent<SpotLightComponent>().Shadows);
                if (entity.HasComponent<PointLightComponent>())
                    add(entity.GetComponent<PointLightComponent>().Shadows);
                if (entity.HasComponent<AreaLightComponent>())
                    add(entity.GetComponent<AreaLightComponent>().Shadows);
            }
            if (!prepare && (entity.HasComponent<ScriptComponent>() || entity.HasComponent<AudioSourceComponent>()) &&
                (entity.HasComponent<PrefabOwnedComponent>() || entity.HasComponent<PrefabInstanceComponent>()))
            {
                if (resolved)
                    resolved(entity);
            }
            for (Entity child : scene.GetChildren(entity))
                self(self, child, prepare);
        };
        for (Entity root : scene.GetRootEntities())
            visit(visit, root, true);
        scene.UpdatePrefabs(assets);
        const auto state = scene.GetLoadState();
        if (state.HasFailures())
            throw std::runtime_error(state.Describe());
        for (Entity root : scene.GetRootEntities())
            visit(visit, root, false);
        return result;
    }
    namespace
    {
        namespace fs = std::filesystem;
        using Path   = fs::path;

        template<class T>
        T Checked(std::variant<T, AssetError> value)
        {
            if (auto error = std::get_if<AssetError>(&value))
                throw std::runtime_error(error->Message);
            return std::get<T>(std::move(value));
        }

        bool Inside(const Path& path, const Path& root)
        {
            const auto relative = path.lexically_relative(root);
            return !relative.empty() && *relative.begin() != "..";
        }

        struct Collector
        {
            Project&                                             Game;
            Path                                                 Root, Resources, Fonts;
            ExportCache&                                         Cache = ExportCache::For(Game);
            ExportPlan                                           Plan;
            std::map<Path, PublishedDigest>                      Inputs;
            std::map<Path, SourceAssetID>                        Sources;
            std::map<SourceAssetID, std::string>                 Build, Whole;
            std::map<AssetID, std::string>                       Reasons;
            std::map<std::pair<AssetID, AssetType>, std::string> Expected;
            std::deque<AssetID>                                  Pending;
            std::set<AssetID>                                    Shared;
            std::map<AssetID, std::set<AssetID>>                 Dependencies;
            std::set<Path>                                       Files;
            std::set<SourceAssetID>                              Built;
            std::string                                          Text;

            void Track(const Path& file)
            {
                if (Cancel && Cancel())
                    throw std::runtime_error("Export plan cancelled");
                if (Inputs.count(file))
                    return;
                Checked(Cache.Digests.Digest(file));
                Inputs.emplace(file, Cache.Digests.Describe(file));
            }

            PluginDocumentVisitor                    PluginDocument;
            SceneReferenceMode                       Mode = SceneReferenceMode::Export;
            std::deque<std::pair<Path, std::string>> LinkedScenes;
            void Verify()
            {
                auto& cache = Cache.Digests;
                for (const auto& [file, before] : Inputs)
                {
                    if (Cancel && Cancel())
                    {
                        Plan.Errors.push_back("Export plan cancelled");
                        return;
                    }
                    if (auto source = Sources.find(file); source != Sources.end() && Built.count(source->second))
                        Attempt(file.u8string(), [&, &file = file] {
                            const auto current = Game.GetSourceAssetDatabase().FindByID(source->second);
                            auto       sidecar = file;
                            sidecar += ".kmeta";
                            const auto disk = Checked(SourceAssetMetaSerializer::Load(sidecar, current.Path));
                            if (disk.sourceAssetID != current.sourceAssetID ||
                                disk.Import.Importer != current.Import.Importer ||
                                disk.Import.Settings != current.Import.Settings ||
                                (!Game.IsReadOnly(current.Path) && disk.LocalIDs != current.LocalIDs))
                                throw std::runtime_error("Settings changed during export");
                        });
                    const auto digest = cache.Digest(file);
                    if (const auto error = std::get_if<AssetError>(&digest))
                        Plan.Errors.push_back(file.u8string() + " changed during export: " + error->Message);
                    else if (std::get<std::string>(digest) != before.Digest ||
                             !cache.Describe(file).SameVersion(before))
                        Plan.Errors.push_back(file.u8string() + " changed during export");
                }
            }

            std::map<std::string, ExportTarget> Origins;

            void Error(const std::string& reason, const std::string& description)
            {
                auto message = reason + ": " + description;
                if (auto it = Origins.find(reason); it != Origins.end())
                    Plan.Targets.emplace(message, it->second);
                Plan.Errors.push_back(std::move(message));
            }

            template<class F>
            void Attempt(const std::string& reason, F action)
            {
                try
                {
                    action();
                }
                catch (const std::exception& error)
                {
                    Error(reason, error.what());
                }
            }

            void Include(AssetID id, const std::string& reason, AssetType type = AssetType::None,
                         AssetID parent = {}, const Path& scene = {})
            {
                if (id.IsRuntime())
                    return;
                if (type != AssetType::None && id.IsValid())
                    Expected.emplace(std::make_pair(id, type), reason);
                if (!id.IsValid())
                    return;
                // Keep every edge, including references to products reached by another level first.
                if (parent.IsValid())
                    Dependencies[parent].insert(id);
                else if (!scene.empty())
                    Plan.SceneProducts[scene].insert(id);
                else
                    Shared.insert(id);
                if (!Reasons.emplace(id, reason).second)
                    return;
                if (IsBuiltinAsset(id))
                {
                    Plan.Entries.push_back({"Builtin", id.ToString(), reason, 0, id});
                    return;
                }
                if (!Origins.count(reason))
                {
                    const auto source = Game.GetSourceAssetDatabase().FindByID(id.GetSourceID());
                    if (source.Exists)
                        Origins[reason] = {Game.ResolveSourcePath(source.Path)};
                }
                Build.emplace(id.GetSourceID(), reason);
                Pending.push_back(id);
            }

            void File(const Path& file, const std::string& kind, const std::string& path, const std::string& reason)
            {
                Track(file);
                if (!Inputs.at(file).Size)
                    throw std::runtime_error(path + " is empty");
                Plan.Entries.push_back({kind, path, reason, Inputs.at(file).Size, {}, file, Inputs.at(file).Digest});
            }

            void Sky(const Path& file, const std::string& path, const std::string& reason)
            {
                if (!Files.insert(file).second)
                    return;
                File(file, "Environment", path, reason);
                const auto& digest = Inputs.at(file).Digest;
                if (Cache.Skies[file] == digest)
                    return;
                TextureImportSettings settings;
                settings.FlipY        = true;
                settings.GenerateMips = false;
                if (Checked(ParseTextureSource(file, settings)).Format != TexturePixelFormat::RGBA32Float)
                    throw std::runtime_error(path + " must be a floating-point HDR image");
                Cache.Skies[file] = digest;
            }

            bool                  RequireCamera = false;
            Path                  CameraScene;
            ExportDispatch        Dispatch;
            std::function<bool()> Cancel;
            void                  References(const YAML::Node&  document,
                                             const std::string& reason,
                                             bool               decode        = false,
                                             bool               requireCamera = false)
            {
                auto inspect = [&] {
                    Visit(document, reason);
                    if (decode)
                    {
                        auto scene = Checked(SceneSerializer::DeserializeNodeChecked(document));
                        if (requireCamera && CameraScene.empty() && !scene->GetCameraEntity())
                            throw std::runtime_error("Choose a camera in the start scene");
                    }
                };
                if (Dispatch)
                    Dispatch(inspect);
                else
                    inspect();
            }

            void Visit(const YAML::Node& document, const std::string& reason)
            {
                const auto summary = VisitSceneReferences(
                    document,
                    [&](const SceneReference& ref) {
                        if (PluginDocument)
                        {
                            if (ref.ID.IsValid() && !ref.ID.IsRuntime())
                                Build.emplace(ref.ID.GetSourceID(), reason);
                            return;
                        }
                        const auto location = reason + " > " + ref.Name + " " + ref.Owner() + " " + ref.Field;
                        Origins[location] = {Origins.at(reason).File, ref.Owner()};
                        const auto& file = Origins.at(reason).File;
                        if (file.extension() == ".prefab")
                            Include(ref.ID, location, ref.Type, AssetID(Sources.at(file), 1));
                        else
                            Include(ref.ID, location, ref.Type, {}, file);
                    },
                    Mode);
                if (PluginDocument)
                    PluginDocument(Origins.at(reason).File, summary.PluginComponents);
                Plan.UsesHrtf |= summary.UsesHrtf;
                Plan.HasAudioGenerator |= summary.HasAudioGenerator;
                for (const auto& name : summary.Scenes)
                {
                    const auto relative = fs::u8path(name);
                    const auto file     = (Root / relative).lexically_normal();
                    if (!relative.has_root_path() && fs::is_regular_file(file) &&
                        Inside(fs::weakly_canonical(file), fs::canonical(Root)))
                        LinkedScenes.emplace_back(file, reason);
                }
                Plan.Warnings.insert(Plan.Warnings.end(), summary.Warnings.begin(), summary.Warnings.end());
                for (size_t n = 0; n < summary.Errors.size(); ++n)
                {
                    auto message = reason + " > " + summary.Errors[n];
                    const auto& owner = summary.ErrorOwners[n];
                    if (auto it = Plan.Targets.find(message); it != Plan.Targets.end() && it->second.Entity != owner)
                        message += " (" + owner + ")";
                    Plan.Targets[message] = {Origins.at(reason).File, owner};
                    Plan.Errors.push_back(std::move(message));
                }
                if (Text.empty() && summary.HasText)
                    Text = reason + " > TextComponent";
                if (summary.StoredScriptsOnly)
                    Plan.Warnings.push_back(
                        "Only saved script fields were checked. Load the project scripts to check defaults.");
            }

            // Check the effective slots too. A row patch can change a script field
            // without carrying its class name or the rest of the inherited values.
            std::set<Path> CheckedInstances;
            void           CheckInstances()
            {
                if (!Plan.Errors.empty() || (Mode == SceneReferenceMode::Export && CameraScene.empty()))
                    return;
                Scope<AssetManager> assets;
                // Resolved fields may append built-in products to Entries.
                const auto count = Plan.Entries.size();
                for (size_t index = 0; index < count; ++index)
                {
                    const auto item = Plan.Entries[index];
                    if (item.Kind != "Scene" || (Mode == SceneReferenceMode::Export && item.Input != CameraScene) ||
                        !CheckedInstances.insert(item.Input).second)
                        continue;
                    const auto document = Document(item.Input);
                    bool       placed   = false;
                    for (const YAML::Node row : (*document)["Entities"])
                        if (row["PrefabInstanceComponent"])
                            placed = true;
                    if (!placed)
                        continue;
                    Origins[item.Path] = {item.Input};
                    Attempt(item.Path, [&] {
                        if (!assets)
                        {
                            AssetManagerSpecification spec;
                            spec.Target = "vulkan12";
                            assets      = CreateScope<AssetManager>(
                                Checked(LooseFileAssetProvider::Open(Game.GetProductDirectory())), Plan.Registry, spec);
                        }
                        auto scene = Checked(SceneSerializer::DeserializeNodeChecked(*document));
                        Plan.Instances[item.Input] = ResolveSceneRequirements(*scene, *assets, [&](Entity entity) {
                            auto row = SceneSerializer::SerializeRow(entity);
                            row.remove("PrefabInstanceComponent");
                            YAML::Node resolved;
                            resolved["Entities"].push_back(row);
                            Visit(resolved, item.Path);
                        });
                        if (item.Input == CameraScene && !scene->GetCameraEntity())
                            throw std::runtime_error("Choose a camera in the start scene");
                    });
                }
            }

            void FollowScenes()
            {
                while (!LinkedScenes.empty())
                {
                    auto next = std::move(LinkedScenes.front());
                    LinkedScenes.pop_front();
                    SceneFile(next.first, next.second);
                }
            }

            Ref<const YAML::Node> Document(const Path& file)
            {
                const auto& digest = Inputs.at(file).Digest;
                auto&       entry  = Cache.Documents[file];
                if (entry.first != digest)
                    entry = {digest, Checked(SceneSerializer::ReadChecked(file))};
                return entry.second;
            }

            void SceneFile(const Path& file, const std::string& from)
            {
                if (!Files.insert(file).second)
                    return;
                const auto path   = file.lexically_relative(Root).generic_u8string();
                const auto reason = from + " > " + path;
                Origins[reason] = {file};
                Attempt(reason, [&] {
                    if (PluginDocument)
                        return Visit(*Checked(SceneSerializer::ReadChecked(file)), reason);
                    File(file, "Scene", path, from);
                    Plan.SceneProducts.try_emplace(file);
                    auto document = Document(file);
                    const bool start    = RequireCamera && from == "Start scene";
                    if (start)
                        for (const YAML::Node row : (*document)["Entities"])
                            if (row["PrefabInstanceComponent"])
                                CameraScene = file;
                    References(*document, reason, true, start);
                    const YAML::Node environment = (*document)["Environment"];
                    if (!environment)
                    {
                        const Path sky = "Environment/sea_of_clouds_2k.hdr";
                        Sky(Resources / sky, "Engine/" + sky.generic_string(), reason + " > Default sky");
                    }
                    else if (environment["Map"])
                    {
                        const auto map = fs::u8path(environment["Map"].as<std::string>());
                        if (map.empty())
                            return;
                        if (map.has_root_path() || !Inside(fs::weakly_canonical(Root / map), fs::canonical(Root)))
                            throw std::runtime_error("Environment.Map is outside the project");
                        Sky((Root / map).lexically_normal(), map.generic_u8string(), reason + " > Environment.Map");
                    }
                });
            }

            void Source(const Path& path, const std::string& reason)
            {
                Origins[reason] = {path};
                auto found = Sources.find(path);
                if (found == Sources.end())
                    throw std::runtime_error("Missing source " + path.u8string());
                Build.emplace(found->second, reason);
                Whole.emplace(found->second, reason);
            }

            void Roots(const ProjectFile& settings, const ImporterRegistry* importers)
            {
                for (const auto& source : Game.GetSourceAssetDatabase().GetAllSources())
                    if (source.Exists)
                        Sources.emplace(Game.ResolveSourcePath(source.Path).lexically_normal(), source.sourceAssetID);
                if (settings.StartupScene.empty())
                    Plan.Errors.push_back("Choose a start scene");
                else
                {
                    const auto start = (Root / settings.StartupScene).lexically_normal();
                    if (!Inside(fs::weakly_canonical(start), fs::canonical(Root)))
                        Plan.Errors.push_back("Start scene outside the project: " +
                                              settings.StartupScene.generic_u8string());
                    else
                        SceneFile(start, "Start scene");
                }
                if (!PluginDocument)
                {
                    Include(settings.AudioBusLayout, "Project > Audio bus layout", AssetType::AudioBusLayout);
                    Include(settings.AudioHRTF, "Project > HRTF", AssetType::AudioHRTF);
                    for (const auto& [name, id] : settings.UIStyles)
                        Include(id, "Project > Default style > " + name, AssetType::UIStyle);
                }
                for (const auto& row : settings.AlwaysInclude)
                {
                    const auto reason = "Always include > " + row.Value;
                    Attempt(reason, [&] {
                        if (row.Kind == "Asset")
                        {
                            auto id = AssetID::FromString(row.Value);
                            if (PluginDocument && id.IsValid())
                                Build.emplace(id.GetSourceID(), reason);
                            else
                                Include(id, reason);
                            return;
                        }
                        const auto path = (Root / fs::u8path(row.Value)).lexically_normal();
                        if (!Inside(fs::weakly_canonical(path), fs::canonical(Root)))
                            throw std::runtime_error("Outside the project");
                        Origins[reason] = {path};
                        if (row.Kind == "Scene")
                            return SceneFile(path, "Always include");
                        if (row.Kind == "Source")
                            return Source(path, reason);
                        if (!fs::is_directory(path))
                            throw std::runtime_error("Missing folder");
                        std::set<Path> scenes;
                        for (const auto& item : fs::recursive_directory_iterator(path))
                            if (item.is_regular_file() && !item.is_symlink() && item.path().extension() == ".kans")
                                scenes.insert(item.path());
                        for (const auto& scene : scenes)
                            SceneFile(scene, reason);
                        for (const auto& [file, id] : Sources)
                            if (Inside(file, path) && file.extension() != ".kans" &&
                                (PluginDocument ? file.extension() == ".prefab" :
                                    std::holds_alternative<RegisteredImporter>(importers->Resolve(
                                        file, Game.GetSourceAssetDatabase().FindByID(id).Import.Importer))))
                                Source(file, reason + " > " + file.lexically_relative(Root).generic_u8string());
                        if (PluginDocument)
                            return;
                        for (const auto& [name, error] : Game.GetScanFailures())
                            if (Inside(Game.GetConfig().AssetDirectory / fs::u8path(name), path))
                            {
                                const auto location = reason + " > " + name;
                                Origins[location] = {Game.GetConfig().AssetDirectory / fs::u8path(name)};
                                Error(location, error.Message);
                            }
                    });
                }
            }

            // Runtime mesh views use the old part ID, but storage belongs to the grouped mesh.
            bool MeshView(AssetID id, const std::string& reason, const std::string& target)
            {
                if (!Expected.count({id, AssetType::StaticMesh}) || !Built.count(id.GetSourceID()))
                    return false;
                const auto build = Game.GetProductStore().FindBuild(id.GetSourceID(), target);
                if (!build)
                    return false;
                for (const auto& product : build->Products)
                {
                    if (product.Metadata.Type != AssetType::Model)
                        continue;
                    auto& [digest, parts] = Cache.MeshParts[product.Metadata.assetID];
                    if (digest != product.Location.ContentDigest)
                    {
                        const auto bytes = Checked(ReadRegisteredProduct(Game.GetProductDirectory(), product));
                        const auto model = Checked(DecodeModelProduct(bytes.data(), bytes.size()));
                        parts.clear();
                        for (const auto& section : model.SectionIdentities)
                            if (section.OldMesh != section.Mesh)
                                parts.emplace(section.OldMesh, section.Mesh);
                        digest = product.Location.ContentDigest;
                    }
                    if (auto part = parts.find(id); part != parts.end())
                    {
                        Include(product.Metadata.assetID, reason + " > Model for mesh part", AssetType::None, id);
                        Include(part->second, reason + " > Mesh for part", AssetType::StaticMesh, id);
                        return true;
                    }
                }
                return false;
            }

            void Products(const ImporterRegistry& importers, AssetBuildOptions options)
            {
                options.TrackInput = [&](const Path& file) {
                    if (Inputs.count(file))
                        return;
                    Track(file);
                    if (file.extension() == ".prefab")
                    {
                        const auto source = Sources.at(file);
                        const auto name   = Game.GetSourceAssetDatabase().FindByID(source).Path.ToString();
                        const auto from   = Build.find(source);
                        const auto reason = from == Build.end() ? name : from->second + " > " + name;
                        Origins[reason] = {file};
                        References(*Document(file), reason);
                    }
                };
                std::set<SourceAssetID> done;
                auto                    buildReached = [&] {
                    for (;;)
                    {
                        if (options.CancelRequested && options.CancelRequested())
                            throw std::runtime_error("Export plan cancelled");
                        FollowScenes();
                        std::vector<SourceAssetID> selected;
                        for (const auto& [source, reason] : Build)
                            if (done.insert(source).second)
                                selected.push_back(source);
                        if (selected.empty())
                        {
                            Plan.Registry = Game.GetRuntimeAssetRegistry();
                            // Decoding, expanding and destroying scenes can all invoke plugin code.
                            if (Dispatch && (Mode != SceneReferenceMode::Export || !CameraScene.empty()) && Plan.Errors.empty())
                                Dispatch([&] { CheckInstances(); });
                            else
                                CheckInstances();
                            if (LinkedScenes.empty() && std::all_of(Build.begin(), Build.end(), [&](const auto& row) {
                                    return done.count(row.first);
                                }))
                                break;
                            continue;
                        }
                        Project::BuildReport report;
                        auto                 results = Game.BuildAssets(selected, options, importers, &report);
                        for (size_t i = 0; i < results.size(); ++i)
                            if (auto error = std::get_if<AssetError>(&results[i]))
                                Error(Build.at(selected[i]), error->Message);
                        for (const auto& result : report.Built)
                        {
                            done.insert(result.Source);
                            Built.insert(result.Source);
                            Plan.Warnings.insert(Plan.Warnings.end(), result.Warnings.begin(), result.Warnings.end());
                        }
                    }
                    Plan.Registry = Game.GetRuntimeAssetRegistry();
                };
                // Build atlas mappings before following sprite edges. Only reached pages enter the package.
                for (const auto& [file, source] : Sources)
                    if (file.extension() == ".katlas")
                        Build.emplace(source, "Sprite atlas " + file.filename().u8string());
                buildReached();
                for (const auto& [source, reason] : Whole)
                    if (Built.count(source))
                        if (const auto build = Game.GetProductStore().FindBuild(source, options.Target))
                            for (const auto& product : build->Products)
                                if (product.Metadata.Type == AssetType::Sprite &&
                                    product.Location.RelativeFile.GetPath().extension() == ".kframe" &&
                                    product.Metadata.Dependencies.size() >= 2)
                                    Include(product.Metadata.Dependencies.back(), reason);
                                else
                                    Include(product.Metadata.assetID, reason);
                while (!Pending.empty())
                {
                    if (options.CancelRequested && options.CancelRequested())
                        throw std::runtime_error("Export plan cancelled");
                    const auto id = Pending.front();
                    Pending.pop_front();
                    const auto& reason = Reasons.at(id);
                    // A plugin can publish a runtime edge that was not a build input.
                    if (!done.count(id.GetSourceID()))
                        buildReached();
                    const auto record = Plan.Registry->Find(id, options.Target);
                    if (!record || !Built.count(id.GetSourceID()))
                    {
                        Attempt(reason, [&] {
                            if (!MeshView(id, reason, options.Target))
                                Error(reason, "Missing asset " + id.ToString());
                        });
                        continue;
                    }
                    auto       source = Game.GetSourceAssetDatabase().FindByID(id.GetSourceID());
                    auto       path   = source.Path.ToString();
                    const auto type   = record->Metadata.Type;
                    Plan.Entries.push_back({AssetTypeName(type), path, reason, record->Location.ByteSize, id});
                    if (Text.empty() && (type == AssetType::UI || type == AssetType::Font))
                        Text = reason + " > " + path;
                    Origins[reason + " > " + path] = {Game.ResolveSourcePath(source.Path)};
                    for (auto dependency : record->Metadata.Dependencies)
                        Include(dependency,
                                reason + " > " + path,
                                type == AssetType::Sprite ? AssetType::Texture : AssetType::None, id);
                    Attempt(reason + " > " + path,
                            [&] { Checked(Cache.Digests.VerifyProduct(Game.GetProductDirectory(), *record)); });
                }
                for (auto& [file, products] : Plan.SceneProducts)
                {
                    products.insert(Shared.begin(), Shared.end());
                    std::vector<AssetID> work(products.begin(), products.end());
                    while (!work.empty())
                    {
                        auto found = Dependencies.find(work.back());
                        work.pop_back();
                        if (found != Dependencies.end())
                            for (auto id : found->second)
                                if (products.insert(id).second)
                                    work.push_back(id);
                    }
                }
                for (const auto& [key, reason] : Expected)
                {
                    const auto record = Plan.Registry->Find(key.first, options.Target);
                    if (!record && !IsBuiltinAsset(key.first))
                        continue;
                    const auto actual = record ? record->Metadata.Type :
                                        key.first == SixWaySmokeMaterialID() || GetSpriteMaterialAsset(key.first) ?
                                                 AssetType::Material :
                                                 AssetType::Shader;
                    if (actual == key.second || (key.second == AssetType::Model && actual == AssetType::Prefab))
                        continue;
                    Error(reason,
                          std::string("Expected ") + AssetTypeName(key.second) + ", found " + AssetTypeName(actual) +
                              " " + key.first.ToString());
                }
            }
        };
    } // namespace

    void VisitPluginDocuments(Project& project, const ProjectFile& settings,
                              const PluginDocumentVisitor& visit)
    {
        ExportCache scratch;
        Collector collector {project, project.GetConfig().RootDirectory, {}, {}, scratch};
        collector.Mode = SceneReferenceMode::PluginCheck;
        collector.PluginDocument = visit;
        collector.Roots(settings, nullptr);
        std::map<SourceAssetID, Path> prefabs;
        for (const auto& [path, id] : collector.Sources)
            if (path.extension() == ".prefab")
                prefabs.emplace(id, path);
        // A prefab can reference another prefab or link to a scene through a saved script field.
        do
        {
            collector.FollowScenes();
            auto reached = std::move(collector.Build);
            collector.Build.clear();
            for (const auto& [id, reason] : reached)
                if (auto found = prefabs.find(id); found != prefabs.end())
                    collector.SceneFile(found->second, reason);
        } while (!collector.LinkedScenes.empty() || !collector.Build.empty());
    }

    ExportPlan PlanExport(Project&                                               project,
                          const std::filesystem::path&                           projectFile,
                          const std::filesystem::path&                           resources,
                          const std::filesystem::path&                           fonts,
                          const std::function<void(const AssetSourceProgress&)>& progress,
                          const std::function<bool()>&                           cancel,
                          const ExportDispatch&                                  dispatch,
                          const PublishedScripts*                                scripts,
                          const std::filesystem::path&                           startup,
                          std::function<void()>*                                 recheck)
    {
        ScopedFontSystem sceneFonts(fonts);
        Collector        collector {project, project.GetConfig().RootDirectory, resources, fonts};
        auto&            cache   = collector.Cache;
        const auto       initial = cache.Digests.BytesRead();
        collector.RequireCamera  = !startup.empty();
        collector.Dispatch = dispatch;
        collector.Cancel   = cancel;
        auto onMain              = [&](std::function<void()> action) {
            if (dispatch)
                dispatch(action);
            else
                action();
        };
        collector.Attempt("Export", [&] {
            if (scripts)
            {
                collector.Plan.ValidatedBackend = int(scripts->Backend);
                for (const auto& [name, path] : scripts->Images)
                {
                    collector.Track(path);
                    collector.Plan.ScriptDigests[name] = collector.Inputs.at(path).Digest;
                }
                if (scripts->Backend == ScriptBackend::NativeAot)
                {
                    collector.Track(scripts->Library);
                    collector.Plan.ScriptDigests["/native"] = collector.Inputs.at(scripts->Library).Digest;
                }
                collector.Mode                = SceneReferenceMode::NoScripts;
                collector.Plan.ScannedScripts = scripts->Backend == ScriptBackend::Disabled;
                if (scripts->Backend != ScriptBackend::Disabled)
                {
                    nlohmann::json files;
                    for (const auto& [name, path] : scripts->Images)
                        if (name != "ScriptCore")
                            files[name] = path.u8string();
                    collector.Mode = SceneReferenceMode::PublishedScripts;
                    onMain([&] {
                        const auto names =
                            ScriptEngine::ProjectCommand("export:" + nlohmann::json {{"references", files}}.dump());
                        auto references = nlohmann::json::parse(names, nullptr, false);
                        if (references.is_array() &&
                            std::all_of(references.begin(), references.end(), [](const auto& item) {
                                return item.is_string();
                            }))
                        {
                            collector.Plan.ScriptReferences = references.get<std::set<std::string>>();
                            collector.Plan.ScannedScripts   = true;
                        }
                        else
                            collector.Plan.ScriptReferences.insert("*");
                    });
                    // Each editor dispatch owns its inspection, including cleanup on cancellation.
                    collector.Dispatch = [&, files](std::function<void()> inspect) {
                        onMain([&] {
                            const auto result =
                                ScriptEngine::ProjectCommand("export:" + nlohmann::json {{"images", files}}.dump());
                            if (result != "ok")
                                throw std::runtime_error(result.empty() ?
                                                             "Start the authoring script host before planning scripts" :
                                                             result);
                            try
                            {
                                inspect();
                            }
                            catch (...)
                            {
                                if (ScriptEngine::ProjectCommand("export:close") != "ok")
                                    collector.Plan.Errors.push_back("Cannot close script inspection");
                                throw;
                            }
                            if (ScriptEngine::ProjectCommand("export:close") != "ok")
                                throw std::runtime_error("Cannot close script inspection");
                        });
                    };
                }
            }
            collector.Track(projectFile);
            const auto& digest = collector.Inputs.at(projectFile).Digest;
            if (cache.ProjectPath != projectFile || cache.Settings.first != digest)
            {
                cache.Settings    = {digest, Checked(LoadProjectFile(projectFile))};
                cache.ProjectPath = projectFile;
            }
            auto settings = cache.Settings.second;
            collector.Plan.Picture = settings.Picture;
            collector.Plan.Sorting = settings.Sorting.Mode;
            if (!startup.empty())
                settings.StartupScene = startup;
            collector.Plan.UsesHrtf = settings.DefaultAudioSpatializer == AudioSpatializer::HRTF;
            Checked(project.RefreshAssets());
            const auto& plugins = project.GetPlugins();
            for (const auto& [name, enabled] : settings.Plugins)
            {
                if (!enabled)
                    continue;
                auto found = plugins.Plugins.find(name);
                if (found == plugins.Plugins.end())
                    throw std::runtime_error("Unknown plugin override " + name);
                const auto& plugin = found->second;
                if (plugin.Manifest.Type == PluginType::Runtime && !plugin.Enabled)
                    throw std::runtime_error(
                        name + ": " + (plugin.Errors.empty() ? "Runtime plugin is disabled" : plugin.Errors.front()));
            }
#ifdef _WIN32
            for (const auto& name : plugins.Order)
            {
                const auto& plugin = plugins.Plugins.at(name);
                if (plugin.Manifest.Type != PluginType::Runtime)
                    continue;
                auto& files = collector.Plan.PluginFiles;
                const auto& reports = project.GetPluginHost().Reports();
                auto found = reports.find(name);
                const auto* report = found == reports.end() ? nullptr : &found->second;
                for (auto& binary : RuntimePluginFiles(plugin, files, report))
                    files.push_back(std::move(binary));
                if (report)
                    collector.Plan.PluginShaders.insert(report->Shaders.begin(), report->Shaders.end());
            }
#endif
            auto importers = Checked(project.GetPluginHost().CreateImporters());
            collector.Roots(settings, &importers);
            collector.FollowScenes();
            AssetBuildOptions options;
            options.Target         = "vulkan12";
            options.SourceProgress = progress;
            options.CancelRequested = cancel;
            collector.Products(importers, options);
            const auto& references = collector.Plan.ScriptReferences;
            if (collector.Text.empty() &&
                (references.count("TextRenderer") || references.count("UIScreenComponent") || references.count("*")))
                collector.Text = "Game scripts > Text";
            if (!collector.Text.empty())
                for (const auto* name : {"Roboto/Roboto-Regular.ttf", "NotoSansCJK/NotoSansCJK-Regular.ttc"})
                    collector.Attempt(collector.Text, [&] {
                        collector.File(
                            fonts / name, "Fallback font", std::string("Engine/Fonts/") + name, collector.Text);
                    });
        });
        if (!cancel || !cancel())
            collector.Verify();
        else
            collector.Plan.Errors.push_back("Export plan cancelled");
        auto& plan = collector.Plan;
        std::sort(plan.Entries.begin(), plan.Entries.end(), [](const ExportEntry& left, const ExportEntry& right) {
            return std::tie(left.Kind, left.Path, left.ID) < std::tie(right.Kind, right.Path, right.ID);
        });
        for (auto* messages : {&plan.Errors, &plan.Warnings})
        {
            std::sort(messages->begin(), messages->end());
            messages->erase(std::unique(messages->begin(), messages->end()), messages->end());
        }
        plan.DigestBytesRead = cache.Digests.BytesRead() - initial;
        // Only retain parsed results if every observed file survived final verification.
        if (!plan.Errors.empty())
        {
            cache.Documents.clear();
            cache.Skies.clear();
            cache.Discoveries.clear();
            cache.Settings.first.clear();
        }
        if (recheck && plan.Errors.empty())
        {
            // The same coordinator owns the project and its digest cache until publication.
            *recheck = [&project,
                        cancel,
                        inputs  = std::move(collector.Inputs),
                        sources = std::move(collector.Sources),
                        built   = std::move(collector.Built)]() mutable {
                Collector check {project, project.GetConfig().RootDirectory, {}, {}};
                check.Cancel  = cancel;
                check.Inputs  = std::move(inputs);
                check.Sources = std::move(sources);
                check.Built   = std::move(built);
                check.Verify();
                if (!check.Plan.Errors.empty())
                    throw std::runtime_error(check.Plan.Errors.front());
            };
        }
        return std::move(plan);
    }
} // namespace Kans
