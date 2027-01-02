#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Animation.h"
namespace Kans
{
    enum class PoseSource
    {
        Swing,
        Twist,
        Rotation,
        Distance,
        Translation,
        Parameter,
        Channel
    };
    enum class PoseTarget
    {
        Shape,
        Material,
        Parameter,
        Rotation,
        Translation
    };
    enum class PoseSolver
    {
        Gaussian,
        Polyharmonic,
        Curve
    };
    struct PoseInput
    {
        PoseSource  Kind = PoseSource::Swing;
        std::string Joint, Other, Driver;
        uint64_t    EntityA = 0, EntityB = 0;
        glm::vec3   Axis {1, 0, 0};
        glm::quat   Reference {1, 0, 0, 0};
        float       Scale = 1, Weight = 1;
    };
    struct PoseOutput
    {
        std::string           Name, Target;
        PoseTarget            Kind = PoseTarget::Shape;
        glm::vec3             Axis {1, 0, 0};
        bool                  Replace = false, Clamp = false;
        float                 Lower = 0, Upper = 1;
        AnimationTrack<float> Curve;
    };
    struct PoseSample
    {
        // Scalar in x or relative unit quaternion xyzw. Angles are degrees.
        std::vector<glm::vec4> Inputs;
        std::vector<float>     Outputs;
    };
    struct PoseDriver
    {
        std::string             Name;
        PoseSolver              Solver = PoseSolver::Gaussian;
        float                   Radius = 1;
        std::vector<PoseInput>  Inputs;
        std::vector<PoseOutput> Outputs;
        std::vector<PoseSample> Samples;
    };
    struct PoseReading
    {
        std::vector<glm::vec4> Inputs;
        std::vector<double>    Weights, Inverse, Kernel, Work;
        std::vector<float>     Outputs;
        std::vector<glm::vec3> Directions;
        bool                   Degenerate = false;
    };
    struct PoseDriverComponent
    {
        std::vector<PoseDriver>  Drivers;
        std::vector<PoseReading> Live;
        std::vector<size_t>      Order, Stack;
        std::string              Warning, EditWarning;
        AnimationPose            DeferredPose, BeforeConstraints;
        bool                     PendingConstraints = false;
        PoseDriverComponent() = default;
        PoseDriverComponent(const PoseDriverComponent& c) : Drivers(c.Drivers) {}
        PoseDriverComponent& operator=(const PoseDriverComponent& c)
        {
            if (this != &c)
                *this = PoseDriverComponent(c);
            return *this;
        }
        PoseDriverComponent(PoseDriverComponent&&) noexcept            = default;
        PoseDriverComponent& operator=(PoseDriverComponent&&) noexcept = default;
        KANS_API bool        Validate();
        void                 Evaluate(const SkeletonData&,
                                      AnimationPose&,
                                      Animator*     player = nullptr,
                                      class Entity* root   = nullptr,
                                      class Scene*  scene  = nullptr);
        void                 RemapEntities(const std::function<uint64_t(uint64_t)>& map)
        {
            for (auto& d : Drivers)
                for (auto& i : d.Inputs)
                {
                    if (i.EntityA)
                        i.EntityA = map(i.EntityA);
                    if (i.EntityB)
                        i.EntityB = map(i.EntityB);
                }
        }
    };
    KANS_API bool operator==(const PoseDriverComponent&, const PoseDriverComponent&);
} // namespace Kans
