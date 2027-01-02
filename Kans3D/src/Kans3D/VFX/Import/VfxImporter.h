#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Asset/Importer/AssetImporterBase.h"
#include "Kans3D/Asset/Runtime/MaterialShaderInterface.h"
namespace Kans
{
    KANS_API AssetType VfxReferenceType(const std::string& key, const std::string& kind);
    class VfxImporter final : public AssetImporterBase
    {
    public:
        std::string GetEnvironmentFingerprint() const override { return GetEngineShaderDigest(); }
        uint32_t                                  GetVersion() const override { return 5; }
        std::optional<RootProduct> GetRootProduct(const std::filesystem::path& file) const override
        {
            const auto extension = file.extension();
            if (extension == ".vfxfield")
                return RootProduct {"vectorfield:root", AssetType::VectorField};
            if (extension == ".vfxsystem")
                return RootProduct {"vfxsystem:root", AssetType::VfxSystem};
            if (extension == ".vfxemitter")
                return RootProduct {"vfxemitter:root", AssetType::VfxEmitter};
            return RootProduct {"vfxmodule:root", AssetType::VfxModule};
        }
        bool                                      RequiresProductBytes() const override { return true; }
        std::variant<ImportInputs, AssetError>    DiscoverInputs(const ImportContext&) const override;
        std::variant<SourceInventory, AssetError> Inspect(const ImportContext&) const override;
        std::variant<ImportResult, AssetError>    Import(const ImportContext&) const override;
    };
} // namespace Kans
