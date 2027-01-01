#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Core/UUID.h"
#include "Animation.h"
#include "JointLimits.h"
namespace Kans
{
    struct SkinningPose;
    enum class IKRootMode { Pinned, Free };
    struct FullBodyEffector
    {
        std::string Joint;
        IKTarget Target;
        float PositionWeight = 1, RotationWeight = 0;
        int Priority = 0;
        float PullChain = 1;
    };
    struct IKStiffness
    {
        std::string Joint;
        float Rotation = 0;
    };
    struct IKBendHint
    {
        std::string Joint;
        glm::vec3 Axis {1,0,0};
        float Angle = 0; // radians
    };
    struct FullBodySettings
    {
        int Iterations = 8;
        float Tolerance = .001f;
        IKRootMode RootMode = IKRootMode::Pinned;
        float RootStiffness = 0;
        std::vector<IKStiffness> Stiffness;
        std::vector<IKBendHint> Hints;
    };
    struct FullBodyIK
    {
        std::string Root;
        std::vector<FullBodyEffector> Effectors;
        FullBodySettings Settings;
    };
    struct IKResidual
    {
        float Position = 0, Rotation = 0; // metres, radians
        glm::vec3 JointWorld {0}, TargetWorld {0};
        bool Valid = false;
    };
    KANS_API const std::vector<IKResidual>& FullBodyResiduals(const IKComponent&, size_t constraint);
    KANS_API void DrawFullBodyDebug(const IKComponent&, class DebugDraw&, glm::vec4 dim, glm::vec4 warning);
    struct TwistTarget
    {
        std::string Joint;
        float Weight = 1;
    };
    struct TwistDistribution
    {
        std::string Source, Driver; // Empty driver selects Source.
        glm::vec3 Axis {0}; // Zero selects the first rest child.
        bool Remove = true;
        std::vector<TwistTarget> Targets;
    };
    struct IKConstraint
    {
        std::string                       Name;
        bool                              Enabled = true;
        float                             Weight  = 1;
        std::variant<TwoBoneIK, LookAtIK, CopyTransformIK, FootPlacementIK, FullBodyIK, TwistDistribution> Data    = TwoBoneIK {};
    };
    class PhysicsWorld;
    class DebugDraw;
    struct IKEvaluationContext
    {
        PhysicsWorld* Physics      = nullptr;
        double        DeltaTime    = 0; // Nonpositive = stateless preview/seek, clears contact history.
        uint64_t      IgnoreEntity = 0;
        bool          Reset        = false;
    };
    struct IKRuntime;
    struct IKComponent
    {
        std::vector<IKConstraint> Constraints;
        std::vector<IKJointLimit> JointLimits;
        // Optional for standalone models. Otherwise resolved from Animator/the model prefab.
        AssetID                  Skeleton;
        Ref<const SkeletonAsset> SkeletonSource;
        mutable Ref<IKRuntime>   Runtime;
        IKComponent() = default;
        KANS_API              IKComponent(const IKComponent&);
        KANS_API IKComponent& operator=(const IKComponent&);
        IKComponent(IKComponent&&) noexcept            = default;
        IKComponent& operator=(IKComponent&&) noexcept = default;
        void         ImportLegacy(const AnimationControllerData&);
        void         RemapEntities(const std::function<uint64_t(uint64_t)>&);
    };
    struct ShapeKeysComponent
    {
        std::map<std::string, float> Weights;
        AssetID                      Expression, Skeleton;
        Ref<const ExpressionAsset>   ExpressionSource;
        Ref<const SkeletonAsset>     SkeletonSource;
        KANS_API bool                ApplyPreset(const std::string& name, float weight = 1);
    };
    // Per-scene cache for roots without playback. Never serialized or copied.
    struct ModelPoseComponent
    {
        Ref<const SkeletonAsset> SkeletonSource;
        Ref<SkinningPose>        SkinPose;
        AnimationPose            Pose;
        AnimationPose            SpringPose;
        std::vector<UUID>        JointEntities;
        uint64_t                 PoseVersion = 0;
    };
    KANS_API bool operator==(const IKComponent&, const IKComponent&);
    KANS_API bool operator==(const ShapeKeysComponent&, const ShapeKeysComponent&);
    void EvaluateIKConstraints(const SkeletonData&,
                               const IKComponent&,
                               AnimationPose&,
                               const glm::mat4& world,
                               const Animator::IKEntityResolver&,
                               const IKEvaluationContext& = {});
    KANS_API void
    DrawFootPlacementDebug(const IKComponent&, DebugDraw&, glm::vec4 rayColor, glm::vec4 hitColor, glm::vec4 lockColor);
} // namespace Kans
