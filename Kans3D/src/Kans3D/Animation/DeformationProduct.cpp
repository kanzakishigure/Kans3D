#include "kspch.h"
#include "DeformationProduct.h"
#include "Kans3D/Core/Log/Log.h"
#include <stdexcept>
#include "AnimationProduct.h"
namespace Kans
{
    namespace
    {
        // Keep defaults, especially empty entry lists, out of scene and prefab data.
        YAML::Node Write(const TwistDistribution& t)
        {
            YAML::Node n;
            n["Source"] = t.Source;
            if (!t.Driver.empty())
                n["Driver"] = t.Driver;
            if (!t.Remove)
                n["Remove"] = false;
            if (!std::isfinite(glm::length(t.Axis)) || t.Targets.size() > 512)
                throw std::runtime_error("Invalid twist");
            if (t.Axis != glm::vec3(0))
                for (int i = 0; i < 3; i++)
                    n["Axis"].push_back(t.Axis[i]);
            for (auto& e : t.Targets)
            {
                if (!(e.Weight >= 0 && e.Weight <= 1))
                    throw std::runtime_error("Invalid twist weight");
                YAML::Node v;
                v["Joint"] = e.Joint;
                if (e.Weight != 1)
                    v["Weight"] = e.Weight;
                n["Targets"].push_back(v);
            }
            return n;
        }
        TwistDistribution ReadTwist(const YAML::Node& n)
        {
            TwistDistribution t;
            t.Source = n["Source"].as<std::string>();
            t.Driver = n["Driver"].as<std::string>("");
            t.Remove = n["Remove"].as<bool>(true);
            if (n["Axis"])
                for (int i = 0; i < 3; i++)
                    t.Axis[i] = n["Axis"][i].as<float>();
            for (auto v : n["Targets"])
                t.Targets.push_back({v["Joint"].as<std::string>(), v["Weight"].as<float>(1)});
            return t;
        }

