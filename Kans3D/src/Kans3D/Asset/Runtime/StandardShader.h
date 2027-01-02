#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "ModelData.h"
#include "ShaderData.h"

namespace Kans
{
    enum StandardFeature : uint8_t
    {
        StandardCoat = 1, StandardSheen = 2, StandardTransmission = 4, StandardDetail = 8,
        StandardSubsurface = 16, StandardAll = 31
    };

    // Maps modulate these weights. A texture alone cannot activate a zero weight.
    inline uint8_t StandardParameterFeature(std::string_view name, const float* value = nullptr)
    {
        if (!value)
        {
            if (name.substr(0, 9) == "Clearcoat") return StandardCoat;
            if (name.substr(0, 5) == "Sheen") return StandardSheen;
            if (name.substr(0, 12) == "Transmission") return StandardTransmission;
            if (name.substr(0, 10) == "Subsurface") return StandardSubsurface;
            if (name.substr(0, 6) == "Detail") return StandardDetail;
        }
        else if (name == "ClearcoatStrength" && value[0] > 0) return StandardCoat;
        else if (name == "SheenColor" && (value[0] > 0 || value[1] > 0 || value[2] > 0)) return StandardSheen;
        else if (name == "TransmissionEnabled" && value[0] >= .5f) return StandardTransmission;
        else if (name == "SubsurfaceWeight" && value[0] > 0) return StandardSubsurface;
        else if (name == "DetailNormalStrength" && value[0] > 0) return StandardDetail;
        return 0;
    }

    // Reserved engine identity, never a project dependency or file.
    [[nodiscard]] KANS_API AssetID             StandardShaderID();
    [[nodiscard]] AssetID                      RibbonBlendMaterialID();
    [[nodiscard]] KANS_API AssetID             SpriteLitMaterialID();
    [[nodiscard]] KANS_API AssetID             SpriteUnlitMaterialID();
    [[nodiscard]] KANS_API Ref<const MaterialDataAsset> GetSpriteMaterialAsset(AssetID id);
    [[nodiscard]] KANS_API const char*         SpriteMaterialError(MaterialAlphaMode mode, const ShaderData& shader);
    [[nodiscard]] KANS_API AssetID             SixWaySmokeShaderID();
    [[nodiscard]] KANS_API AssetID             SixWaySmokeMaterialID();
    [[nodiscard]] Ref<const MaterialDataAsset> GetSixWaySmokeMaterialAsset();
    [[nodiscard]] KANS_API bool                IsStandardShader(AssetID id);
    [[nodiscard]] KANS_API bool                IsBuiltinAsset(AssetID id);
    // Compiled and reflected once on the CPU; requires no graphics context.
    [[nodiscard]] KANS_API const ShaderData& GetStandardShader(bool particle = false, bool volume = false);
    [[nodiscard]] Ref<const ShaderDataAsset> GetStandardShaderAsset();
    // Kans3D/SixWaySmoke has its own schema; mesh use evaluates lighting per pixel.
    [[nodiscard]] const ShaderData&          GetSixWaySmokeShader(bool particle = false, bool volume = false);
    [[nodiscard]] Ref<const ShaderDataAsset> GetSixWaySmokeShaderAsset();
    // Adapts pre-recipe KMAT materials and imported semantic texture bindings.
    [[nodiscard]] std::variant<MaterialData, AssetError>
    ResolveStandardMaterial(const MaterialData& legacy, std::optional<std::array<float, 3>> emissive = std::nullopt);
} // namespace Kans
