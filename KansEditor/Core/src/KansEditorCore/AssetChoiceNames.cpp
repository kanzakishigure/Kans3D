#include "kspch.h"
#include "AssetChoiceNames.h"
#include "EditorAssetImportService.h"
#include "Kans3D/Asset/Importer/LocalIDMap.h"
#include <charconv>
#include <cctype>
#include <unordered_set>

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

    static bool NaturalLess(std::string_view a, std::string_view b)
    {
        while (!a.empty() && !b.empty())
        {
            const auto x = a.find_first_not_of("0123456789"), y = b.find_first_not_of("0123456789");
            if (x && y)
            {
                auto left = a.substr(0, x), right = b.substr(0, y);
                a.remove_prefix(left.size());
                b.remove_prefix(right.size());
                while (!left.empty() && left.front() == '0') left.remove_prefix(1);
                while (!right.empty() && right.front() == '0') right.remove_prefix(1);
                if (left.size() != right.size()) return left.size() < right.size();
                if (left != right) return left < right;
                continue;
            }
            const int l = std::tolower((unsigned char)a.front()), r = std::tolower((unsigned char)b.front());
            if (l != r) return l < r;
            a.remove_prefix(1);
            b.remove_prefix(1);
        }
        return a.empty() && !b.empty();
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

    std::vector<EditorAssetChoice> BuildAssetChoices(const EditorAssetImportService& imports,
                                                     const AssetRegistry&            registry,
                                                     std::vector<EditorAssetChoice>* files)
    {
        std::unordered_map<SourceAssetID, std::filesystem::path> sources;
        std::unordered_map<AssetID, std::string> names;
        const auto known = imports.GetKnownSources();
        for (const auto& source : known)
            if (source.Exists)
            {
                sources.emplace(source.sourceAssetID, source.Path.GetPath());
                for (const auto& [key, local] : source.LocalIDs)
                    if (auto name = ProductNameFromKey(key); !name.empty())
                        names.emplace(AssetID(source.sourceAssetID, local), name);
            }
        std::vector<EditorAssetChoice> choices;
        const auto products = registry.GetAllProducts();
        choices.reserve(products.size());
        std::unordered_map<SourceAssetID, size_t> counts;
        const auto physical = [&imports](const std::filesystem::path& path) {
            std::error_code error;
            return std::filesystem::weakly_canonical(imports.ResolveSourcePath(AssetPath(path)), error);
        };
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
            choice.SourcePath = physical(found->second);
            choice.Name       = found->second.generic_u8string();
            if (counts.at(id.GetSourceID()) > 1)
            {
                if (auto it = names.find(id); it != names.end())
                    choice.Name = ProductChoiceLabel(it->second, found->second);
                else if (choice.Type != AssetType::Model && choice.Type != AssetType::Prefab &&
                         choice.Type != AssetType::AudioClip &&
                         choice.Type != AssetType::AudioEvent && choice.Type != AssetType::AudioAttenuation &&
                         choice.Type != AssetType::MusicSet)
                    choice.Name += " #" + std::to_string(id.GetLocalID());
            }
            choices.push_back(std::move(choice));
        }
        if (files)
            files->clear();
        const auto importers = imports.CreateImporters();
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
                choice.SourcePath = physical(source.Path.GetPath());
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
}
