#pragma once
#include "Kans3D/Asset/Importer/AssetImporterBase.h"
namespace Kans
{
    class PointCacheImporter final : public AssetImporterBase
    {
    public:
        bool RequiresProductBytes() const override { return true; }
        uint32_t GetVersion() const override { return 1; }
        std::optional<RootProduct> GetRootProduct(const std::filesystem::path&) const override
        {
            return RootProduct {"geometry:root", AssetType::GeometryCache};
        }
        ImportSettingsSchema GetSettingsSchema() const override;
        std::variant<std::monostate,AssetError> ValidateSettings(const std::map<std::string,std::string>&) const override;
        std::variant<ImportInputs,AssetError> DiscoverInputs(const ImportContext&)const override;
        std::variant<SourceInventory,AssetError> Inspect(const ImportContext&)const override {return SourceInventory{};}
        std::variant<ImportResult,AssetError> Import(const ImportContext&)const override;
    };
    class GeometryCacheImporter final : public AssetImporterBase
    {
    public:
        bool                                      RequiresProductBytes() const override { return false; }
        uint32_t                                  GetVersion() const override { return 1; }
        std::optional<RootProduct> GetRootProduct(const std::filesystem::path&) const override
        {
            return RootProduct {"geometry:root", AssetType::GeometryCache};
        }
        std::variant<SourceInventory, AssetError> Inspect(const ImportContext&) const override;
        std::variant<ImportResult, AssetError>    Import(const ImportContext&) const override;
    };
    class ClothImporter final : public AssetImporterBase
    {
    public:
        inline static constexpr const char*       RootObjectKey = "cloth:root";
        bool                                      RequiresProductBytes() const override { return false; }
        std::variant<ImportInputs, AssetError>    DiscoverInputs(const ImportContext&) const override;
        uint32_t                                  GetVersion() const override { return 1; }
        std::optional<RootProduct> GetRootProduct(const std::filesystem::path&) const override
        {
            return RootProduct {RootObjectKey, AssetType::Cloth};
        }
        std::variant<SourceInventory, AssetError> Inspect(const ImportContext&) const override;
        std::variant<ImportResult, AssetError>    Import(const ImportContext&) const override;
    };
} // namespace Kans
