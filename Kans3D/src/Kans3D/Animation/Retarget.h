#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Animation.h"
namespace Kans
{
    struct RetargetChain
    {
        std::string Name, Start, End;
    };
    enum class RetargetFK
    {
        Interpolated,
        OneToOne,
        None
    };
    struct ChainMapping
    {
        std::string Source, Target;
        RetargetFK  Mode  = RetargetFK::Interpolated;
        bool        IK    = false;
        float       Blend = 0;
    };
    struct RetargetRig
    {
        AssetID                    Skeleton;
        std::string                Root, Pelvis;
        std::vector<RetargetChain> Chains;
    };
    struct RetargetProfileData
    {
        RetargetRig                        Source, Target;
        std::vector<ChainMapping>          Maps;
        std::map<std::string, std::string> Joints;
        std::map<std::string, glm::quat>   Pose;
        float                              HeightRatio = 0;
        glm::vec3                          Scale {1};
    };
    class RetargetProfileAsset final : public Asset
    {
        RetargetProfileData Data;

    public:
        explicit RetargetProfileAsset(RetargetProfileData p) : Data(std::move(p)) {}
        static AssetType GetStaticType() { return AssetType::RetargetProfile; }
        AssetType        GetAssetType() const override { return GetStaticType(); }
        const auto&      GetData() const { return Data; }
    };
    KANS_API std::string SerializeRetargetProfile(const RetargetProfileData&);
    KANS_API std::variant<RetargetProfileData, AssetError> ParseRetargetProfile(const std::string&);
    KANS_API std::vector<std::string> AutoMap(RetargetProfileData&, const SkeletonData&, const SkeletonData&);
    KANS_API void                     MirrorOffset(RetargetProfileData&, const SkeletonData&, const std::string&);
    KANS_API AnimationClipData        BakeRetarget(const RetargetProfileData&,
                                                   const SkeletonData&,
                                                   const SkeletonData&,
                                                   const AnimationClipData&,
                                                   const AnimationNameMapping& = {},
                                                   const ClipRetargetSettings* = nullptr);
} // namespace Kans