        YAML::Node Write(const FullBodyIK& b)
        {
            YAML::Node n;
            n["Root"]             = b.Root;
            auto             unit = [](float v) { return v >= 0 && v <= 1; };
            auto&            s    = b.Settings;
            FullBodySettings defaults;
            if (s.Iterations < 1 || s.Iterations > 256 || !(s.Tolerance >= 0) || !std::isfinite(s.Tolerance) ||
                !unit(s.RootStiffness) || (s.RootMode != IKRootMode::Pinned && s.RootMode != IKRootMode::Free) ||
                b.Effectors.size() > 128)
                throw std::runtime_error("Invalid full body settings");
            if (s.Iterations != defaults.Iterations)
                n["Iterations"] = s.Iterations;
            if (s.Tolerance != defaults.Tolerance)
                n["Tolerance"] = s.Tolerance;
            if (s.RootMode == IKRootMode::Free)
                n["FreeRoot"] = true;
            if (s.RootStiffness)
                n["RootStiffness"] = s.RootStiffness;
            for (auto& e : b.Effectors)
            {
                auto& t = e.Target;
                if (!unit(e.PositionWeight) || !unit(e.RotationWeight) || !unit(e.PullChain) ||
                    !std::isfinite(glm::dot(t.Position, t.Position)) ||
                    !std::isfinite(glm::dot(t.Rotation, t.Rotation)) || glm::dot(t.Rotation, t.Rotation) < 1e-12f)
                    throw std::runtime_error("Invalid full body effector");
                YAML::Node v;
                v["Joint"] = e.Joint;
                if (t.Entity)
                    v["Entity"] = t.Entity;
                if (!t.Joint.empty())
                    v["TargetJoint"] = t.Joint;
                if (t.Position != glm::vec3(0))
                    for (int i = 0; i < 3; ++i)
                        v["Position"].push_back(t.Position[i]);
                if (t.Rotation != glm::quat(1, 0, 0, 0))
                    for (int i = 0; i < 4; ++i)
                        v["Rotation"].push_back(t.Rotation[i]);
                if (e.PositionWeight != 1)
                    v["PositionWeight"] = e.PositionWeight;
                if (e.RotationWeight)
                    v["RotationWeight"] = e.RotationWeight;
                if (e.Priority)
                    v["Priority"] = e.Priority;
                if (e.PullChain != 1)
                    v["PullChain"] = e.PullChain;
                n["Effectors"].push_back(v);
            }
            for (auto& j : s.Stiffness)
            {
                if (!unit(j.Rotation))
                    throw std::runtime_error("Invalid stiffness");
                YAML::Node v;
                v["Joint"]    = j.Joint;
                v["Rotation"] = j.Rotation;
                n["Stiffness"].push_back(v);
            }
            for (auto& h : s.Hints)
            {
                if (!std::isfinite(h.Angle) || !std::isfinite(glm::dot(h.Axis, h.Axis)))
                    throw std::runtime_error("Invalid bend");
                YAML::Node v;
                v["Joint"] = h.Joint;
                v["Angle"] = h.Angle;
                for (int i = 0; i < 3; ++i)
                    v["Axis"].push_back(h.Axis[i]);
                n["Hints"].push_back(v);
            }
            return n;
        }
        FullBodyIK ReadBody(const YAML::Node& n)
        {
            FullBodyIK b;
            b.Root  = n["Root"].as<std::string>();
            auto& s = b.Settings;
            if (n["Iterations"])
                s.Iterations = n["Iterations"].as<int>();
            if (n["Tolerance"])
                s.Tolerance = n["Tolerance"].as<float>();
            if (n["FreeRoot"] && n["FreeRoot"].as<bool>())
                s.RootMode = IKRootMode::Free;
            if (n["RootStiffness"])
                s.RootStiffness = n["RootStiffness"].as<float>();
            for (auto key : {"Effectors", "Stiffness", "Hints"})
                if (n[key] && !n[key].IsSequence())
                    throw std::runtime_error("Expected full body list");
            for (auto v : n["Effectors"])
            {
                auto& e = b.Effectors.emplace_back();
                e.Joint = v["Joint"].as<std::string>();
                if (v["Entity"])
                    e.Target.Entity = v["Entity"].as<uint64_t>();
                if (v["TargetJoint"])
                    e.Target.Joint = v["TargetJoint"].as<std::string>();
                if (v["Position"])
                    for (int i = 0; i < 3; ++i)
                        e.Target.Position[i] = v["Position"][i].as<float>();
                if (v["Rotation"])
                    for (int i = 0; i < 4; ++i)
                        e.Target.Rotation[i] = v["Rotation"][i].as<float>();
                if (v["PositionWeight"])
                    e.PositionWeight = v["PositionWeight"].as<float>();
                if (v["RotationWeight"])
                    e.RotationWeight = v["RotationWeight"].as<float>();
                if (v["Priority"])
                    e.Priority = v["Priority"].as<int>();
                if (v["PullChain"])
                    e.PullChain = v["PullChain"].as<float>();
            }
            for (auto v : n["Stiffness"])
                s.Stiffness.push_back({v["Joint"].as<std::string>(), v["Rotation"].as<float>()});
            for (auto v : n["Hints"])
            {
                auto& h = s.Hints.emplace_back();
                h.Joint = v["Joint"].as<std::string>();
                h.Angle = v["Angle"].as<float>();
                for (int i = 0; i < 3; ++i)
                    h.Axis[i] = v["Axis"][i].as<float>();
            }
            return b;
        }
        YAML::Node Write(const CopyTransformIK& ik)
        {
            YAML::Node n;
            n["Source"]       = ik.Source;
            n["Joint"]        = ik.Joint;
            n["CopyRotation"] = ik.CopyRotation;
            n["CopyLocation"] = ik.CopyLocation;
            n["WorldSpace"]   = ik.WorldSpace;
            if (!std::isfinite(ik.Weight) || ik.Weight < 0 || ik.Weight > 1)
                throw std::runtime_error("Invalid IK Weight");
            n["Weight"] = ik.Weight;
            return n;
        }
        CopyTransformIK ReadCopyTransformIK(const YAML::Node& n)
        {
            CopyTransformIK ik;
            if (n["Source"])
                ik.Source = n["Source"].as<std::string>();
            if (n["Joint"])
                ik.Joint = n["Joint"].as<std::string>();
            if (n["CopyRotation"])
                ik.CopyRotation = n["CopyRotation"].as<bool>();
            if (n["CopyLocation"])
                ik.CopyLocation = n["CopyLocation"].as<bool>();
            if (n["WorldSpace"])
                ik.WorldSpace = n["WorldSpace"].as<bool>();
            if (n["Weight"])
                ik.Weight = n["Weight"].as<float>();
            Write(ik);
            return ik;
        }
        YAML::Node Write(const FootPlacementLeg& ik)
        {
            YAML::Node n;
            n["Hip"]              = ik.Hip;
            n["Knee"]             = ik.Knee;
            n["Ankle"]            = ik.Ankle;
            n["Toe"]              = ik.Toe;
            n["DrivenConstraint"] = ik.DrivenConstraint;
            if (!std::isfinite(ik.FootHeight) || ik.FootHeight < 0)
                throw std::runtime_error("Invalid IK FootHeight");
            n["FootHeight"] = ik.FootHeight;
            if (!std::isfinite(ik.FootLength) || ik.FootLength < 0)
                throw std::runtime_error("Invalid IK FootLength");
            n["FootLength"] = ik.FootLength;
            n["PoleEntity"] = ik.PoleEntity;
            if (!std::isfinite(ik.LockWeight) || ik.LockWeight < 0 || ik.LockWeight > 1)
                throw std::runtime_error("Invalid IK LockWeight");
            n["LockWeight"] = ik.LockWeight;
            if (!std::isfinite(ik.PoleDirection.x) || !std::isfinite(ik.PoleDirection.y) ||
                !std::isfinite(ik.PoleDirection.z))
                throw std::runtime_error("Invalid IK pole");
            n["PoleDirection"].push_back(ik.PoleDirection.x);
            n["PoleDirection"].push_back(ik.PoleDirection.y);
            n["PoleDirection"].push_back(ik.PoleDirection.z);
            return n;
        }
        FootPlacementLeg ReadFootPlacementLeg(const YAML::Node& n)
        {
            FootPlacementLeg ik;
            if (n["Hip"])
                ik.Hip = n["Hip"].as<std::string>();
            if (n["Knee"])
                ik.Knee = n["Knee"].as<std::string>();
            if (n["Ankle"])
                ik.Ankle = n["Ankle"].as<std::string>();
            if (n["Toe"])
                ik.Toe = n["Toe"].as<std::string>();
            if (n["DrivenConstraint"])
                ik.DrivenConstraint = n["DrivenConstraint"].as<std::string>();
            if (n["FootHeight"])
                ik.FootHeight = n["FootHeight"].as<float>();
            if (n["FootLength"])
                ik.FootLength = n["FootLength"].as<float>();
            if (n["PoleEntity"])
                ik.PoleEntity = n["PoleEntity"].as<uint64_t>();
            if (n["LockWeight"])
                ik.LockWeight = n["LockWeight"].as<float>();
            if (n["PoleDirection"])
            {
                const auto a = n["PoleDirection"];
                if (!a.IsSequence() || a.size() != 3)
                    throw std::runtime_error("Invalid pole");
                ik.PoleDirection = {a[0].as<float>(), a[1].as<float>(), a[2].as<float>()};
            }
            Write(ik);
            return ik;
        }
        YAML::Node Write(const FootPlacementIK& ik)
        {
            YAML::Node n;
            n["Pelvis"]          = ik.Pelvis;
            n["GroundLayerMask"] = ik.GroundLayerMask;
            if (!std::isfinite(ik.RayStartHeight) || ik.RayStartHeight < 0)
                throw std::runtime_error("Invalid IK RayStartHeight");
            n["RayStartHeight"] = ik.RayStartHeight;
            if (!std::isfinite(ik.MaxStepDown) || ik.MaxStepDown < 0)
                throw std::runtime_error("Invalid IK MaxStepDown");
            n["MaxStepDown"] = ik.MaxStepDown;
            if (!std::isfinite(ik.ContactBand) || ik.ContactBand < 0)
                throw std::runtime_error("Invalid IK ContactBand");
            n["ContactBand"] = ik.ContactBand;
            if (!std::isfinite(ik.PelvisAdjustSpeed) || ik.PelvisAdjustSpeed < 0)
                throw std::runtime_error("Invalid IK PelvisAdjustSpeed");
            n["PelvisAdjustSpeed"] = ik.PelvisAdjustSpeed;
            if (!std::isfinite(ik.PelvisMaxLower) || ik.PelvisMaxLower < 0)
                throw std::runtime_error("Invalid IK PelvisMaxLower");
            n["PelvisMaxLower"] = ik.PelvisMaxLower;
            if (!std::isfinite(ik.PelvisMaxRaise) || ik.PelvisMaxRaise < 0)
                throw std::runtime_error("Invalid IK PelvisMaxRaise");
            n["PelvisMaxRaise"] = ik.PelvisMaxRaise;
            if (!std::isfinite(ik.RotationWeight) || ik.RotationWeight < 0 || ik.RotationWeight > 1)
                throw std::runtime_error("Invalid IK RotationWeight");
            n["RotationWeight"] = ik.RotationWeight;
            if (!std::isfinite(ik.RotationLimit) || ik.RotationLimit < 0)
                throw std::runtime_error("Invalid IK RotationLimit");
            n["RotationLimit"] = ik.RotationLimit;
            if (!std::isfinite(ik.LockSpeed) || ik.LockSpeed < 0)
                throw std::runtime_error("Invalid IK LockSpeed");
            n["LockSpeed"] = ik.LockSpeed;
            if (!std::isfinite(ik.LockMaxDistance) || ik.LockMaxDistance < 0)
                throw std::runtime_error("Invalid IK LockMaxDistance");
            n["LockMaxDistance"] = ik.LockMaxDistance;
            if (ik.ContactSource != FootContactSource::Velocity && ik.ContactSource != FootContactSource::Tracks)
                throw std::runtime_error("Invalid foot contact source");
            n["ContactSource"] = ik.ContactSource == FootContactSource::Tracks ? "Tracks" : "Velocity";
            if (!std::isfinite(ik.TrackMaxReach) || ik.TrackMaxReach <= 0 || ik.TrackMaxReach > 1)
                throw std::runtime_error("Invalid foot track reach");
            n["TrackMaxReach"] = ik.TrackMaxReach;
            if (!std::isfinite(ik.ReleaseTime) || ik.ReleaseTime < 0)
                throw std::runtime_error("Invalid IK ReleaseTime");
            n["ReleaseTime"] = ik.ReleaseTime;
            if (!std::isfinite(ik.Weight) || ik.Weight < 0 || ik.Weight > 1)
                throw std::runtime_error("Invalid IK Weight");
            n["Weight"]  = ik.Weight;
            n["Locking"] = ik.Locking;
            n["LockYaw"] = ik.LockYaw;
            if (ik.Legs.size() > 16)
                throw std::runtime_error("Too many legs");
            n["Legs"] = YAML::Node(YAML::NodeType::Sequence);
            for (const auto& leg : ik.Legs)
                n["Legs"].push_back(Write(leg));
            return n;
        }
        FootPlacementIK ReadFootPlacementIK(const YAML::Node& n)
        {
            FootPlacementIK ik;
            if (n["Pelvis"])
                ik.Pelvis = n["Pelvis"].as<std::string>();
            if (n["GroundLayerMask"])
                ik.GroundLayerMask = n["GroundLayerMask"].as<uint32_t>();
            if (n["RayStartHeight"])
                ik.RayStartHeight = n["RayStartHeight"].as<float>();
            if (n["MaxStepDown"])
                ik.MaxStepDown = n["MaxStepDown"].as<float>();
            if (n["ContactBand"])
                ik.ContactBand = n["ContactBand"].as<float>();
            if (n["PelvisAdjustSpeed"])
                ik.PelvisAdjustSpeed = n["PelvisAdjustSpeed"].as<float>();
            if (n["PelvisMaxLower"])
                ik.PelvisMaxLower = n["PelvisMaxLower"].as<float>();
            if (n["PelvisMaxRaise"])
                ik.PelvisMaxRaise = n["PelvisMaxRaise"].as<float>();
            if (n["RotationWeight"])
                ik.RotationWeight = n["RotationWeight"].as<float>();
            if (n["RotationLimit"])
                ik.RotationLimit = n["RotationLimit"].as<float>();
            if (n["ContactSource"])
            {
                const auto source = n["ContactSource"].as<std::string>();
                if (source != "Velocity" && source != "Tracks")
                    throw std::runtime_error("Invalid foot contact source");
                ik.ContactSource = source == "Tracks" ? FootContactSource::Tracks : FootContactSource::Velocity;
            }
            if (n["TrackMaxReach"])
                ik.TrackMaxReach = n["TrackMaxReach"].as<float>();
            if (n["LockSpeed"])
                ik.LockSpeed = n["LockSpeed"].as<float>();
            if (n["LockMaxDistance"])
                ik.LockMaxDistance = n["LockMaxDistance"].as<float>();
            if (n["ReleaseTime"])
                ik.ReleaseTime = n["ReleaseTime"].as<float>();
            if (n["Weight"])
                ik.Weight = n["Weight"].as<float>();
            if (n["Locking"])
                ik.Locking = n["Locking"].as<bool>();
            if (n["LockYaw"])
                ik.LockYaw = n["LockYaw"].as<bool>();
            if (n["Legs"])
            {
                if (!n["Legs"].IsSequence() || n["Legs"].size() > 16)
                    throw std::runtime_error("Invalid legs");
                for (const auto& l : n["Legs"])
                    ik.Legs.push_back(ReadFootPlacementLeg(l));
            }
            Write(ik);
            return ik;
        }
        AnimationControllerData EmptyController()
        {
            AnimationControllerData c;
            c.Motions.emplace_back().InlineClip.emplace();
            c.Layers.emplace_back().States.push_back({"Rest", 0});
            return c;
        }
    } // namespace
    YAML::Node EncodeIKComponent(const IKComponent& component)
    {
        if (component.Constraints.size() > 512)
            throw std::runtime_error("Too many IK constraints");
        YAML::Node n;
        n["Skeleton"]    = component.Skeleton.ToString();
        n["Constraints"] = YAML::Node(YAML::NodeType::Sequence);
        for (const auto& l : component.JointLimits)
        {
            YAML::Node v;
            v["Joint"]   = l.Joint;
            v["Enabled"] = l.Enabled;
            v["Mode"]    = int(l.Mode);
            for (int i = 0; i < 4; ++i)
                v["ReferenceRotation"].push_back(l.ReferenceRotation[i]);
            if (l.TwistAxis)
                for (int i = 0; i < 3; ++i)
                    v["TwistAxis"].push_back((*l.TwistAxis)[i]);
            v["Swing"].push_back(l.Swing.x);
            v["Swing"].push_back(l.Swing.y);
            v["TwistMinimum"] = l.TwistMinimum;
            v["TwistMaximum"] = l.TwistMaximum;
            for (const auto& axis : l.Axes)
            {
                YAML::Node a;
                a["Mode"]    = int(axis.Mode);
                a["Minimum"] = axis.Minimum;
                a["Maximum"] = axis.Maximum;
                v["Axes"].push_back(a);
            }
            n["JointLimits"].push_back(v);
        }
        for (const auto& constraint : component.Constraints)
        {
            if (constraint.Name.empty() || !std::isfinite(constraint.Weight) || constraint.Weight < 0 ||
                constraint.Weight > 1)
                throw std::runtime_error("Invalid IK name/weight");
            auto       c = EmptyController();
            YAML::Node v;
            v["Name"]    = constraint.Name;
            v["Enabled"] = constraint.Enabled;
            v["Weight"]  = constraint.Weight;
            std::visit(
                [&](auto ik) {
                    if constexpr (!std::is_same_v<decltype(ik), FullBodyIK> &&
                                  !std::is_same_v<decltype(ik), TwistDistribution>)
                        ik.Name = constraint.Name;
                    if constexpr (std::is_same_v<decltype(ik), TwoBoneIK>)
                    {
                        c.TwoBoneConstraints.push_back(ik);
                        v["Type"] = "TwoBone";
                        v["Data"] = EncodeAnimationControllerNode(c)["two_bone_ik"][0];
                    }
                    else if constexpr (std::is_same_v<decltype(ik), LookAtIK>)
                    {
                        c.LookAtConstraints.push_back(ik);
                        v["Type"] = "LookAt";
                        v["Data"] = EncodeAnimationControllerNode(c)["look_at_ik"][0];
                    }
                    else
                    {
                        v["Type"] = std::is_same_v<decltype(ik), CopyTransformIK>   ? "CopyTransform" :
                                    std::is_same_v<decltype(ik), FullBodyIK>        ? "FullBody" :
                                    std::is_same_v<decltype(ik), TwistDistribution> ? "Twist" :
                                                                                      "FootPlacement";
                        v["Data"] = Write(ik);
                    }
                },
                constraint.Data);
            n["Constraints"].push_back(v);
        }
        return n;
    }
    IKComponent DecodeIKComponent(const YAML::Node& n)
    {
        if (!n.IsMap() || !n["Constraints"].IsSequence() || n["Constraints"].size() > 512)
            throw std::runtime_error("Invalid IKComponent");
        IKComponent result;
        if (n["JointLimits"])
        {
            bool invalid = !n["JointLimits"].IsSequence();
            if (!invalid)
                for (const auto& v : n["JointLimits"])
                {
                    try
                    {
                        IKJointLimit l;
                        l.Joint = v["Joint"].as<std::string>();
                        if (v["Enabled"])
                            l.Enabled = v["Enabled"].as<bool>();
                        if (v["Mode"])
                            l.Mode = IKLimitMode(v["Mode"].as<int>());
                        if (v["ReferenceRotation"])
                            for (int i = 0; i < 4; ++i)
                                l.ReferenceRotation[i] = v["ReferenceRotation"][i].as<float>();
                        if (v["TwistAxis"])
                        {
                            l.TwistAxis.emplace();
                            for (int i = 0; i < 3; ++i)
                                (*l.TwistAxis)[i] = v["TwistAxis"][i].as<float>();
                        }
                        if (v["Swing"])
                            for (int i = 0; i < 2; ++i)
                                l.Swing[i] = v["Swing"][i].as<float>();
                        if (v["TwistMinimum"])
                            l.TwistMinimum = v["TwistMinimum"].as<float>();
                        if (v["TwistMaximum"])
                            l.TwistMaximum = v["TwistMaximum"].as<float>();
                        if (v["Axes"])
                            for (int i = 0; i < 3; ++i)
                            {
                                const auto a = v["Axes"][i];
                                l.Axes[i]    = {IKAxisMode(a["Mode"].as<int>()),
                                                a["Minimum"].as<float>(),
                                                a["Maximum"].as<float>()};
                            }
                        invalid |= ValidateJointLimit(l);
                        result.JointLimits.push_back(std::move(l));
                    }
                    catch (const YAML::Exception&)
                    {
                        invalid = true;
                    }
                }
            if (invalid && Log::GetCoreLogger())
                CORE_WARN("Invalid IK joint limits were corrected or skipped");
        }
        if (n["Skeleton"])
            result.Skeleton = AssetID::FromString(n["Skeleton"].as<std::string>());
        for (const auto& v : n["Constraints"])
        {
            auto       c    = EncodeAnimationControllerNode(EmptyController());
            const auto type = v["Type"].as<std::string>();
            if (type != "TwoBone" && type != "LookAt" && type != "CopyTransform" && type != "FootPlacement" &&
                type != "FullBody" && type != "Twist")
                throw std::runtime_error("Unknown IK constraint type");
            if (type == "TwoBone" || type == "LookAt")
                c[type == "TwoBone" ? "two_bone_ik" : "look_at_ik"].push_back(v["Data"]);
            const auto   decoded = DecodeAnimationControllerNode(c);
            IKConstraint constraint;
            constraint.Name    = v["Name"].as<std::string>();
            constraint.Enabled = v["Enabled"] ? v["Enabled"].as<bool>() : true;
            constraint.Weight  = v["Weight"] ? v["Weight"].as<float>() : 1.f;
            if (type == "TwoBone")
                constraint.Data = decoded.TwoBoneConstraints[0];
            else if (type == "LookAt")
                constraint.Data = decoded.LookAtConstraints[0];
            else if (type == "Twist")
                constraint.Data = ReadTwist(v["Data"]);
            else if (type == "FullBody")
                constraint.Data = ReadBody(v["Data"]);
            else if (type == "CopyTransform")
                constraint.Data = ReadCopyTransformIK(v["Data"]);
            else
                constraint.Data = ReadFootPlacementIK(v["Data"]);
            result.Constraints.push_back(std::move(constraint));
        }
        EncodeIKComponent(result);
        return result;
    }
} // namespace Kans
