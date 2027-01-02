#include "kspch.h"
#include "GamePackage.h"
#include "Kans3D/Core/Engine.h"
#include "ScriptPaths.h"
#ifdef _WIN32
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Asset/Runtime/EngineShaderEnvironment.h"
#include "Kans3D/Asset/Storage/ExportKeys.h"
#include "Kans3D/Renderer/Shading/Library/ShaderCook.h"
#include "Kans3D/Renderer/Shading/Library/ShaderVariant.h"
#include "PlayerAssets.h"
#include "Kans3D/Plugin/PluginBinary.h"
namespace Kans
{
    namespace fs = std::filesystem;
    namespace
    {
        Ref<const GamePackage> ActiveGame;
    }
    Ref<const GamePackage> GamePackage::Active() { return std::atomic_load(&ActiveGame); }
    void GamePackage::Activate(Ref<const GamePackage> package) { std::atomic_store(&ActiveGame, std::move(package)); }
    namespace
    {
        std::string ModulePath(uint32_t index) { return "Shaders/Modules/" + std::to_string(index); }
    } // namespace

    std::shared_ptr<PipelineLibrary> GamePackage::LoadShaders() const
    {
        try
        {
            auto library = std::make_shared<ShaderLibrary>(
                ShaderLibrary::Decode(Reader.Read("Shaders/Library", PackageKind::ShaderArtifact),
                                      [reader = Reader, resident = ShaderBytes](uint32_t index) {
                                          auto bytes = reader.Read(ModulePath(index), PackageKind::ShaderArtifact);
                                          *resident += bytes.size();
                                          return bytes;
                                      }));
            auto pipelines = std::make_shared<PipelineLibrary>(
                PipelineLibrary::Decode(Reader.Read("Shaders/Pipelines", PackageKind::ShaderArtifact), *library));
            SetShaderLibrary(std::move(library));
            return pipelines;
        }
        catch (const std::exception& error)
        {
            throw std::runtime_error(std::string("Cannot open the game's shader library. ") + error.what());
        }
    }

#ifndef KANS_COOKED_PLAYER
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
            for (const auto& binary : plan.PluginFiles)
                if (binary.Plugin == name)
                    item["Binaries"][binary.Destination.filename().u8string()] = binary.Digest;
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
            if (item.Kind == "Builtin")
                continue;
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
        ShaderCook local;
        if (!inputs.Shaders)
        {
            local.Cancel = options.Cancel;
            local.Game(plan, *Player::Require(LooseFileAssetProvider::Open(products), products));
            for (const auto& warning : local.Warnings)
                CORE_WARN("{}", warning);
        }
        const auto& cook     = inputs.Shaders ? *inputs.Shaders : local;
        auto artifact = [&](std::string name, PackageBytes bytes) {
            if (options.Cancel && options.Cancel())
                throw std::runtime_error("Game export cancelled");
            // The package writer may retry with a fresh header.
            contents.Entries.push_back(
                {PackageKind::ShaderArtifact,
                 std::move(name),
                 {},
                 [bytes = std::make_shared<const PackageBytes>(std::move(bytes))] { return *bytes; }});
        };
        auto indexBytes = cook.Library.Encode(
            [&](uint32_t index, PackageBytes bytes) { artifact(ModulePath(index), std::move(bytes)); });
        auto recordsBytes          = cook.Pipelines.Encode();
        manifest["ShaderIdentity"] = ComputeContentDigest(indexBytes) + ComputeContentDigest(recordsBytes);
        artifact("Shaders/Library", std::move(indexBytes));
        artifact("Shaders/Pipelines", std::move(recordsBytes));
        // EngineVersion is the numeric package ABI in existing games.
        manifest["EngineRelease"] = EngineVersion;
        manifest["EngineBuild"]   = EngineBuildId();
        manifest["EngineVersion"] = GameEngineVersion;
        manifest["ShaderKeyABI"]  = ShaderKeyABI;
        manifest["ShaderLibrary"] = GetEngineShaderDigest();
        contents.Manifest = YAML::Dump(manifest);
        return ExportPackageWriter::Write(
            destination, std::move(contents), projectKey ? &*projectKey : nullptr, options);
    }
