#include "kspch.h"
#include "DeformationComponents.h"
#include "Kans3D/Renderer/Drawing/DebugDraw.h"
#include "FootPlacement.h"
namespace Kans
{
    bool IKJointLimit::operator==(const IKJointLimit& b) const
    {
        return Joint == b.Joint && Enabled == b.Enabled && ReferenceRotation == b.ReferenceRotation && Mode == b.Mode &&
               TwistAxis == b.TwistAxis && Swing == b.Swing && TwistMinimum == b.TwistMinimum &&
               TwistMaximum == b.TwistMaximum && Axes == b.Axes;
    }

    bool ValidateJointLimit(IKJointLimit& l)
    {
        const auto      before = l;
        constexpr float pi     = glm::pi<float>();
        auto            angle  = [](float value, float lower) {
            return std::isfinite(value) ? std::clamp(value, lower, glm::pi<float>()) : 0.f;
        };
        auto range = [&](float& lower, float& upper) {
            lower = angle(lower, -pi);
            upper = angle(upper, -pi);
            if (lower > upper)
                std::swap(lower, upper);
        };
        range(l.TwistMinimum, l.TwistMaximum);
        for (auto& axis : l.Axes)
        {
            range(axis.Minimum, axis.Maximum);
            if (unsigned(axis.Mode) > 2)
                axis.Mode = IKAxisMode::Free;
        }
        if (unsigned(l.Mode) > 1)
            l.Mode = IKLimitMode::SwingTwist;
        for (int i = 0; i < 2; ++i)
            l.Swing[i] = angle(l.Swing[i], 0);
        auto unit = [](auto& value, auto fallback) {
            float length = glm::length(value);
            if (!std::isfinite(length) || length < 1e-7f)
                value = fallback;
            else if (std::abs(length - 1) > 1e-6f)
                value /= length;
        };
        if (l.TwistAxis)
            unit(*l.TwistAxis, glm::vec3(0, 1, 0));
        unit(l.ReferenceRotation, glm::quat(1, 0, 0, 0));
        return !(before == l);
    }

    glm::vec3 RestChildDirection(const SkeletonData& skeleton, int joint)
    {
        for (const auto& j : skeleton.Joints)
            if (joint >= 0 && j.Parent == joint)
            {
                const auto v = j.RestLocal.Translation;
                if (glm::length(v) > 1e-7f)
                    return glm::normalize(v);
                break;
            }
        return {0, 1, 0};
    }

