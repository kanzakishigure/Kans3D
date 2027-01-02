#pragma once
#include "Kans3D/Asset/Importer/AssetImporterBase.h"

namespace Kans
{
    class AudioEventImporter final : public AssetImporterBase
    {
    public:
        static constexpr const char*           RootObjectKey = "audio-event:root";
        uint32_t                               GetVersion() const override { return 4; }
        std::optional<RootProduct> GetRootProduct(const std::filesystem::path&) const override
        {
            return RootProduct {RootObjectKey, AssetType::AudioEvent};
        }
        std::variant<ImportInputs, AssetError> DiscoverInputs(const ImportContext&) const override;
        std::variant<ImportResult, AssetError> Import(const ImportContext&) const override;
    };
} // namespace Kans
