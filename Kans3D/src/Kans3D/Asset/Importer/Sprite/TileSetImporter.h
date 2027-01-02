#pragma once
#include "Kans3D/Asset/Importer/AssetImporterBase.h"
namespace Kans
{
    class TileSetImporter final : public AssetImporterBase
    {
    public:
        bool                       RequiresProductBytes() const override { return true; }
        uint32_t                   GetVersion() const override { return 1; }
        std::optional<RootProduct> GetRootProduct(const std::filesystem::path&) const override
        {
            return RootProduct {"tile-set:root", AssetType::TileSet};
        }
        std::variant<ImportInputs, AssetError>    DiscoverInputs(const ImportContext&) const override;
        std::variant<SourceInventory, AssetError> Inspect(const ImportContext&) const override;
        std::variant<ImportResult, AssetError>    Import(const ImportContext&) const override;
    };
} // namespace Kans