    glm::vec3 SwingBasis(glm::vec3 axis)
    {
        glm::vec3 seed = std::abs(axis.x) < .9f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0);
        return glm::normalize(seed - axis * glm::dot(axis, seed));
    }

    namespace
    {
        // Wrap about the interval midpoint. The opposite point is equidistant from both ends.
        float LimitAngle(float value, float lower, float upper)
        {
            if (value >= lower && value <= upper)
                return value;
            float center = (lower + upper) * .5f;
            return std::clamp(center + std::remainder(value - center, glm::two_pi<float>()), lower, upper);
        }

        // Nearest point in the swing rotation-vector plane. The Lagrange multiplier
        // decreases the squared ellipse norm monotonically, including very thin cones.
        glm::vec2 ProjectSwing(glm::vec2 p, glm::vec2 radius)
        {
            if (radius.x == 0 || radius.y == 0)
                return glm::clamp(p, -radius, radius);
            if (glm::dot(p / radius, p / radius) <= 1)
                return p;
            if (radius.x == radius.y)
                return glm::normalize(p) * radius.x;
            glm::vec2 square = radius * radius;
            float     low = 0, high = glm::length(p * radius);
            for (int i = 0; i < 40; ++i)
            {
                float t = (low + high) * .5f;
                auto  v = p * radius / (square + t);
                if (glm::dot(v, v) > 1)
                    low = t;
                else
                    high = t;
            }
            return p * square / (square + high);
        }
    } // namespace

    glm::quat LimitRotation(const IKJointLimit& l, glm::quat rest, glm::quat input, glm::vec3 child)
    {
        if (!l.Enabled)
            return input;
        const auto frame = rest * l.ReferenceRotation;
        auto       q     = glm::normalize(glm::inverse(frame) * input * l.ReferenceRotation);
        if (q.w < 0)
            q = -q;
        if (l.Mode == IKLimitMode::PerAxis)
        {
            // GLM XYZ (Rz Ry Rx), principal Y in [-pi/2,pi/2]. X and Z
            // become coupled at gimbal lock, where Euler branches are singular.
            auto angles = glm::eulerAngles(q);
            // A pure Y hinge uses the equivalent (0, y, 0) branch through
            // +/-90 degrees, so it retains its full authored travel.
            if (l.Axes[0].Mode == IKAxisMode::Locked && l.Axes[2].Mode == IKAxisMode::Locked &&
                std::abs(q.x) + std::abs(q.z) < 1e-6f)
                angles = {0, 2 * std::atan2(q.y, q.w), 0};
            auto result = angles;
            for (int i = 0; i < 3; ++i)
            {
                const auto& a = l.Axes[i];
                if (a.Mode == IKAxisMode::Locked)
                    result[i] = 0;
                else if (a.Mode == IKAxisMode::Limited)
                    result[i] = LimitAngle(angles[i], a.Minimum, a.Maximum);
            }
            if (glm::all(glm::lessThanEqual(glm::abs(result - angles), glm::vec3(1e-7f))))
                return input;
            q = glm::quat(result);
        }
        else
        {
            const auto axis = l.TwistAxis.value_or(child);
            const auto u = SwingBasis(axis), v = glm::cross(axis, u);
            // At a 180-degree swing the twist is undefined. Choose zero.
            float     d     = glm::dot(glm::vec3(q.x, q.y, q.z), axis);
            float     angle = std::abs(d) + q.w < 1e-7f ? 0.f : 2 * std::atan2(d, q.w);
            auto      swing = q * glm::angleAxis(-angle, axis);
            glm::vec2 p(glm::dot(glm::vec3(swing.x, swing.y, swing.z), u),
                        glm::dot(glm::vec3(swing.x, swing.y, swing.z), v));
            float     length = glm::length(p);
            if (length > 0)
                p *= 2 * std::atan2(length, std::abs(swing.w)) / length;
            auto  point = ProjectSwing(p, l.Swing);
            float twist = LimitAngle(angle, l.TwistMinimum, l.TwistMaximum);
            if (point == p && twist == angle)
                return input;
            length = glm::length(point);
            swing  = length > 0 ? glm::angleAxis(length, (u * point.x + v * point.y) / length) : glm::quat(1, 0, 0, 0);
            q      = swing * glm::angleAxis(twist, axis);
        }
        auto output = glm::normalize(frame * q * glm::inverse(l.ReferenceRotation));
        return glm::dot(output, input) < 0 ? -output : output;
    }

    void IKLimitBinding::Apply(const SkeletonData& skeleton, AnimationPose& pose, int joint)
    {
        Written = true;
        if (Limit)
        {
            auto& rotation = pose.Local[joint].Rotation;
            rotation       = LimitRotation(*Limit, skeleton.Joints[joint].RestLocal.Rotation, rotation, Child);
        }
    }

    namespace
    {
        bool Same(const IKTarget& a, const IKTarget& b)
        {
            return a.Entity == b.Entity && a.Position == b.Position && a.Rotation == b.Rotation && a.Joint == b.Joint;
        }
        bool Same(const TwoBoneIK& a, const TwoBoneIK& b)
        {
            return a.Root == b.Root && a.Middle == b.Middle && a.End == b.End && Same(a.Target, b.Target) &&
                   a.PoleEntity == b.PoleEntity && a.PoleDirection == b.PoleDirection && a.Weight == b.Weight &&
                   a.RotationWeight == b.RotationWeight && a.Stretch == b.Stretch && a.Planar == b.Planar &&
                   a.FlipBend == b.FlipBend;
        }
        bool Same(const LookAtIK& a, const LookAtIK& b)
        {
            if (!Same(a.Target, b.Target) || a.WorldUp != b.WorldUp || a.Weight != b.Weight ||
                a.AngleLimit != b.AngleLimit || a.Bones.size() != b.Bones.size())
                return false;
            for (size_t i = 0; i < a.Bones.size(); ++i)
            {
                const auto& x = a.Bones[i];
                const auto& y = b.Bones[i];
                if (x.Joint != y.Joint || x.Weight != y.Weight || x.Forward != y.Forward || x.Up != y.Up ||
                    x.AimChild != y.AimChild)
                    return false;
            }
            return true;
        }
        bool Same(const CopyTransformIK& a, const CopyTransformIK& b)
        {
            return a.Source == b.Source && a.Joint == b.Joint && a.CopyRotation == b.CopyRotation &&
                   a.CopyLocation == b.CopyLocation && a.WorldSpace == b.WorldSpace && a.Weight == b.Weight;
        }
        bool Same(const FootPlacementIK& a, const FootPlacementIK& b)
        {
            return a.Legs.size() == b.Legs.size() && a.Pelvis == b.Pelvis && a.GroundLayerMask == b.GroundLayerMask &&
                   a.RayStartHeight == b.RayStartHeight && a.MaxStepDown == b.MaxStepDown &&
                   a.ContactBand == b.ContactBand && a.PelvisAdjustSpeed == b.PelvisAdjustSpeed &&
                   a.PelvisMaxLower == b.PelvisMaxLower && a.PelvisMaxRaise == b.PelvisMaxRaise &&
                   a.RotationWeight == b.RotationWeight && a.RotationLimit == b.RotationLimit &&
                   a.Locking == b.Locking && a.LockYaw == b.LockYaw && a.LockSpeed == b.LockSpeed &&
                   a.LockMaxDistance == b.LockMaxDistance && a.ContactSource == b.ContactSource &&
                   a.TrackMaxReach == b.TrackMaxReach && a.ReleaseTime == b.ReleaseTime && a.Weight == b.Weight &&
                   std::equal(a.Legs.begin(), a.Legs.end(), b.Legs.begin(), [](const auto& x, const auto& y) {
                       return x.Hip == y.Hip && x.Knee == y.Knee && x.Ankle == y.Ankle && x.Toe == y.Toe &&
                              x.DrivenConstraint == y.DrivenConstraint && x.FootHeight == y.FootHeight &&
                              x.FootLength == y.FootLength && x.PoleEntity == y.PoleEntity &&
                              x.PoleDirection == y.PoleDirection && x.LockWeight == y.LockWeight;
                   });
        }
        bool Same(const TwistDistribution& a, const TwistDistribution& b)
        {
            return a.Source == b.Source && a.Driver == b.Driver && a.Axis == b.Axis && a.Remove == b.Remove &&
                   std::equal(
                       a.Targets.begin(), a.Targets.end(), b.Targets.begin(), b.Targets.end(), [](auto& x, auto& y) {
                           return x.Joint == y.Joint && x.Weight == y.Weight;
                       });
        }

        void Distribute(const SkeletonData&      s,
                        AnimationPose&           pose,
                        const TwistDistribution& t,
                        float                    weight,
                        IKLimitBinding*          limits)
        {
            int source = s.FindJoint(t.Source), driver = t.Driver.empty() ? source : s.FindJoint(t.Driver);
            if (source < 0 || driver < 0)
                return;
            auto axis = glm::length(t.Axis) > 1e-6f ? glm::normalize(t.Axis) : RestChildDirection(s, source);
            // Express the source axis in the driver's rest frame.
            auto frame = [&](int j) {
                glm::quat q(1, 0, 0, 0);
                for (; j >= 0; j = s.Joints[j].Parent)
                    q = s.Joints[j].RestLocal.Rotation * q;
                return q;
            };
            if (driver != source)
                axis = glm::inverse(frame(driver)) * frame(source) * axis;
            auto angle = [](glm::quat q, glm::vec3 a) {
                float p = glm::dot(glm::vec3(q.x, q.y, q.z), a);
                return p * p + q.w * q.w < 1e-12f ? 0.f :
                                                    std::remainder(2.f * std::atan2(p, q.w), glm::two_pi<float>());
            };
            auto& rotation = pose.Local[driver].Rotation;
            float twist    = angle(glm::inverse(s.Joints[driver].RestLocal.Rotation) * rotation, axis);
            float sum = 0, applied = 0;
            for (auto& e : t.Targets)
            {
                int j = s.FindJoint(e.Joint);
                if (j >= 0 && j != driver && e.Weight > 0)
                    sum += std::min(1.f, e.Weight);
            }
            for (auto& e : t.Targets)
            {
                int j = s.FindJoint(e.Joint);
                if (j < 0 || j == driver || !(e.Weight > 0))
                    continue;
                auto  a      = RestChildDirection(s, j);
                auto& q      = pose.Local[j].Rotation;
                auto  before = q;
                float share  = twist * weight * std::min(1.f, e.Weight) / std::max(1.f, sum);
                q            = q * glm::angleAxis(share, a);
                if (limits)
                    limits[j].Apply(s, pose, j);
                // Return any angle rejected by the target limit to the driver.
                applied += angle(glm::inverse(before) * q, a);
            }
            if (t.Remove && applied != 0)
                rotation = rotation * glm::angleAxis(-applied, axis);
        }

        bool Same(const FullBodyIK& a, const FullBodyIK& b)
        {
            const auto& x = a.Settings;
            const auto& y = b.Settings;
            return a.Root == b.Root && x.Iterations == y.Iterations && x.Tolerance == y.Tolerance &&
                   x.RootMode == y.RootMode && x.RootStiffness == y.RootStiffness &&
                   std::equal(x.Stiffness.begin(),
                              x.Stiffness.end(),
                              y.Stiffness.begin(),
                              y.Stiffness.end(),
                              [](auto& l, auto& r) { return l.Joint == r.Joint && l.Rotation == r.Rotation; }) &&
                   std::equal(
                       x.Hints.begin(),
                       x.Hints.end(),
                       y.Hints.begin(),
                       y.Hints.end(),
                       [](auto& l, auto& r) { return l.Joint == r.Joint && l.Axis == r.Axis && l.Angle == r.Angle; }) &&
                   std::equal(a.Effectors.begin(),
                              a.Effectors.end(),
                              b.Effectors.begin(),
                              b.Effectors.end(),
                              [](auto& l, auto& r) {
                                  return l.Joint == r.Joint && Same(l.Target, r.Target) &&
                                         l.PositionWeight == r.PositionWeight && l.RotationWeight == r.RotationWeight &&
                                         l.Priority == r.Priority && l.PullChain == r.PullChain;
                              });
        }
        bool Same(const std::vector<IKConstraint>& a, const std::vector<IKConstraint>& b, bool preparing = false)
        {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
            {
                const auto& x = a[i];
                const auto& y = b[i];
                // Body goals and weights are read live and have no prepared Animator state.
                if (preparing && std::holds_alternative<FullBodyIK>(x.Data) && x.Data.index() == y.Data.index())
                    continue;
                if (x.Name != y.Name || x.Enabled != y.Enabled || x.Weight != y.Weight ||
                    x.Data.index() != y.Data.index())
                    return false;
                if (!std::visit(
                        [&](const auto& data) { return Same(data, std::get<std::decay_t<decltype(data)>>(y.Data)); },
                        x.Data))
                    return false;
            }
            return true;
        }
    } // namespace
