#pragma once
#include <filesystem>
#include "Kans3D/Animation/Retarget.h"
namespace Kans
{
    class ComponentUI;
    struct RetargetEditor
    {
        std::filesystem::path            Path;
        RetargetProfileData              Profile;
        AssetID                          Clip;
        std::string                      Joint, Status;
        float                            Time    = 0;
        bool                             Playing = true;
        Ref<const SkeletonAsset>         Source, Target;
        Ref<const AnimationClipAsset>    Motion;
        std::optional<AnimationClipData> Baked;
        void                             Draw(ComponentUI&,
                                              const std::function<void(const std::filesystem::path&)>&,
                                              const std::vector<ClipRetargetSettings>* = nullptr);
    };
} // namespace Kans