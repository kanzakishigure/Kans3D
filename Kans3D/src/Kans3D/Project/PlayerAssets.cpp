#include "kspch.h"
#include "PlayerAssets.h"
#include <future>
#include "Kans3D/Asset/AssetScanner.h"
#include "Kans3D/Asset/Importer/Material/ShaderImporter.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/VFX/VfxAsset.h"
#include "ScriptPaths.h"

namespace Kans::Player
{
    namespace fs = std::filesystem;

    ModuleIndex ReadModuleIndex()
    {
        FileDigestCache digests;
        ModuleIndex     modules;
        for (const auto& [id, path] : Vfx::FindBuiltinModules())
        {
            ModuleSource source {path.filename().u8string(), Require(digests.Digest(path), path)};
            if (!modules.emplace(id.GetSourceID(), source).second)
                throw std::runtime_error("Duplicate VFX module source in " + path.u8string());
        }
        return modules;
    }

    Scope<AssetManager> OpenAssets(const ProjectConfig&     config,
                                   const std::set<AssetID>& roots,
                                   const PluginHost*        plugins,
                                   const PluginResolution*  resolution,
                                   const ModuleIndex*       modules)
    {
        const auto                products = config.RootDirectory / config.CacheDirectory / "Products";
        const auto                catalog  = products / "catalog.yaml";
        AssetManagerSpecification spec;
        spec.Target = "vulkan12";
        std::vector<AssetID> pending;
        auto                 enqueue = [&](AssetID id) {
            if (id.IsValid() && !IsBuiltinAsset(id))
                pending.push_back(id);
        };
        for (auto id : roots)
            enqueue(id);
        enqueue(config.AudioBusLayout);
        enqueue(config.AudioHRTF);
        for (const auto& style : config.UIStyles)
            enqueue(style.second);
        if (!fs::exists(catalog) && pending.empty())
            return CreateScope<AssetManager>(
                Require(LooseFileAssetProvider::Open(config.RootDirectory), config.RootDirectory),
                CreateRef<AssetRegistry>(),
                spec);

        std::map<SourceAssetID, SourceProducts> sources;
        // Catalog decoding and the read-only source scan are independent.
        auto reading =
            std::async(std::launch::async | std::launch::deferred, ProductStore::ReadSnapshot, products, &sources);
        const auto assetRoot = config.RootDirectory / config.AssetDirectory;
        std::map<SourceAssetID, std::pair<SourceAssetMetadata, fs::path>> files;
        std::set<SourceAssetID>                                           engineFiles;
        std::unordered_map<SourceAssetID, AssetPath>                      paths;
        auto index = [&](const fs::path& directory, bool engine = false, const fs::path& prefix = {}) {
            auto result = AssetScanner::Scan(directory, true);
            if (auto* error = std::get_if<AssetError>(&result))
            {
                CORE_WARN("{}", error->Message);
                return;
            }
            const auto& scan = std::get<AssetScanResult>(result);
            for (const auto& error : scan.Errors)
                CORE_WARN("{}", error.Message);
            for (const auto& source : scan.Database.GetAllSources())
                if (files.try_emplace(source.sourceAssetID, source, directory / source.Path.GetPath()).second)
                {
                    if (!prefix.empty())
                        files.at(source.sourceAssetID).first.Path = AssetPath(prefix / source.Path.GetPath());
                    if (engine)
                        engineFiles.insert(source.sourceAssetID);
                }
        };
        index(assetRoot);
        if (resolution)
            for (const auto& entry : resolution->Plugins)
            {
                const auto& plugin = entry.second;
                if (!plugin.Enabled)
                    continue;
                const auto content = plugin.Directory / plugin.Manifest.Content;
                if (!plugin.Manifest.Content.empty() && fs::is_directory(content))
                    index(content, !plugin.ProjectOwned, fs::u8path("Plugins/" + entry.first));
                const auto shaders = plugin.Directory / plugin.Manifest.Shaders;
                if (plugin.Manifest.Shaders.empty() || !fs::is_directory(shaders))
                    continue;
                for (const auto& file : fs::recursive_directory_iterator(shaders))
                {
                    if (!file.is_regular_file())
                        continue;
                    const auto name = entry.first + "/" + file.path().lexically_relative(shaders).generic_u8string();
                    const auto id   = PluginShaderSourceID(name);
                    files.try_emplace(id, SourceAssetMetadata {}, file.path());
                    if (!plugin.ProjectOwned)
                        engineFiles.insert(id);
                }
            }
        auto snapshot = reading.get();
        if (const auto* error = std::get_if<AssetError>(&snapshot))
            throw std::runtime_error(config.Name + ": " + catalog.u8string() + ": " + error->Message + ImportHint);
        auto       registry = std::get<Ref<const AssetRegistry>>(std::move(snapshot));
        const auto importers =
            Require(plugins ? plugins->CreateImporters() : CreateDefaultImporterRegistry(), assetRoot);
        AssetBuildOptions options;
        options.Target = spec.Target;
        FileDigestCache       digests;
        std::set<AssetID>     required;
        ModuleIndex           liveModules;
        bool                  engineOnly = true;
        std::set<std::string> problems;
        while (!pending.empty())
        {
            const auto id = pending.back();
            pending.pop_back();
            if (!required.insert(id).second)
                continue;
            const auto product = registry->Find(id, spec.Target);
            if (!product)
            {
                const auto file = files.find(id.GetSourceID());
                if (file == files.end())
                    problems.insert(catalog.u8string() + ": missing " + id.ToString());
                else
                    problems.insert(file->second.second.u8string() + ": missing product");
                engineOnly = false;
                continue;
            }
            const auto& deps = product->Metadata.Dependencies;
            for (auto dep : deps)
                enqueue(dep);
            const auto& inputs = sources.at(id.GetSourceID()).Targets.at(spec.Target).ProductInputs;
            for (auto input : inputs)
                enqueue(input);
        }
        auto report = [&](bool needed, const std::string& message, bool engine = false) {
            if (needed)
            {
                engineOnly &= engine;
                problems.insert(message);
            }
            else
                CORE_WARN("Unused product: {}", message);
        };
        for (const auto& [id, source] : sources)
        {
            const auto found = source.Targets.find(spec.Target);
            if (found == source.Targets.end())
                continue;
            const auto& build  = found->second;
            bool        needed = false;
            for (const auto& product : build.Products)
            {
                const bool used = required.count(product.Metadata.assetID) != 0;
                needed |= used;
                if (product.Metadata.Type == AssetType::Model || product.Metadata.Type == AssetType::Prefab)
                    if (const auto file = files.find(id); file != files.end())
                        paths.emplace(id, file->second.first.Path);
                const auto      path = products / product.Location.RelativeFile.GetPath();
                std::error_code ec;
                if (fs::file_size(path, ec) != product.Location.ByteSize || ec)
                    report(used, path.u8string());
            }
            try
            {
                auto lookup = [&](SourceAssetID input) {
                    const auto file = files.find(input);
                    if (file == files.end())
                        throw std::runtime_error(catalog.u8string() + ": missing source " + input.ToString());
                    const auto stamp = build.Files.find(input);
                    if (stamp != build.Files.end())
                        digests.Seed(file->second.second, stamp->second);
                    return file->second;
                };
                AssetBuildInputs inputs;
                std::tie(inputs.Source, inputs.SourceFile) = lookup(id);
                inputs.Importer =
                    Require(importers.Resolve(inputs.SourceFile, inputs.Source.Import.Importer), inputs.SourceFile);
                inputs.PreviousLocalIDs = inputs.Source.LocalIDs;
                inputs.PreviousLocalIDs.insert(source.LocalIDs.begin(), source.LocalIDs.end());
                inputs.ProductInputs = build.ProductInputs;
                if (inputs.Importer.Name == "SpriteAtlasImporter")
                    for (auto product : inputs.ProductInputs)
                    {
                        const auto& picture = lookup(product.GetSourceID());
                        inputs.AddAtlasPicture(picture.first, picture.second, product);
                    }
                if (inputs.Importer.Name == "TextureImporter")
                    for (auto product : inputs.ProductInputs)
                        inputs.ProductsBySource.emplace(lookup(product.GetSourceID()).second.lexically_normal(),
                                                        product);
                auto scannedPath     = [&](SourceAssetID input) {
                    const auto found = files.find(input);
                    return found == files.end() ? fs::path {} : found->second.second;
                };
                if (inputs.Importer.Name == "ModelImporter")
                {
                    if (!CurrentModelBuild(inputs, build, scannedPath, options, *registry, digests))
                        report(needed, inputs.SourceFile.u8string());
                    continue;
                }
                const bool vfx = inputs.Importer.Name == "VfxImporter" && inputs.SourceFile.extension() != ".vfxfield";
                if (vfx && !build.SourceInputs.empty() && !modules)
                {
                    liveModules = ReadModuleIndex();
                    modules     = &liveModules;
                }
                std::vector<SourceFingerprintInput> embedded;
                for (auto input : build.SourceInputs)
                {
                    if (vfx)
                    {
                        const auto module = modules->find(input);
                        if (module == modules->end())
                            throw std::runtime_error(inputs.SourceFile.u8string() + ": missing engine module");
                        embedded.push_back({input, module->second.Digest});
                    }
                    else
                    {
                        if (!files.count(input))
                            throw std::runtime_error(inputs.SourceFile.u8string() + ": missing source input " +
                                                     input.ToString());
                        inputs.SourceInputs.emplace(lookup(input).second, input);
                    }
                }
                auto key = Require(PrepareImportKey(inputs, options, *registry, digests), inputs.SourceFile);
                key.Sources.insert(key.Sources.end(), embedded.begin(), embedded.end());
                if (Require(ComputeImportFingerprint(key), inputs.SourceFile) == build.Fingerprint)
                    continue;

                // Recheck with the published include digests to distinguish an engine-only
                // update from a simultaneous edit to the project or importer.
                bool changed = false;
                for (auto& input : key.Sources)
                {
                    const auto stamp = build.Files.find(input.ID);
                    if (stamp == build.Files.end() || input.ContentDigest == stamp->second.Digest)
                        continue;
                    if (vfx)
                        report(needed, "VFX/Modules/" + modules->at(input.ID).Path, true);
                    else
                        report(needed, files.at(input.ID).second.u8string(), engineFiles.count(input.ID) != 0);
                    input.ContentDigest = stamp->second.Digest;
                    changed             = true;
                }
                if (!changed || Require(ComputeImportFingerprint(key), inputs.SourceFile) != build.Fingerprint)
                    report(needed, inputs.SourceFile.u8string(), engineFiles.count(id) != 0);
            }
            catch (const std::exception& error)
            {
                report(needed, error.what());
            }
        }
        if (!problems.empty())
        {
            std::string missing =
                config.Name + (engineOnly ? ": Outdated engine content:" : ": Missing or outdated products:");
            size_t shown = 0;
            for (const auto& problem : problems)
            {
                CORE_WARN("Product validation for {}: {}", config.Name, problem);
                if (shown++ < 5)
                    missing += "\n" + problem;
            }
            if (shown > 5)
                missing += "\nand " + std::to_string(shown - 5) + " more";
            throw std::runtime_error(missing + ImportHint);
        }
        spec.ProductDamaged = [](const ProductRecord&, const AssetError& error) { CORE_ERROR("{}", error.Message); };
        auto manager =
            CreateScope<AssetManager>(Require(LooseFileAssetProvider::Open(products), products), registry, spec);
        manager->IndexModels(paths);
        ScriptPathIndex           scriptIndex(config);
        AssetManager::ScriptPaths scripts;
        for (const auto& [id, file] : files)
            scriptIndex.AddScene(file.first, scripts);
        for (const auto& product : registry->GetAllProducts())
        {
            auto id    = product.Metadata.assetID;
            auto found = files.find(id.GetSourceID());
            if (found == files.end() || product.Target != spec.Target)
                continue;
            auto path = scriptIndex.Path(found->second.first, product.Metadata);
            if (!path.empty())
                scripts.emplace(id, path);
        }
        manager->IndexPaths(std::move(scripts));
        return manager;
    }
} // namespace Kans::Player
