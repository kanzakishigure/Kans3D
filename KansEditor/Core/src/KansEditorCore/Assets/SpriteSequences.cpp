#include "SpriteSequences.h"
#include <algorithm>
#include <charconv>
#include "Kans3D/Asset/Importer/ImporterRegistry.h"
#include "Kans3D/Asset/Importer/Sprite/SpriteImport.h"

namespace Kans
{
    std::vector<SpriteSequence> PlanSpritePictures(EditorAssetImportService&                            service,
                                                   const std::filesystem::path&                         folder,
                                                   const std::set<std::filesystem::path>&               files,
                                                   const SpriteAnimation*                               current,
                                                   std::vector<EditorAssetImportService::PictureBatch>& batches)
    {
        auto registry = service.CreateImporters();
        if (auto e = std::get_if<AssetError>(&registry))
        {
            throw std::runtime_error(e->Message);
        }
        auto& importers = std::get<ImporterRegistry>(registry);
        std::map<std::pair<std::string, std::map<std::string, std::string>>, size_t> groups;
        return SpriteSequences(service.GetKnownSources(),
                               folder.empty() ? std::filesystem::path(".") : folder,
                               files,
                               current,
                               [&](const SourceAssetMetadata& source) {
                                   auto importer = importers.Resolve(source.Path.GetPath(), source.Import.Importer);
                                   auto resolved = std::get_if<RegisteredImporter>(&importer);
                                   if (!resolved || resolved->Name != "TextureImporter")
                                       return false;
                                   auto settings = source.Import;
                                   if (!settings.Settings.count("sprites") || settings.Settings.at("sprites") == "none")
                                       settings.Settings["sprites"] = "one";
                                   auto entry = groups.emplace(std::make_pair(settings.Importer, settings.Settings),
                                                               batches.size());
                                   if (entry.second)
                                       batches.push_back({{}, settings, {}});
                                   batches[entry.first->second].Sources.push_back(source.sourceAssetID);
                                   return true;
                               });
    }
    FrameName SplitFrameName(std::string stem)
    {
        size_t end    = stem.size();
        bool   parens = end && stem.back() == ')';
        if (parens)
            --end;
        size_t pos = end;
        while (pos && stem[pos - 1] >= '0' && stem[pos - 1] <= '9')
            --pos;
        if (pos == end || (parens && (!pos || stem[pos - 1] != '(')))
            return {stem, {}};
        std::string number  = stem.substr(pos, end - pos);
        auto        nonzero = number.find_first_not_of('0');
        if (nonzero == std::string::npos)
            number = "0";
        else
            number.erase(0, nonzero);
        if (parens)
            --pos;
        while (pos && (stem[pos - 1] == ' ' || stem[pos - 1] == '_' || stem[pos - 1] == '-'))
            --pos;
        return {stem.substr(0, pos), number};
    }
    std::vector<SpriteSequence> SpriteSequences(const std::vector<SourceAssetMetadata>&                sources,
                                                const std::filesystem::path&                           folder,
                                                const std::set<std::filesystem::path>&                 files,
                                                const SpriteAnimation*                                 existing,
                                                const std::function<bool(const SourceAssetMetadata&)>& prepare)
    {
        struct Entry
        {
            std::string Number, Path;
            AssetID     ID;
        };
        std::map<std::string, std::vector<Entry>> groups;
        std::set<AssetID>                         used;
        if (existing)
            for (const auto& a : existing->Animations)
                for (const auto& f : a.Frames)
                    used.insert(f.Sprite);
        std::set<std::filesystem::path> companions;
        if (files.empty())
            for (const auto& source : sources)
                if (source.Exists)
                    for (size_t i = 0; i < 3; ++i)
                        companions.insert(SpriteMapPath(source.Path.GetPath(), i));
        for (const auto& source : sources)
        {
            if (!source.Exists)
                continue;
            const auto& path = source.Path.GetPath();
            if (companions.count(path) || (!files.empty() && !files.count(path)))
                continue;
            auto relative = path.lexically_relative(folder);
            if (files.empty() && (relative.empty() || *relative.begin() == ".."))
                continue;
            bool pending = source.SpriteRecords.empty();
            if (pending && (!prepare || !prepare(source)))
                continue;
            auto result = pending ? std::variant<std::vector<SpriteRegion>, AssetError>(std::vector<SpriteRegion>(1)) :
                                    ReadSpriteRecords(source.SpriteRecords);
            if (auto error = std::get_if<AssetError>(&result))
                throw std::runtime_error(path.u8string() + ": " + error->Message);
            const auto& rows = std::get<std::vector<SpriteRegion>>(result);
            for (const auto& row : rows)
            {
                AssetID id = pending ? AssetID {} : AssetID(source.sourceAssetID, row.Local);
                if (row.Removed || used.count(id))
                    continue;
                auto stem = path.stem().u8string();
                auto key  = SplitFrameName(rows.size() == 1 ? stem : row.Name);
                if (files.empty() && relative.has_parent_path())
                    key.Name = relative.parent_path().generic_u8string();
                if (key.Name.empty())
                    key.Name = rows.size() > 1 ? stem : path.parent_path().filename().u8string();
                if (key.Name.empty())
                    key.Name = "Animation";
                groups[key.Name].push_back({key.Number, path.generic_u8string(), id});
            }
        }
        std::vector<SpriteSequence> output;
        for (auto& [name, entries] : groups)
        {
            std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
                if (a.Number.size() != b.Number.size())
                    return a.Number.size() < b.Number.size();
                return std::tie(a.Number, a.Path) < std::tie(b.Number, b.Path);
            });
            auto& seq         = output.emplace_back();
            seq.Movement.Name = name;
            std::optional<uint64_t> previous;
            for (const auto& item : entries)
            {
                seq.Movement.Frames.push_back({item.ID});
                uint64_t n = 0;
                if (std::from_chars(item.Number.data(), item.Number.data() + item.Number.size(), n).ec != std::errc {})
                    continue;
                if (previous && n > *previous && n - *previous > 1)
                    seq.Gaps.push_back(std::to_string(*previous + 1) +
                                       (n - *previous > 2 ? "-" + std::to_string(n - 1) : ""));
                previous = n;
            }
        }
        return output;
    }
} // namespace Kans