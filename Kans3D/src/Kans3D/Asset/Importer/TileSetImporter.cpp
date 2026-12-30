#include "kspch.h"
#include "TileSetImporter.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Tiles/TileSet.h"
namespace Kans
{
    namespace
    {
        template<class T, class F>
        std::variant<T, AssetError> ReadTiles(const ImportContext& c, F process)
        {
            try
            {
                auto bytes = ReadProductFile(c.SourceFile, 64 * 1024 * 1024);
                if (auto error = std::get_if<AssetError>(&bytes))
                    return *error;
                const auto& data = std::get<std::vector<std::byte>>(bytes);
                auto        set = TileSet::Decode(std::string(reinterpret_cast<const char*>(data.data()), data.size()));
                return process(*set, data);
            }
            catch (const std::exception& e)
            {
                return AssetError {AssetErrorCode::InvalidData, c.SourceFile.u8string() + ": " + e.what()};
            }
        }
    } // namespace
    std::variant<SourceInventory, AssetError> TileSetImporter::Inspect(const ImportContext& c) const
    {
        return ReadTiles<SourceInventory>(c, [](const TileSet&, const auto&) { return SourceInventory {}; });
    }
    std::variant<ImportInputs, AssetError> TileSetImporter::DiscoverInputs(const ImportContext& c) const
    {
        return ReadTiles<ImportInputs>(c, [](const TileSet& set, const auto&) {
            ImportInputs inputs;
            if (set.Picture.IsValid())
                inputs.OptionalProducts.emplace(set.Picture, set.Sprite ? AssetType::Sprite : AssetType::Texture);
            return inputs;
        });
    }
    std::variant<ImportResult, AssetError> TileSetImporter::Import(const ImportContext& c) const
    {
        return ReadTiles<ImportResult>(
            c, [&](const TileSet& set, const auto& data) -> std::variant<ImportResult, AssetError> {
                auto ids = AllocateLocalIDs(c.PreviousLocalIDs, {"tile-set:root"});
                if (auto error = std::get_if<AssetError>(&ids))
                    return *error;
                ImportResult out;
                out.LocalIDs = std::get<LocalIDMap>(ids);
                auto local   = out.LocalIDs.at("tile-set:root");
                out.Products.push_back({local, AssetType::TileSet, std::to_string(local) + ".tileset", {}});
                if (set.Picture.IsValid())
                {
                    if (c.ProductBytes.count(set.Picture))
                        out.Products.front().Dependencies.push_back(set.Picture);
                    else
                        out.Warnings.push_back("Missing tile picture " + set.Picture.ToString());
                }
                auto write = WriteProductFile(c.StagingDirectory / out.Products.front().StagedFile, data);
                if (auto error = std::get_if<AssetError>(&write))
                    return *error;
                return out;
            });
    }
} // namespace Kans
