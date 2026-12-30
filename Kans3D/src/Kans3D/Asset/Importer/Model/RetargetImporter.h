#pragma once
#include "Kans3D/Asset/Importer/AssetImporterBase.h"

namespace Kans
{
    class RetargetImporter final : public AssetImporterBase
    {
    public:
        static constexpr const char*           RootObjectKey = "retarget:root";
        uint32_t                               GetVersion() const override { return 1; }
        std::optional<RootProduct> GetRootProduct(const std::filesystem::path& file) const override
        {
            if (file.extension() == ".animclip")
                return RootProduct {"clip:root", AssetType::AnimationClip};
            return RootProduct {RootObjectKey, AssetType::RetargetProfile};
        }
        std::variant<ImportInputs, AssetError> DiscoverInputs(const ImportContext&) const override;
        std::variant<ImportResult, AssetError> Import(const ImportContext&) const override;
    };
} // namespace Kans
