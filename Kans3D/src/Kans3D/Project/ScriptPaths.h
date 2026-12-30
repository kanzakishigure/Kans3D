#pragma once
#include "Kans3D/Asset/Importer/Sprite/SpriteImport.h"
#include "Project.h"

namespace Kans
{
    // Use one index per registry refresh so each sheet is decoded at most once.
    class ScriptPathIndex
    {
    public:
        explicit ScriptPathIndex(const ProjectConfig& config) :
            m_Root(config.RootDirectory / config.AssetDirectory), m_Folders(config.ScriptFolders)
        {}

        // Scenes are source files, with no imported product in the registry.
        void AddScene(const SourceAssetMetadata& source, std::map<AssetID, std::string>& paths)
        {
            if (!source.Exists || source.Path.GetPath().extension() != ".kans")
                return;
            AssetMetadata scene;
            scene.Type = AssetType::Scene;
            auto path  = Path(source, scene);
            if (!path.empty())
                paths.emplace(AssetID(source.sourceAssetID, 1), std::move(path));
        }

        std::string Path(const SourceAssetMetadata& source, const AssetMetadata& product)
        {
            auto relative = source.Path.GetPath();
            auto file     = (m_Root / relative).lexically_normal();
            for (const auto& folder : m_Folders)
            {
                auto path = file.lexically_relative(folder);
                if (path.empty() || *path.begin() == "..")
                    continue;
                auto        name     = relative.replace_extension().generic_u8string();
                const auto& settings = source.Import.Settings;
                auto        mode     = settings.find("sprites");
                if (product.Type == AssetType::SpriteAnimation && !source.SpriteRecords.empty())
                    for (const auto& [key, id] : source.LocalIDs)
                        if (id == product.assetID.GetLocalID() && key.rfind("sprite-category/", 0) == 0)
                            return name + "#" + key.substr(std::string_view("sprite-category/").size());
                if (product.Type != AssetType::Sprite || mode == settings.end() || mode->second != "several")
                    return name;
                auto [sheet, added] = m_Sheets.try_emplace(source.sourceAssetID);
                if (added)
                {
                    auto records = ReadSpriteRecords(source.SpriteRecords);
                    if (auto* error = std::get_if<AssetError>(&records))
                        throw std::runtime_error(name + ": " + error->Message);
                    for (const auto& region : std::get<std::vector<SpriteRegion>>(records))
                        if (!region.Removed)
                            sheet->second.emplace(region.Local, name + "#" + region.Name);
                }
                auto found = sheet->second.find(product.assetID.GetLocalID());
                return found == sheet->second.end() ? std::string {} : found->second;
            }
            return {};
        }

    private:
        std::filesystem::path                                                        m_Root;
        std::vector<std::filesystem::path>                                           m_Folders;
        std::unordered_map<SourceAssetID, std::unordered_map<uint64_t, std::string>> m_Sheets;
    };
} // namespace Kans
