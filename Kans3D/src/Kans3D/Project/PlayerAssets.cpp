#include "kspch.h"
#include "PlayerAssets.h"
#include "Kans3D/Asset/AssetScanner.h"
#include "Kans3D/Core/Log/Log.h"

namespace Kans::Player
{
    namespace fs = std::filesystem;

    Scope<AssetManager> OpenAssets(const ProjectConfig&     config,
                                   const std::set<AssetID>& roots,
                                   const PluginHost*        plugins,
                                   const PluginResolution*  resolution)
    {
        const auto                products = config.RootDirectory / config.CacheDirectory / "Products";
        const auto                catalog  = products / "catalog.yaml";
        AssetManagerSpecification spec;
        spec.Target = "vulkan12";
        if (!fs::exists(catalog) && roots.empty())
            return CreateScope<AssetManager>(
                Require(LooseFileAssetProvider::Open(config.RootDirectory), config.RootDirectory),
                CreateRef<AssetRegistry>(),
                spec);

        std::map<SourceAssetID, SourceProducts> sources;
        auto       registry  = Require(ProductStore::ReadSnapshot(products, &sources), catalog, ImportHint);
        const auto assetRoot = config.RootDirectory / config.AssetDirectory;
        std::map<SourceAssetID, std::pair<SourceAssetMetadata, fs::path>> files;
        auto                                                              index = [&](const fs::path& directory) {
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
                files.try_emplace(source.sourceAssetID, source, directory / source.Path.GetPath());
        };
        index(assetRoot);
        if (resolution)
            for (const auto& entry : resolution->Plugins)
            {
                const auto& plugin = entry.second;
                if (plugin.Enabled && !plugin.Manifest.Content.empty())
                    index(plugin.Directory / plugin.Manifest.Content);
            }
        const auto importers =
            Require(plugins ? plugins->CreateImporters() : CreateDefaultImporterRegistry(), assetRoot);
        AssetBuildOptions options;
        options.Target = spec.Target;
        FileDigestCache       digests;
        std::set<AssetID>     required;
        std::vector<AssetID>  pending(roots.begin(), roots.end());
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
                problems.insert(catalog.u8string() + ": missing " + id.ToString());
                continue;
            }
            const auto& deps = product->Metadata.Dependencies;
            pending.insert(pending.end(), deps.begin(), deps.end());
            const auto& inputs = sources.at(id.GetSourceID()).Targets.at(spec.Target).ProductInputs;
            pending.insert(pending.end(), inputs.begin(), inputs.end());
        }
        auto report = [&](bool needed, const std::string& message) {
            if (needed)
                problems.insert(message);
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
                for (auto input : build.SourceInputs)
                    inputs.SourceInputs.emplace(lookup(input).second, input);
                auto key = Require(PrepareImportKey(inputs, options, *registry, digests), inputs.SourceFile);
                if (Require(ComputeImportFingerprint(key), inputs.SourceFile) != build.Fingerprint)
                    report(needed, inputs.SourceFile.u8string());
            }
            catch (const std::exception& error)
            {
                report(needed, error.what());
            }
        }
        if (!problems.empty())
        {
            std::string missing = "Missing or outdated products:";
            for (const auto& problem : problems)
                missing += "\n" + problem;
            throw std::runtime_error(missing + ImportHint);
        }
        return CreateScope<AssetManager>(Require(LooseFileAssetProvider::Open(products), products), registry, spec);
    }
} // namespace Kans::Player
