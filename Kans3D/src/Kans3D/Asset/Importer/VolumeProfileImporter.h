#pragma once
#include "AssetImporterBase.h"

namespace Kans
{
    class VolumeProfileImporter final : public AssetImporterBase
    {
    public:
        static constexpr const char*           RootObjectKey = "volume-profile:root";
        uint32_t                               GetVersion() const override { return 1; }
        std::variant<ImportInputs, AssetError> DiscoverInputs(const ImportContext&) const override;
        std::variant<ImportResult, AssetError> Import(const ImportContext&) const override;
    };
} // namespace Kans
