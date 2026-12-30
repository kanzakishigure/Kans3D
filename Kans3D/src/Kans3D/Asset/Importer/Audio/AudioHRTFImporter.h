#pragma once

#include "Kans3D/Asset/Importer/AssetImporterBase.h"

namespace Kans
{
    class AudioHRTFImporter final : public AssetImporterBase
    {
    public:
        static constexpr const char* RootObjectKey = "audio-hrtf:root";
        uint32_t                     GetVersion() const override { return 1; }
        std::optional<RootProduct> GetRootProduct(const std::filesystem::path&) const override
        {
            return RootProduct {RootObjectKey, AssetType::AudioHRTF};
        }
        ImportSettingsSchema         GetSettingsSchema() const override;
        std::variant<std::monostate, AssetError>
        ValidateSettings(const std::map<std::string, std::string>& settings) const override;
        std::variant<ImportResult, AssetError> Import(const ImportContext&) const override;
    };
} // namespace Kans
