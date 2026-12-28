#include "kspch.h"
#include "GamePackage.h"
#include "ScriptPaths.h"
#ifdef _WIN32
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Asset/Storage/ExportKeys.h"
#include "PlayerAssets.h"
namespace Kans
{
    namespace fs = std::filesystem;
    namespace
    {
        Ref<const GamePackage> ActiveGame;
    }
    Ref<const GamePackage> GamePackage::Active() { return std::atomic_load(&ActiveGame); }
    void GamePackage::Activate(Ref<const GamePackage> package) { std::atomic_store(&ActiveGame, std::move(package)); }
    PackageKey PackGame(const fs::path&       destination,
                        const Project&        project,
                        ProjectFile           settings,
                        const ExportPlan&     plan,
                        const GameInputs&     inputs,
                        const PackageOptions& options)
    {
        if (!plan.Errors.empty())
            throw std::runtime_error(plan.Errors.front());
        if (!plan.Registry || settings.StartupScene.empty())
            throw std::runtime_error("Choose a start scene and plan the export first");
        std::optional<ProjectKey> projectKey;
        if (options.Encrypt)
            projectKey =
                inputs.Keys ? inputs.Keys->Load(settings.ExportKeyId) : ExportKeys().Load(settings.ExportKeyId);
        PackageContents contents;
        auto            manifest = YAML::Load(ProjectSourceText(settings));
        for (auto name : {"AlwaysInclude", "ExportKeyId", "CacheDirectory", "Plugins"})
            manifest.remove(name);
        manifest["PackageVersion"] = 1;
        manifest["Target"]         = "vulkan12";
        const auto& scripts        = inputs.Scripts;
        if (plan.ValidatedBackend != int(scripts.Backend) ||
            plan.ScriptDigests.size() != scripts.Images.size() + (scripts.Backend == ScriptBackend::NativeAot))
            throw std::runtime_error("Plan the export with the selected game scripts before packaging");
        auto verify = [&](const std::string& name, const fs::path& path) {
            if (!plan.ScriptDigests.count(name) ||
                ComputeContentDigest(Player::Require(ReadProductFile(path), path)) != plan.ScriptDigests.at(name))
                throw std::runtime_error("Game scripts changed after planning: " + path.u8string());
        };
        for (const auto& [name, path] : scripts.Images)
            verify(name, path);
        if (scripts.Backend == ScriptBackend::NativeAot)
            verify("/native", scripts.Library);
        manifest["ScriptBackend"]  = scripts.Backend == ScriptBackend::NativeAot ? "NativeAOT" :
                                     scripts.Backend == ScriptBackend::CoreCLR   ? "CoreCLR" :
                                                                                   "None";
        const auto& plugins        = project.GetPlugins();
        for (const auto& name : plugins.Order)
        {
            auto& plugin = plugins.Plugins.at(name);
            if (!plugin.Enabled || plugin.Manifest.Type != PluginType::Runtime)
                continue;
            YAML::Node item;
            item["Name"]    = name;
            item["Modules"] = plugin.Manifest.Modules;
            item["Version"] = plugin.Manifest.Version;
            manifest["RuntimePlugins"].push_back(item);
        }
        auto file =
            [&](PackageKind kind, const std::string& name, const fs::path& source, const std::string& digest = {}) {
                contents.Entries.push_back({kind, name, {}, [source, digest] {
                                                auto bytes = Player::Require(ReadProductFile(source), source);
                                                if (!digest.empty() && ComputeContentDigest(bytes) != digest)
                                                    throw std::runtime_error("File changed after planning: " +
                                                                             source.u8string());
                                                return bytes;
                                            }});
            };
        std::vector<ProductRecord> records;
        auto                       products = project.GetProductDirectory();
        ScriptPathIndex            paths(MakeProjectConfig(project.GetConfig().RootDirectory, settings));
        for (const auto& item : plan.Entries)
        {
            if (item.ID.IsValid())
            {
                auto record = plan.Registry->Find(item.ID, "vulkan12");
                if (!record)
                    throw std::runtime_error("Missing product: " + item.Path);
                const auto name = "Products/" + item.ID.GetSourceID().ToString() + "/" +
                                  std::to_string(item.ID.GetLocalID()) +
                                  record->Location.RelativeFile.GetPath().extension().u8string();
                contents.Entries.push_back({PackageKind::Product, name, item.ID, [products, record] {
                                                return Player::Require(ReadRegisteredProduct(products, *record),
                                                                       record->Location.RelativeFile.GetPath());
                                            }});
                record->Location.RelativeFile = AssetPath(fs::u8path(name));
                records.push_back(*record);
                auto source = project.GetSourceAssetDatabase().FindByID(item.ID.GetSourceID());
                auto path   = paths.Path(source, record->Metadata);
                if (!path.empty())
                    manifest["ScriptPaths"][item.ID.ToString()] = path;
                if (record->Metadata.Type == AssetType::Model || record->Metadata.Type == AssetType::Prefab)
                    manifest["Models"][item.ID.GetSourceID().ToString()] = item.Path;
            }
            else
            {
                if (item.Kind == "Scene")
                {
                    const auto& database = project.GetSourceAssetDatabase();
                    auto relative = item.Input.lexically_relative(project.GetConfig().AssetDirectory);
                    auto source = database.FindIDByPath(AssetPath(relative));
                    std::map<AssetID, std::string> scenes;
                    if (source.IsValid())
                        paths.AddScene(database.FindByID(source), scenes);
                    for (const auto& [id, path] : scenes)
                        manifest["ScriptPaths"][id.ToString()] = path;
                    file(PackageKind::Scene, item.Path, item.Input, item.Digest);
                }
                else if (item.Kind == "Fallback font")
                    file(PackageKind::Font, item.Path, item.Input, item.Digest);
                else if (item.Kind == "Environment")
                    file(PackageKind::Environment, item.Path, item.Input, item.Digest);
                else
                    throw std::runtime_error("Unknown game content: " + item.Path);
            }
        }
        if (scripts.Backend == ScriptBackend::Disabled &&
            fs::exists(project.GetConfig().RootDirectory / "Scripts/GameScripts.csproj"))
            throw std::runtime_error("Build and supply the game script libraries before exporting");
        if (scripts.Backend == ScriptBackend::NativeAot && !fs::is_regular_file(scripts.Library))
            throw std::runtime_error("Missing native game scripts: " + scripts.Library.u8string());
        if (scripts.Backend == ScriptBackend::CoreCLR)
        {
            if (!scripts.Images.count("ScriptCore") || !scripts.Images.count("GameScripts"))
                throw std::runtime_error("Supply ScriptCore and GameScripts together");
            for (const auto& [name, path] : scripts.Images)
            {
                manifest["Assemblies"].push_back(name);
                file(PackageKind::ManagedAssembly, "Scripts/" + name + ".dll", path, plan.ScriptDigests.at(name));
            }
        }
        contents.Registry = Player::Require(AssetRegistry::FromProducts(records), destination);
        contents.Manifest = YAML::Dump(manifest);
        return ExportPackageWriter::Write(
            destination, std::move(contents), projectKey ? &*projectKey : nullptr, options);
    }
    Ref<GamePackage> GamePackage::Open(const fs::path& file, const PackageKey& key, bool development)
    {
        auto game                 = CreateRef<GamePackage>();
        game->Reader              = PackageReader::Open(file, key, development);
        const auto&      text     = game->Reader.Manifest();
        const YAML::Node manifest = YAML::Load(text);
        if (manifest["PackageVersion"].as<int>() != 1 || manifest["Target"].as<std::string>() != "vulkan12")
            throw std::runtime_error("Unsupported game package");
        std::istringstream input(text);
        game->Settings = Player::Require(ReadProjectSource(file, input), file);
        if (!IsValidProjectName(game->Settings.Name))
            throw std::runtime_error("Invalid game name");
        for (const auto& pair : manifest["ScriptPaths"])
            game->ScriptPaths.emplace(AssetID::FromString(pair.first.Scalar()), pair.second.Scalar());
        for (const auto& pair : manifest["Models"])
            game->Models.emplace(SourceAssetID::FromString(pair.first.Scalar()),
                                 AssetPath(fs::u8path(pair.second.Scalar())));
        for (const YAML::Node item : manifest["RuntimePlugins"])
        {
            const auto name         = item["Name"].as<std::string>();
            auto&      plugin       = game->Plugins.Plugins[name];
            plugin.Enabled          = true;
            plugin.Manifest.Name    = name;
            plugin.Manifest.Version = item["Version"].as<std::string>();
            plugin.Manifest.Modules = item["Modules"].as<std::vector<std::string>>();
            game->Plugins.Order.push_back(name);
        }
        for (const YAML::Node item : manifest["Assemblies"])
        {
            const auto name = item.as<std::string>();
            if (!game->Assemblies
                     .emplace(name, game->Reader.Read("Scripts/" + name + ".dll", PackageKind::ManagedAssembly))
                     .second)
                throw std::runtime_error("Duplicate script library");
        }
        auto backend = manifest["ScriptBackend"].as<std::string>();
        if (backend == "CoreCLR" && game->Assemblies.count("ScriptCore") && game->Assemblies.count("GameScripts"))
            game->Backend = ScriptBackend::CoreCLR;
        else if (backend == "NativeAOT" && game->Assemblies.empty())
            game->Backend = ScriptBackend::NativeAot;
        else if (backend != "None" || !game->Assemblies.empty())
            throw std::runtime_error("Invalid script libraries for " + backend);
        return game;
    }
} // namespace Kans
#endif
