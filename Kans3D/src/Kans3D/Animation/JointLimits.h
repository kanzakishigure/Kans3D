#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "AnimationData.h"

namespace Kans
{
    enum class IKLimitMode { SwingTwist, PerAxis };
    enum class IKAxisMode { Free, Limited, Locked };
    struct IKAxisLimit
    {
        IKAxisMode Mode = IKAxisMode::Free;
        float Minimum = -glm::pi<float>(), Maximum = glm::pi<float>();
        bool operator==(const IKAxisLimit& b) const
        {
            return Mode == b.Mode && Minimum == b.Minimum && Maximum == b.Maximum;
        }
    };
    struct IKJointLimit
    {
        std::string Joint;
        bool Enabled = true;
        glm::quat ReferenceRotation {1,0,0,0};
        IKLimitMode Mode = IKLimitMode::SwingTwist;
        // Absent means use the first rest child, falling back to +Y.
        std::optional<glm::vec3> TwistAxis;
        glm::vec2 Swing {glm::pi<float>()};
        float TwistMinimum = -glm::pi<float>(), TwistMaximum = glm::pi<float>();
        std::array<IKAxisLimit,3> Axes {};
        bool operator==(const IKJointLimit&) const;
    };
    KANS_API bool ValidateJointLimit(IKJointLimit&);
    KANS_API glm::vec3 RestChildDirection(const SkeletonData&, int joint);
    KANS_API glm::vec3 SwingBasis(glm::vec3 axis);
    // Angles in radians. Supply the rest child direction for automatic axes.
    glm::quat LimitRotation(const IKJointLimit&, glm::quat rest, glm::quat input,
                            glm::vec3 child = {0,1,0});

    struct AnimationPose;
    struct IKLimitBinding
    {
        const IKJointLimit* Limit = nullptr;
        glm::vec3 Child {0,1,0};
        bool Written = false;
        void Apply(const SkeletonData&, AnimationPose&, int joint);
    };
}
