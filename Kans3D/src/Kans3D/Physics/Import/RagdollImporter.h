#pragma once
#include "Kans3D/Asset/Importer/AssetImporterBase.h"
namespace Kans
{
    class RagdollImporter final : public AssetImporterBase
    {
    public:
        inline static constexpr const char*       RootObjectKey = "ragdoll:root";
        bool                                      RequiresProductBytes() const override { return false; }
        std::variant<ImportInputs, AssetError>    DiscoverInputs(const ImportContext&) const override;
        uint32_t                                  GetVersion() const override { return 1; }
        std::optional<RootProduct> GetRootProduct(const std::filesystem::path&) const override
        {
            return RootProduct {RootObjectKey, AssetType::Ragdoll};
        }
        std::variant<SourceInventory, AssetError> Inspect(const ImportContext&) const override;
        std::variant<ImportResult, AssetError>    Import(const ImportContext&) const override;
    };
} // namespace Kans
