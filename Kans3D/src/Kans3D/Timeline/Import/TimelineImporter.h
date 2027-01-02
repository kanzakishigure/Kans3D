#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Asset/Importer/AssetImporterBase.h"
namespace Kans
{
    struct TimelineData;
    class TimelineImporter final : public AssetImporterBase
    {
    public:
        static constexpr size_t                   SourceBytes = 1024 * 1024;
        static KANS_API std::string  SerializeSource(const TimelineData& data);
        static KANS_API ImportInputs Inputs(const TimelineData& data);
        static KANS_API std::optional<AssetError> CheckTrim(const TimelineData& data, AssetID clip, double duration);
        inline static constexpr const char*       RootObjectKey = "timeline:root";
        bool                                      RequiresProductBytes() const override { return true; }
        std::variant<ImportInputs, AssetError>    DiscoverInputs(const ImportContext&) const override;
        uint32_t                                  GetVersion() const override { return 6; }
        std::optional<RootProduct> GetRootProduct(const std::filesystem::path&) const override
        {
            return RootProduct {RootObjectKey, AssetType::Timeline};
        }
        std::variant<SourceInventory, AssetError> Inspect(const ImportContext&) const override;
        std::variant<ImportResult, AssetError>    Import(const ImportContext&) const override;
    };
} // namespace Kans
