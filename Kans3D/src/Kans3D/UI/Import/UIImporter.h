#pragma once
#include <functional>
#include "Kans3D/Asset/Importer/AssetImporterBase.h"
namespace Kans
{
    class UIImporter final : public AssetImporterBase
    {
    public:
        inline static constexpr const char*       RootObjectKey = "ui:root";
        uint32_t                                  GetVersion() const override { return 5; }
        std::optional<RootProduct> GetRootProduct(const std::filesystem::path&) const override
        {
            return RootProduct {RootObjectKey, AssetType::UI};
        }
        bool                                      RequiresProductBytes() const override { return true; }
        std::variant<SourceInventory, AssetError> Inspect(const ImportContext&) const override;
        using SourcePath = std::function<std::filesystem::path(SourceAssetID)>;
        std::variant<ImportInputs, AssetError>    DiscoverInputs(const ImportContext&) const override;
        std::variant<ImportInputs, AssetError>    DiscoverInputs(const ImportContext&, const SourcePath&) const;
        std::variant<ImportResult, AssetError>    Import(const ImportContext&) const override;
    };
    class StringTableImporter final : public AssetImporterBase
    {
    public:
        inline static constexpr const char* RootObjectKey = "strings:root";
        uint32_t GetVersion() const override { return 1; }
        std::optional<RootProduct> GetRootProduct(const std::filesystem::path&) const override
        {
            return RootProduct {RootObjectKey, AssetType::StringTable};
        }
        std::variant<SourceInventory, AssetError> Inspect(const ImportContext&) const override;
        std::variant<ImportResult, AssetError> Import(const ImportContext&) const override;
    };
    class UIStyleImporter final : public AssetImporterBase
    {
    public:
        inline static constexpr const char*       RootObjectKey = "uistyle:root";
        uint32_t                                  GetVersion() const override { return 2; }
        std::optional<RootProduct> GetRootProduct(const std::filesystem::path&) const override
        {
            return RootProduct {RootObjectKey, AssetType::UIStyle};
        }
        std::variant<SourceInventory, AssetError> Inspect(const ImportContext&) const override;
        std::variant<ImportInputs, AssetError>    DiscoverInputs(const ImportContext&) const override;
        std::variant<ImportResult, AssetError>    Import(const ImportContext&) const override;
    };
} // namespace Kans
