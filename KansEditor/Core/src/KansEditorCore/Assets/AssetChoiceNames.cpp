#include "kspch.h"
#include "AssetChoiceNames.h"
#include <cctype>
#include <charconv>
#include <unordered_set>
#include "Kans3D/Asset/Importer/Build/LocalIDMap.h"
#include "Kans3D/Asset/Importer/Sprite/SpriteImport.h"
#include "Kans3D/Asset/NaturalLess.h"
#include "EditorAssetImportService.h"

namespace Kans
{
    std::string_view ProductNameFromKey(std::string_view key) noexcept
    {
        const auto kind = key.find(':');
        if (!kind || kind == key.npos)
            return {};
        key.remove_prefix(kind + 1);
        size_t length = 0;
        const auto parsed = std::from_chars(key.data(), key.data() + key.size(), length);
        if (parsed.ec != std::errc{} || !length || parsed.ptr == key.data() + key.size() || *parsed.ptr != ':')
            return {};
        key.remove_prefix(parsed.ptr + 1 - key.data());
        if (length > key.size())
            return {};
        const auto suffix = key.substr(length);
        if (!suffix.empty() && (suffix.size() == 1 || (suffix.front() != ':' && suffix.front() != '#')))
            return {};
        if (!suffix.empty() && suffix.front() == '#' && suffix.find_first_not_of("0123456789", 1) != key.npos)
            return {};
        return key.substr(0, length);
    }

    std::string ProductChoiceLabel(std::string_view name, const std::filesystem::path& source)
    {
        return std::string(name) + "  [" + source.filename().u8string() + "]";
    }

    void SortAssetChoices(std::vector<EditorAssetChoice>& choices)
    {
        std::unordered_map<std::string, size_t> counts;
        for (const auto& choice : choices)
            ++counts[choice.Name];
        std::unordered_set<std::string> used;
        for (auto& choice : choices)
        {
            const auto base = choice.Name;
            if (counts.at(base) > 1)
                choice.Name += " #" + std::to_string(choice.ID.GetLocalID());
            for (size_t index = 2; !used.insert(choice.Name).second; ++index)
                choice.Name = base + " (" + std::to_string(index) + ")";
        }
        std::sort(choices.begin(), choices.end(), [](const auto& a, const auto& b) { return NaturalLess(a.Name, b.Name); });
    }

    template<class Resolver>
    static std::vector<EditorAssetChoice> CollectChoices(const Resolver& imports, const AssetRegistry& registry,
                                                        const std::vector<SourceAssetMetadata>& known,
                                                        const std::variant<ImporterRegistry, AssetError>& importers,
                                                        std::vector<EditorAssetChoice>* files)
    {
        std::unordered_map<SourceAssetID, const AssetPath*> sources;
        std::unordered_map<AssetID, std::string> names;
        for (const auto& source : known)
            if (source.Exists)
            {
                sources.emplace(source.sourceAssetID, &source.Path);
                if (!source.SpriteRecords.empty())
                {
                    auto parsed = ReadSpriteRecords(source.SpriteRecords);
                    if (auto* records = std::get_if<std::vector<SpriteRegion>>(&parsed))
                        for (const auto& region : *records)
                            names.emplace(AssetID(source.sourceAssetID, region.Local), region.Name);
                }
                for (const auto& [key, local] : source.LocalIDs)
                    if (auto name = ProductNameFromKey(key); !name.empty())
                        names.emplace(AssetID(source.sourceAssetID, local), name);
            }
        std::vector<EditorAssetChoice> choices;
        const auto products = registry.GetAllProducts();
        choices.reserve(products.size());
        std::unordered_map<SourceAssetID, size_t> counts;
        // The scanner already excludes links and project and mount roots are canonical.
        // Avoid opening every file again on the UI thread when the worker publishes a batch.
        for (const auto& record : products)
            if (record.Target == EditorAssetTarget)
                ++counts[record.Metadata.assetID.GetSourceID()];
        for (const auto& record : products)
        {
            if (record.Target != EditorAssetTarget)
                continue;
            const AssetID     id = record.Metadata.assetID;
            EditorAssetChoice choice;
            choice.ID        = id;
            choice.Type      = record.Metadata.Type;
            const auto found = sources.find(id.GetSourceID());
            if (found == sources.end())
                continue; // Products left behind by a deleted or moved source are not offered.
            choice.SourcePath = imports.ResolveSourcePath(*found->second);
            choice.Name       = found->second->ToString();
            if (counts.at(id.GetSourceID()) > 1)
            {
                if (auto it = names.find(id); it != names.end())
                    choice.Name = ProductChoiceLabel(it->second, found->second->GetPath());
                else if (choice.Type != AssetType::Model && choice.Type != AssetType::Prefab &&
                         choice.Type != AssetType::Texture && choice.Type != AssetType::AudioClip &&
                         choice.Type != AssetType::AudioEvent && choice.Type != AssetType::AudioAttenuation &&
                         choice.Type != AssetType::MusicSet)
                    choice.Name += " #" + std::to_string(id.GetLocalID());
            }
            choices.push_back(std::move(choice));
        }
        if (files)
            files->clear();
        if (const auto* registered = std::get_if<ImporterRegistry>(&importers))
            for (const auto& source : known)
            {
                if (!source.Exists || counts.count(source.sourceAssetID))
                    continue;
                const auto importer = registered->Resolve(source.Path.GetPath(), source.Import.Importer);
                if (std::holds_alternative<AssetError>(importer))
                    continue;
                EditorAssetChoice choice;
                choice.Imported   = false;
                choice.SourcePath = imports.ResolveSourcePath(source.Path);
                choice.Name       = source.Path.ToString();
                if (const auto root =
                        std::get<RegisteredImporter>(importer).Importer->GetRootProduct(source.Path.GetPath()))
                {
                    const auto ids = AllocateLocalIDs(source.LocalIDs, {root->Key});
                    if (std::holds_alternative<AssetError>(ids))
                        continue;
                    choice.ID   = AssetID(source.sourceAssetID, std::get<LocalIDMap>(ids).at(root->Key));
                    choice.Type = root->Type;
                    choices.push_back(std::move(choice));
                }
                else if (files)
                    files->push_back(std::move(choice));
            }
        if (files)
            SortAssetChoices(*files);
        SortAssetChoices(choices);
        return choices;
    }

    std::vector<EditorAssetChoice> BuildAssetChoices(const EditorAssetImportService& imports,
                                                     const AssetRegistry&            registry,
                                                     std::vector<EditorAssetChoice>* files)
    {
        return CollectChoices(imports, registry, imports.GetKnownSources(), imports.CreateImporters(), files);
    }

    std::vector<EditorAssetChoice> BuildAssetChoices(Project& project, const AssetRegistry& registry,
                                                     const std::vector<SourceAssetMetadata>& known,
                                                     std::vector<EditorAssetChoice>* files)
    {
        return CollectChoices(project, registry, known, project.GetPluginHost().CreateImporters(), files);
    }
}