#endif
    Ref<GamePackage> GamePackage::Open(const fs::path& file, const PackageKey& key, bool development)
    {
        auto game                 = CreateRef<GamePackage>();
        game->Reader              = PackageReader::Open(file, key, development);
        const auto&      text     = game->Reader.Manifest();
        const YAML::Node manifest = YAML::Load(text);
        if (manifest["PackageVersion"].as<int>() != 1 || manifest["Target"].as<std::string>() != "vulkan12")
            throw std::runtime_error("Unsupported game package");
        if (!manifest["ShaderLibrary"])
            throw std::runtime_error("This package has no shader library. Export the game again.");
        if (manifest["EngineVersion"].as<uint32_t>(0) != GameEngineVersion ||
            manifest["ShaderKeyABI"].as<uint32_t>(0) != ShaderKeyABI ||
            manifest["ShaderLibrary"].as<std::string>() != GetEngineShaderDigest())
            throw std::runtime_error("This game needs a different engine version. Export the game again.");
        game->ShaderIdentity = manifest["ShaderIdentity"].as<std::string>("");
        std::istringstream input(text);
        game->Settings    = Player::Require(ReadProjectSource(file, input), file);
        game->Development = development;
        if (!IsValidProjectName(game->Settings.Name))
            throw std::runtime_error("Invalid game name");
        for (const auto& pair : manifest["ScriptPaths"])
            game->ScriptPaths.emplace(AssetID::FromString(pair.first.Scalar()), pair.second.Scalar());
        for (const auto& pair : manifest["Models"])
            game->Models.emplace(SourceAssetID::FromString(pair.first.Scalar()),
                                 AssetPath(fs::u8path(pair.second.Scalar())));
        std::vector<PluginFile> verified;
        for (const YAML::Node item : manifest["RuntimePlugins"])
        {
            const auto name = item["Name"].as<std::string>();
            if (!IsPluginName(name) || game->Plugins.Plugins.count(name))
                throw std::runtime_error("Invalid game plugin name.");
            auto& plugin            = game->Plugins.Plugins[name];
            plugin.Enabled          = true;
            plugin.Manifest.Name    = name;
            plugin.Manifest.Version = item["Version"].as<std::string>();
            plugin.Manifest.Modules = item["Modules"].as<std::vector<std::string>>();
            for (const auto& module : plugin.Manifest.Modules)
                if (!IsPluginName(module))
                    throw std::runtime_error("Invalid module name for plugin " + name + ".");
            if (item["Binaries"])
            {
                // Never discover plugins beside an exported game. Only a packaged
                // binary inventory grants a plugin a directory for dynamic loading.
                plugin.Directory    = fs::absolute(file.parent_path()) / "Plugins" / name;
                const auto expected = item["Binaries"].as<std::map<std::string, std::string>>();
                // A DLL can override a built-in module with the same name. Otherwise
                // let compiled siblings resolve after the project has been moved.
                const auto compiled = CompiledRuntimePluginModules();
                plugin.ProjectOwned = std::any_of(
                    plugin.Manifest.Modules.begin(), plugin.Manifest.Modules.end(), [&](const auto& module) {
                        return expected.count(module + ".dll") && FindCompiledModule(plugin, module, compiled);
                    });
                const auto folder = plugin.Directory / "Binaries/Win64";
                for (const auto& [leaf, digest] : expected)
                {
                    const auto path = fs::u8path(leaf);
                    if (leaf.find_first_of("/\\:") != leaf.npos || !path.has_extension() || !IsContentDigest(digest))
                        throw std::runtime_error("Invalid DLL inventory for plugin " + name + ".");
                    const auto binary = folder / path;
                    if (!fs::is_regular_file(binary))
                        throw std::runtime_error("Plugin " + name + " is missing " + leaf + ".");
                    if (ComputeContentDigest(Player::Require(ReadProductFile(binary), binary)) != digest)
                        throw std::runtime_error("Plugin " + name + " DLL " + leaf + " has changed.");
                }
                // Recheck imports, including any newly introduced local shadows of system DLLs.
                auto files = RuntimePluginFiles(plugin, verified);
                if (files.size() != expected.size() || std::any_of(files.begin(), files.end(), [&](const auto& entry) {
                        const auto found = expected.find(entry.Source.filename().u8string());
                        return found == expected.end() || found->second != entry.Digest;
                    }))
                    throw std::runtime_error("Plugin " + name + " has an unexpected DLL.");
                for (auto& binary : files)
                    verified.push_back(std::move(binary));
            }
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
