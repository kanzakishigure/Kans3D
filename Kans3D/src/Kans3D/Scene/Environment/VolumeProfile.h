#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Asset/AssetError.h"
#include "Kans3D/Renderer/Passes/PostProcessSettings.h"
#include "EnvironmentSettings.h"
#include <variant>
#include <map>

namespace Kans
{
    using VolumeValue = std::variant<float, glm::vec2, glm::vec3, bool, int, uint32_t, uint64_t, glm::ivec3, AssetID>;
    struct VolumeParameter
    {
        const char *ID, *Group, *Label;
        size_t Type;
        bool Blendable;
        const char* Choices;
        VolumeValue (*Read)(const PostProcessSettings&, const EnvironmentSettings&);
        void (*Write)(PostProcessSettings&, EnvironmentSettings&, const VolumeValue&);
        float Step = .01f, Lower = 0, Upper = 0;
        const char* Format = "%.3f";
    };
    KANS_API const std::vector<VolumeParameter>& VolumeParameters();
    struct VolumeProfileData
    {
        std::map<size_t, VolumeValue> Overrides;
        std::map<std::string, std::string> Unknown;
        KANS_API void                      Validate();
        void Blend(PostProcessSettings&, EnvironmentSettings&, float weight) const;
    };
    KANS_API std::variant<VolumeProfileData, AssetError> ParseVolumeProfile(const std::string&,
                                                                            bool warnUnknown = true);
    KANS_API std::string SerializeVolumeProfile(const VolumeProfileData&);

    class VolumeProfileAsset final : public Asset
    {
    public:
        explicit VolumeProfileAsset(VolumeProfileData data) : m_Data(std::move(data)) {}
        static AssetType GetStaticType() { return AssetType::VolumeProfile; }
        AssetType GetAssetType() const override { return GetStaticType(); }
        const VolumeProfileData& GetData() const { return m_Data; }

    private:
        VolumeProfileData m_Data;
    };

} // namespace Kans
