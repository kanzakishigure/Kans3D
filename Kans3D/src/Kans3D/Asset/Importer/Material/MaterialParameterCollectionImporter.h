#pragma once
#include "Kans3D/Asset/Importer/AssetImporterBase.h"

namespace Kans
{
    class MaterialParameterCollectionImporter final : public AssetImporterBase
    {
    public:
        static constexpr const char*           RootObjectKey = "material-parameters:root";
        uint32_t                               GetVersion() const override { return 1; }
        std::optional<RootProduct> GetRootProduct(const std::filesystem::path&) const override
        {
            return RootProduct {RootObjectKey, AssetType::MaterialParameterCollection};
        }
        std::variant<ImportResult, AssetError> Import(const ImportContext&) const override;
    };
} // namespace Kans
