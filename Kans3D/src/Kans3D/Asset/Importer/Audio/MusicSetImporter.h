#pragma once
#include "Kans3D/Asset/Importer/AssetImporterBase.h"

namespace Kans
{
    class MusicSetImporter final : public AssetImporterBase
    {
    public:
        static constexpr const char*           RootObjectKey = "music-set:root";
        bool                                   RequiresProductBytes() const override { return true; }
        uint32_t                               GetVersion() const override { return 1; }
        std::optional<RootProduct> GetRootProduct(const std::filesystem::path&) const override
        {
            return RootProduct {RootObjectKey, AssetType::MusicSet};
        }
        std::variant<ImportInputs, AssetError> DiscoverInputs(const ImportContext&) const override;
        std::variant<ImportResult, AssetError> Import(const ImportContext&) const override;
    };
} // namespace Kans
