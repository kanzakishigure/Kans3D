#pragma once
#include "Kans3D/Asset/Runtime/MaterialShaderInterface.h"
#include "Kans3D/Asset/Importer/AssetImporterBase.h"
#include "MaterialSource.h"
namespace Kans
{
    // Imports a `.material` source (MaterialSource.h) to a KMAT Product.
    class MaterialImporter final : public AssetImporterBase
    {
    public:
        std::string GetEnvironmentFingerprint() const override { return GetEngineShaderDigest(); }
        inline static constexpr const char*    RootObjectKey = "material:root";
        uint32_t                               GetVersion() const override { return 10; }
        std::optional<RootProduct> GetRootProduct(const std::filesystem::path&) const override
        {
            return RootProduct {RootObjectKey, AssetType::Material};
        }
        bool                                   RequiresProductBytes() const override { return true; }
        std::variant<ImportInputs, AssetError> DiscoverInputs(const ImportContext& context) const override;
        std::variant<ImportResult, AssetError> Import(const ImportContext& context) const override;
    };
} // namespace Kans