#include "FullBodyIK.inl"
    struct IKRuntime
    {
        struct TargetOverrides
        {
            TwoBoneIK Limb;
            IKTarget  Aim;
            bool      HasLimb = false, HasAim = false;
        };

        const SkeletonData*         Skeleton = nullptr;
        std::vector<BodySolver> Bodies;
        std::vector<IKConstraint>   Constraints;
        std::vector<Animator>       Solvers;
        std::vector<JointTransform> Before;
        AnimationPose                      Animated, SceneInput;
        std::vector<FootPlacementState>    Feet;
        std::vector<std::vector<Animator>> LegSolvers;
        std::vector<IKJointLimit>              Limits;
        std::vector<IKLimitBinding>            Bindings;
        std::map<std::string, TargetOverrides> Targets;
    };
    IKComponent::IKComponent(const IKComponent& c) :
        Constraints(c.Constraints), JointLimits(c.JointLimits), Skeleton(c.Skeleton), SkeletonSource(c.SkeletonSource)
    {}
    IKComponent& IKComponent::operator=(const IKComponent& c)
    {
        if (this != &c)
        {
            IKComponent copy(c);
            *this = std::move(copy);
        }
        return *this;
    }
    bool operator==(const IKComponent& a, const IKComponent& b)
    {
        return a.Skeleton == b.Skeleton && a.JointLimits == b.JointLimits && Same(a.Constraints, b.Constraints);
    }
    bool operator==(const ShapeKeysComponent& a, const ShapeKeysComponent& b)
    {
        return a.Skeleton == b.Skeleton && a.Expression == b.Expression && a.Weights == b.Weights;
    }
    void IKComponent::ImportLegacy(const AnimationControllerData& c)
    {
        for (auto ik : c.TwoBoneConstraints)
        {
            Constraints.push_back({ik.Name, true, 1, ik});
        }
        for (auto ik : c.LookAtConstraints)
        {
            Constraints.push_back({ik.Name, true, 1, ik});
        }
    }
    void IKComponent::RemapEntities(const std::function<uint64_t(uint64_t)>& remap)
    {
        for (auto& c : Constraints)
            std::visit(
                [&](auto& ik) {
                    using T = std::decay_t<decltype(ik)>;
                    if constexpr (std::is_same_v<T, TwoBoneIK> || std::is_same_v<T, LookAtIK>)
                        if (ik.Target.Entity)
                            ik.Target.Entity = remap(ik.Target.Entity);
                    if constexpr (std::is_same_v<T, FullBodyIK>)
                        for (auto& eff : ik.Effectors)
                            if (eff.Target.Entity)
                                eff.Target.Entity = remap(eff.Target.Entity);
                    if constexpr (std::is_same_v<T, FootPlacementIK>)
                        for (auto& leg : ik.Legs)
                            if (leg.PoleEntity)
                                leg.PoleEntity = remap(leg.PoleEntity);
                    if constexpr (std::is_same_v<std::decay_t<decltype(ik)>, TwoBoneIK>)
                        if (ik.PoleEntity)
                            ik.PoleEntity = remap(ik.PoleEntity);
                },
                c.Data);
    }
    bool ShapeKeysComponent::ApplyPreset(const std::string& name, float weight)
    {
        if (!ExpressionSource || !std::isfinite(weight) || weight < 0 || weight > 1)
            return false;
        for (const auto& preset : ExpressionSource->GetData().Presets)
            if (preset.Name == name)
            {
                for (const auto& key : preset.Weights)
                    Weights[key.Name] = key.Weight * weight;
                return true;
            }
        return false;
    }
    void CacheSceneIKInput(const IKComponent& component, const AnimationPose& pose)
    {
        if (!component.Runtime)
            component.Runtime = CreateRef<IKRuntime>();
        component.Runtime->SceneInput = pose;
    }
    const AnimationPose& SceneIKInput(const IKComponent& component, const AnimationPose& fallback)
    {
        return component.Runtime && component.Runtime->SceneInput.Local.size() == fallback.Local.size() ?
                   component.Runtime->SceneInput :
                   fallback;
    }
    void EvaluateIKConstraints(const SkeletonData&               skeleton,
                               const IKComponent&                component,
                               AnimationPose&                    pose,
                               const glm::mat4&                  world,
                               const Animator::IKEntityResolver& resolver,
                               const IKEvaluationContext&        context)
    {
        if (pose.Local.size() != skeleton.Joints.size() || !std::isfinite(glm::determinant(world)) ||
            std::abs(glm::determinant(world)) < 1e-12f)
            return;
        if (!component.Runtime)
            component.Runtime = CreateRef<IKRuntime>();
        auto& runtime = *component.Runtime;
        if (runtime.Skeleton != &skeleton || runtime.Limits != component.JointLimits)
        {
            runtime.Limits = component.JointLimits;
            runtime.Bindings.assign(runtime.Limits.empty() ? 0 : skeleton.Joints.size(), {});
            for (const auto& limit : runtime.Limits)
            {
                int j = skeleton.FindJoint(limit.Joint);
                if (j >= 0 && limit.Enabled)
                    runtime.Bindings[j] = {&limit, RestChildDirection(skeleton, j)};
            }
        }
        auto* limits  = runtime.Bindings.empty() ? nullptr : runtime.Bindings.data();
        auto  prepare = [&](Animator& solver, const auto& ik) {
            solver.m_Skeleton = &skeleton;
            AnimationControllerData data;
            using T = std::decay_t<decltype(ik)>;
            if constexpr (std::is_same_v<T, TwoBoneIK>)
                data.TwoBoneConstraints.push_back(ik);
            if constexpr (std::is_same_v<T, LookAtIK>)
                data.LookAtConstraints.push_back(ik);
            solver.m_Controller = &data;
            solver.PrepareIK();
            solver.m_Controller = nullptr;
        };
        if (runtime.Skeleton != &skeleton || !Same(runtime.Constraints, component.Constraints,true))
        {
            if (runtime.Skeleton != &skeleton || runtime.Constraints.size() != component.Constraints.size())
                runtime.Feet.clear();
            if (runtime.Feet.size() == component.Constraints.size())
                for (size_t i = 0; i < component.Constraints.size(); ++i)
                {
                    auto current  = std::get_if<FootPlacementIK>(&component.Constraints[i].Data);
                    auto previous = i < runtime.Constraints.size() ?
                                        std::get_if<FootPlacementIK>(&runtime.Constraints[i].Data) :
                                        nullptr;
                    bool preserve = current && previous && current->Legs.size() == previous->Legs.size() &&
                                    component.Constraints[i].Name == runtime.Constraints[i].Name;
                    if (preserve)
                    {
                        auto config   = *current;
                        config.Weight = previous->Weight;
                        for (size_t l = 0; l < config.Legs.size(); ++l)
                            config.Legs[l].LockWeight = previous->Legs[l].LockWeight;
                        preserve = Same(config, *previous);
                    }
                    if (!preserve)
                        runtime.Feet[i] = {};
                }
            runtime.Skeleton    = &skeleton;
            runtime.Constraints = component.Constraints;
            runtime.Targets.clear();
            runtime.Solvers.clear();
            runtime.Solvers.resize(component.Constraints.size());
            runtime.Bodies.resize(component.Constraints.size());
            runtime.Feet.resize(component.Constraints.size());
            runtime.LegSolvers.clear();
            runtime.LegSolvers.resize(component.Constraints.size());
            for (size_t i = 0; i < component.Constraints.size(); ++i)
                std::visit([&](const auto& ik) { prepare(runtime.Solvers[i], ik); }, component.Constraints[i].Data);
        }
        BuildModelPose(skeleton, pose);
        runtime.Animated     = pose;
        const auto& animated = runtime.Animated;
        // Foot placement overrides last only for this evaluation. Keep their storage for the next frame.
        for (auto& [name, target] : runtime.Targets)
        {
            target.HasLimb = false;
            target.HasAim  = false;
        }
        auto resolveTarget = [&](const IKTarget& target, IKTarget& resolved) {
            glm::mat4 matrix(1);
            if (!target.Joint.empty())
            {
                int joint = skeleton.FindJoint(target.Joint);
                if (joint < 0)
                    return false;
                matrix = world * animated.Model[joint];
            }
            else if (target.Entity)
            {
                if (!resolver || !resolver(target.Entity, matrix))
                    return false;
            }
            else
            {
                resolved = target;
                return true;
            }
            resolved.Position = glm::vec3(matrix[3]);
            resolved.Rotation = JointTransform::FromMatrix(matrix).Rotation;
            return true;
        };
        auto solve = [&](Animator& solver, float weight) {
            solver.SetIKWorldTransform(world);
            solver.SetIKEntityResolver(resolver);
            if (weight < 1)
                runtime.Before = pose.Local;
            solver.m_IKLimits = limits;
            if (limits && weight < 1)
                for (auto& binding : runtime.Bindings)
                    binding.Written = false;
            solver.EvaluateIK(pose);
            if (weight < 1)
                for (size_t j = 0; j < pose.Local.size(); ++j)
                {
                    if (!limits || limits[j].Written)
                    {
                        pose.Local[j] = BlendJoint(runtime.Before[j], pose.Local[j], weight);
                        if (limits)
                            limits[j].Apply(skeleton, pose, int(j));
                    }
                    else
                        pose.Local[j].Rotation = runtime.Before[j].Rotation;
                }
            BuildModelPose(skeleton, pose);
        };
        const bool tracksRig = UsesContactTracks(component);
        auto       applyCopy = [&](const IKConstraint& c, const CopyTransformIK* copy) {
            const float weight = std::clamp(c.Weight, 0.f, 1.f);
            int         source = skeleton.FindJoint(copy->Source), dest = skeleton.FindJoint(copy->Joint);
            if (source < 0 || dest < 0 || !std::isfinite(copy->Weight))
                return;
            auto value = pose.Local[source];
            if (copy->WorldSpace)
            {
                int parent = skeleton.Joints[dest].Parent;
                value      = JointTransform::FromMatrix((parent < 0 ? glm::mat4(1) : glm::inverse(pose.Model[parent])) *
                                                        pose.Model[source]);
            }
            const float w = weight * std::clamp(copy->Weight, 0.f, 1.f);
            if (limits && w <= 0)
                return;
            if (copy->CopyRotation)
            {
                pose.Local[dest].Rotation = BlendAnimationRotations(pose.Local[dest].Rotation, value.Rotation, w, true);
                if (limits)
                    limits[dest].Apply(skeleton, pose, dest);
            }
            if (copy->CopyLocation)
                pose.Local[dest].Translation = glm::mix(pose.Local[dest].Translation, value.Translation, w);
            BuildModelPose(skeleton, pose);
        };
        for (size_t i = 0; i < component.Constraints.size(); ++i)
        {
            runtime.Bodies[i].Residuals.clear();
            const auto& c = component.Constraints[i];
            if (!c.Enabled || !std::isfinite(c.Weight) || c.Weight <= 0)
            {
                runtime.Feet[i] = {};
                continue;
            }
            const float weight = std::clamp(c.Weight, 0.f, 1.f);
            if (const auto* copy = std::get_if<CopyTransformIK>(&c.Data))
            {
                if (!tracksRig)
                    applyCopy(c, copy);
            }
            else if (auto* twist = std::get_if<TwistDistribution>(&c.Data))
            {
                Distribute(skeleton, pose, *twist, weight, limits);
                BuildModelPose(skeleton, pose);
            }
            else if (auto* body = std::get_if<FullBodyIK>(&c.Data))
                runtime.Bodies[i].Solve(skeleton, pose, *body, weight, world, resolver, limits);
            else if (const auto* feet = std::get_if<FootPlacementIK>(&c.Data))
            {
                if (!std::isfinite(feet->Weight) || feet->Weight <= 0)
                {
                    runtime.Feet[i] = {};
                    continue;
                }
                auto  legs    = PlaceFeet(skeleton,
                                          component,
                                          *feet,
                                          weight * std::clamp(feet->Weight, 0.f, 1.f),
                                          pose,
                                          animated,
                                          world,
                                          resolver,
                                          context,
                                          runtime.Feet[i]);
                auto& solvers = runtime.LegSolvers[i];
                if (solvers.size() != legs.size())
                {
                    solvers.clear();
                    solvers.resize(legs.size());
                }
                for (size_t l = 0; l < legs.size(); ++l)
                {
                    IKTarget  original;
                    const int ankle   = skeleton.FindJoint(legs[l].End);
                    original.Position = glm::vec3(world * animated.Model[ankle][3]);
                    original.Rotation = JointTransform::FromMatrix(world * animated.Model[ankle]).Rotation;
                    for (const auto& candidate : component.Constraints)
                        if (candidate.Name == legs[l].Name)
                            if (const auto* limb = std::get_if<TwoBoneIK>(&candidate.Data))
                                resolveTarget(limb->Target, original);
                    // Toe aims on this ankle follow the same ground correction as the leg target.
                    // Their authored relative motion is retained, including independent toe target bones.
                    for (size_t next = i + 1; next < component.Constraints.size(); ++next)
                    {
                        const auto& candidate = component.Constraints[next];
                        const auto* aim       = std::get_if<LookAtIK>(&candidate.Data);
                        if (!aim || !std::any_of(aim->Bones.begin(), aim->Bones.end(), [&](const auto& bone) {
                                return skeleton.FindJoint(bone.Joint) == ankle && !bone.AimChild.empty();
                            }))
                            continue;
                        IKTarget target;
                        if (!resolveTarget(aim->Target, target))
                            continue;
                        const auto rotation = legs[l].Target.Rotation * glm::inverse(original.Rotation);
                        target.Position = legs[l].Target.Position + rotation * (target.Position - original.Position);
                        target.Rotation = rotation * target.Rotation;
                        target.Joint.clear();
                        target.Entity   = 0;
                        auto& override  = runtime.Targets[candidate.Name];
                        override.Aim    = target;
                        override.HasAim = true;
                    }
                    if (!legs[l].Name.empty())
                    {
                        auto& override   = runtime.Targets[legs[l].Name];
                        override.Limb    = legs[l];
                        override.HasLimb = true;
                        if (feet->ContactSource == FootContactSource::Velocity)
                            continue;
                    }
                    legs[l].Weight = 1;
                    if (solvers[l].m_TwoBone.empty() || solvers[l].m_TwoBone[0].Data.Root != legs[l].Root ||
                        solvers[l].m_TwoBone[0].Data.Middle != legs[l].Middle ||
                        solvers[l].m_TwoBone[0].Data.End != legs[l].End)
                        prepare(solvers[l], legs[l]);
                    else
                        solvers[l].m_TwoBone[0].Data = legs[l];
                    solve(solvers[l], 1);
                }
                if (feet->ContactSource == FootContactSource::Tracks)
                {
                    // Initial TwoBone solve, then pelvis reach correction, then enforce the same planted goals.
                    const int pelvis = skeleton.FindJoint(feet->Pelvis);
                    if (pelvis >= 0)
                    {
                        const int  parent      = skeleton.Joints[pelvis].Parent;
                        const auto parentWorld = parent < 0 ? world : world * pose.Model[parent];
                        pose.Local[pelvis].Translation += glm::vec3(
                            glm::inverse(parentWorld) *
                            glm::vec4(0, runtime.Feet[i].Pelvis * weight * std::clamp(feet->Weight, 0.f, 1.f), 0, 0));
                        BuildModelPose(skeleton, pose);
                        for (size_t l = 0; l < legs.size(); ++l)
                            solve(solvers[l], 1);
                    }
                }
            }
            else
            {
                auto& solver = runtime.Solvers[i];
                const auto target = runtime.Targets.find(c.Name);
                // Restore original target each frame before applying this frame's ground adjustment.
                if (const auto* limb = std::get_if<TwoBoneIK>(&c.Data); limb && !solver.m_TwoBone.empty())
                    solver.m_TwoBone[0].Data =
                        target != runtime.Targets.end() && target->second.HasLimb ? target->second.Limb : *limb;
                if (const auto* aim = std::get_if<LookAtIK>(&c.Data); aim && !solver.m_LookAt.empty())
                    solver.m_LookAt[0].Data.Target =
                        target != runtime.Targets.end() && target->second.HasAim ? target->second.Aim : aim->Target;
                solve(solver, weight);
            }
        }
        BuildModelPose(skeleton, pose);
        if (tracksRig)
            for (const auto& c : component.Constraints)
                if (c.Enabled && std::isfinite(c.Weight) && c.Weight > 0)
                    if (const auto* copy = std::get_if<CopyTransformIK>(&c.Data))
                        applyCopy(c, copy);
        for (auto& body : runtime.Bodies)
            if (!body.Residuals.empty())
                body.Measure(pose, world);
    }
    const std::vector<IKResidual>& FullBodyResiduals(const IKComponent& c, size_t i)
    {
        static const std::vector<IKResidual> empty;
        return c.Runtime && i < c.Runtime->Bodies.size() ? c.Runtime->Bodies[i].Residuals : empty;
    }
    void DrawFullBodyDebug(const IKComponent& c, DebugDraw& draw, glm::vec4 dim, glm::vec4 warning)
    {
        for (size_t i = 0; i < c.Constraints.size(); ++i)
            if (auto* b = std::get_if<FullBodyIK>(&c.Constraints[i].Data))
            {
                auto& errors = FullBodyResiduals(c, i);
                if (errors.empty() || errors.size() != b->Effectors.size())
                    continue;
                draw.Cross(c.Runtime->Bodies[i].RootWorld, .065f, dim);
                for (size_t k = 0; k < errors.size(); ++k)
                {
                    auto& r = errors[k];
                    if (!r.Valid)
                        continue;
                    auto& e     = b->Effectors[k];
                    auto  color = (e.PositionWeight > 0 && r.Position > b->Settings.Tolerance) ||
                                          (e.RotationWeight > 0 && r.Rotation > b->Settings.Tolerance) ?
                                      warning :
                                      dim;
                    draw.Cross(r.TargetWorld, .04f, color);
                    draw.Line(r.JointWorld, r.TargetWorld, color);
                }
            }
    }
    void DrawFootPlacementDebug(const IKComponent& component,
                                DebugDraw&         draw,
                                glm::vec4          rayColor,
                                glm::vec4          hitColor,
                                glm::vec4          lockColor)
    {
        if (!component.Runtime)
            return;
        for (const auto& feet : component.Runtime->Feet)
            for (const auto& probe : feet.Probes)
            {
                draw.Line(probe.Start, probe.End, rayColor);
                if (probe.HasHit)
                {
                    draw.Cross(probe.Hit, .025f, hitColor);
                    draw.Line(probe.Hit, probe.Hit + probe.Normal * .12f, hitColor);
                }
                draw.Cross(probe.Target, .04f, probe.Locked ? lockColor : hitColor);
            }
    }
} // namespace Kans
