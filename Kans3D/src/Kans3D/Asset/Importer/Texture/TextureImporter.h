#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Asset/Importer/AssetImporterBase.h"
namespace Kans
{
    class KANS_TYPE_API TextureImporter final : public AssetImporterBase
    {
    public:
        bool                                   RequiresProductBytes() const override { return true; }
        KANS_API std::variant<ImportInputs, AssetError> DiscoverInputs(const ImportContext&) const override;
        KANS_API ImportSettingsSchema                   GetSettingsSchema() const override;
        KANS_API                                        std::variant<std::monostate, AssetError>
                 ValidateSettings(const std::map<std::string, std::string>&) const override;
        KANS_API std::variant<SourceInventory, AssetError> Inspect(const ImportContext&) const override;
        KANS_API uint32_t                                  GetVersion() const override;
        std::optional<RootProduct> GetRootProduct(const std::filesystem::path&) const override
        {
            return RootProduct {"texture:root", AssetType::Texture};
        }
        KANS_API std::string   GetEnvironmentFingerprint() const override;
        [[nodiscard]] KANS_API std::variant<ImportResult, AssetError>
                               Import(const ImportContext& context) const override;
    };
} // namespace Kans
