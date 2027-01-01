#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Core/UUID.h"
#include "Animation.h"
namespace Kans
{
    struct SkinningPose;
    enum class AnimatorClockSource : uint8_t
    {
        Game,
        Timeline,
        AudioSource
    };
    // Authoring fields are copied/serialized. Evaluation caches are private to each scene instance.
    struct AnimatorComponent
    {
        // Distinguishes component replacements during asynchronous edits. Scene snapshots preserve
        // this identity across Play, but it is neither serialized nor part of authoring equality.
        UUID                                             InstanceID = 0;
        AssetID                                          Skeleton, Controller;
        std::optional<AnimationControllerData>           InlineController;
        bool                                             Enabled = true, ApplyRootMotion = false;
        double                                           Speed = 1;
        AnimatorClockSource                              ClockSource = AnimatorClockSource::Game;
        UUID                                             ClockEntity = 0; // Zero selects this entity.
        AssetID RetargetProfile;
        std::vector<ClipRetargetSettings>                Retargets;
        std::map<std::string, double>                    Parameters;
        Ref<const SkeletonAsset>                         SkeletonSource;
        Ref<const AnimationControllerAsset>              ControllerSource;
        std::map<AssetID, Ref<const AnimationClipAsset>> ClipSources;
        std::map<AssetID, Ref<const ActionAsset>>        ActionSources;
        Ref<Animator>                                    Player;
        Ref<SkinningPose>                                SkinPose;
        std::vector<UUID>                                JointEntities;
        std::vector<AnimationEventOccurrence>            Events; // Current update; references retained clip data.
        AnimationPose                                    PreviewPose;
        AnimationPose                                    SpringPose;
        uint64_t                                         PoseVersion = 0;
        uint64_t                                         LastSpringDiscontinuity = 0;
        std::optional<AssetError>                        LastError;
        // Local Z offsets in degrees, owned by the evaluating timeline.
        std::map<std::string, float> SpriteTurns;
        AnimatorComponent() = default;
        KANS_API                    AnimatorComponent(const AnimatorComponent&);
        KANS_API AnimatorComponent& operator=(const AnimatorComponent&);
        AnimatorComponent(AnimatorComponent&&) noexcept            = default;
        AnimatorComponent& operator=(AnimatorComponent&&) noexcept = default;
    };
    KANS_API bool operator==(const AnimatorComponent&, const AnimatorComponent&);
} // namespace Kans
