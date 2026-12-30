#pragma once
#include <string_view>
#include "Kans3D/Asset/Runtime/MaterialShaderInterface.h"
#include "Kans3D/Asset/Runtime/ShaderData.h"
#include "Kans3D/Asset/Importer/AssetImporterBase.h"
namespace Kans
{
    std::string CheckStandardSurface();
    SourceAssetID PluginShaderSourceID(const std::string& includeName);
    // Engine-owned sources use the same compiler and Product validation as project sources.
    std::variant<ShaderData, AssetError> CompileEmbeddedShaderProgram(const std::string& manifest,
                                                                      const std::map<std::string, std::string>& stages,
                                                                      std::string_view profileName = {});
    // Compiles GLSL stages (.vert/.frag/.comp) or a .shaderprog stage list to a
    // SPIR-V Shader Product. Quoted includes are relative and resolved inside the
    // asset root; <Kans3D/...> includes are engine headers (MaterialShaderInterface.h).
    class ShaderImporter final : public AssetImporterBase
    {
    public:
        std::string GetEnvironmentFingerprint() const override { return GetEngineShaderDigest(); }
        // Registered shader text and the explicit engine contract version also participate in the fingerprint.
        uint32_t                   GetVersion() const override { return 24; }
        std::optional<RootProduct> GetRootProduct(const std::filesystem::path&) const override
        {
            return RootProduct {"shader:root", AssetType::Shader};
        }
        [[nodiscard]] std::variant<ImportInputs, AssetError>
        DiscoverInputs(const ImportContext& context) const override;
        [[nodiscard]] std::variant<ImportResult, AssetError> Import(const ImportContext& context) const override;
    };
} // namespace Kans
