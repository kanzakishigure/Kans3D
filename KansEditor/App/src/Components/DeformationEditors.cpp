#include <imgui.h>
#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
#include <misc/cpp/imgui_stdlib.h>
#include "Kans3D/Animation/AnimatorComponent.h"
#include "Kans3D/Animation/DeformationComponents.h"
#include "Kans3D/Asset/Importer/Material/MaterialSource.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Renderer/Drawing/DebugDraw.h"
#include "Kans3D/Renderer/Shading/Deformation/DeformerContract.h"
#include "Kans3D/Renderer/Shading/Deformation/Skinning.h"
#include "Kans3D/Scene/Scene.h"
#include "ComponentEditors.h"
#include "Panels/Animation/RetargetEditor.inl"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/PropertyGrid.h"

namespace Kans::ComponentEditors
{
    namespace
    {
        // The skeleton the model's pose is built on: the Animator's, the IK component's own, or the
        // one the scene resolved for a model without playback.
        const SkeletonData* ModelSkeleton(Entity entity)
        {
            if (entity.HasComponent<AnimatorComponent>() && entity.GetComponent<AnimatorComponent>().SkeletonSource)
                return &entity.GetComponent<AnimatorComponent>().SkeletonSource->GetData();
            if (entity.HasComponent<IKComponent>() && entity.GetComponent<IKComponent>().SkeletonSource)
                return &entity.GetComponent<IKComponent>().SkeletonSource->GetData();
            if (entity.HasComponent<ModelPoseComponent>() && entity.GetComponent<ModelPoseComponent>().SkeletonSource)
                return &entity.GetComponent<ModelPoseComponent>().SkeletonSource->GetData();
            return nullptr;
        }

        bool EntryHeader(const std::string& joint, int index, int& remove, int count = 0, int* step = nullptr)
        {
            float side = ImGui::GetFrameHeight();
            PropertyGrid::SetNextGroupTrailer(step ? 3 * side : side);
            bool open =
                PropertyGrid::BeginGroup(((joint.empty() ? std::string("Choose joint") : joint) + "###entry").c_str());
            ImVec2 left, right;
            if (PropertyGrid::LastGroupHeading(left, right))
            {
                auto cursor = ImGui::GetCursorScreenPos();
                if (step)
                {
                    auto arrow = [&](const char* icon, int offset, int delta, bool disabled) {
                        ImGui::SetCursorScreenPos({right.x - offset * side, left.y});
                        ImGui::BeginDisabled(disabled);
                        if (ImGui::Button(icon, {side, side}))
                            *step = delta;
                        ImGui::EndDisabled();
                    };
                    arrow(ICON_FA_ARROW_UP, 3, -1, index == 0);
                    arrow(ICON_FA_ARROW_DOWN, 2, 1, index + 1 == count);
                }
                ImGui::SetCursorScreenPos({right.x - side, left.y});
                if (ImGui::Button(ICON_FA_TRASH, {side, side}))
                    remove = index;
                ImGui::SetCursorScreenPos(cursor);
            }
            return open;
        }
        bool
        EditBody(FullBodyIK& b, const SkeletonData* skeleton, Scene* scene, const std::vector<IKResidual>& residuals)
        {
            auto&       s       = b.Settings;
            bool        changed = JointCombo("Root", b.Root, skeleton);
            int         mode    = int(s.RootMode);
            const char* modes[] = {"Pinned", "Free"};
            if (PropertyGrid::Combo("Root mode", modes, 2, mode))
            {
                s.RootMode = IKRootMode(mode);
                changed    = true;
            }
            if (s.RootMode == IKRootMode::Free)
                changed |= PropertyGrid::Float("Root stiffness", s.RootStiffness, .01f, 0, 1);
            changed |= PropertyGrid::Int("Iterations", s.Iterations, 1, 256);
            changed |= PropertyGrid::Float("Tolerance (m)", s.Tolerance, .0001f, 0, 10, "%.4f");
            auto entries = [&](const char* title, auto& list, auto edit) {
                if (!PropertyGrid::BeginGroup(title))
                    return;
                ImGui::PushID(title);
                int remove = -1;
                for (int i = 0; i < int(list.size()); ++i)
                {
                    ImGui::PushID(i);
                    if (!EntryHeader(list[i].Joint, i, remove))
                    {
                        ImGui::PopID();
                        continue;
                    }
                    changed |= JointCombo("Joint", list[i].Joint, skeleton);
                    edit(list[i], i);
                    PropertyGrid::EndGroup();
                    ImGui::PopID();
                }
                if (remove >= 0)
                {
                    list.erase(list.begin() + remove);
                    changed = true;
                }
                if (PropertyGrid::Row("") && ImGui::SmallButton(ICON_FA_PLUS " Add"))
                {
                    list.emplace_back();
                    changed = true;
                }
                ImGui::PopID();
                PropertyGrid::EndGroup();
            };
            entries("Effectors", b.Effectors, [&](FullBodyEffector& e, size_t i) {
                changed |= JointCombo("Target joint", e.Target.Joint, skeleton);
                changed |= EntityField("Target entity", e.Target.Entity, scene);
                if (!e.Target.Entity && e.Target.Joint.empty())
                {
                    changed |= PropertyGrid::Vec3("Target point", e.Target.Position, 0.f, .01f);
                    auto angles = glm::degrees(glm::eulerAngles(e.Target.Rotation));
                    if (PropertyGrid::Vec3("Rotation (deg)", angles, 0.f, .5f))
                    {
                        e.Target.Rotation = glm::quat(glm::radians(angles));
                        changed           = true;
                    }
                }
                changed |= PropertyGrid::Float("Position weight", e.PositionWeight, .01f, 0, 1);
                changed |= PropertyGrid::Float("Rotation weight", e.RotationWeight, .01f, 0, 1);
                changed |= PropertyGrid::Int("Priority", e.Priority, -10000, 10000);
                changed |= PropertyGrid::Float("Pull chain", e.PullChain, .01f, 0, 1);
                if (PropertyGrid::Row("Residual"))
                {
                    if (i < residuals.size() && residuals[i].Valid)
                        ImGui::Text("%.4f m   %.2f deg", residuals[i].Position, glm::degrees(residuals[i].Rotation));
                    else
                        ImGui::TextDisabled("Unavailable");
                }
            });
            entries("Stiffness", s.Stiffness, [&](IKStiffness& j, int) {
                changed |= PropertyGrid::Float("Rotation stiffness", j.Rotation, .01f, 0, 1);
            });
            entries("Preferred bends", s.Hints, [&](IKBendHint& h, int) {
                changed |= PropertyGrid::Vec3("Local axis", h.Axis, glm::vec3(1, 0, 0), .01f);
                float angle = glm::degrees(h.Angle);
                if (PropertyGrid::Float("Angle (deg)", angle, .5f, -180, 180))
                {
                    h.Angle = glm::radians(angle);
                    changed = true;
                }
            });
            return changed;
        }
        bool DrawConstraint(IKConstraint&                  constraint,
                            const SkeletonData*            skeleton,
                            Scene*                         scene,
                            const std::vector<IKResidual>& residuals)
        {
            bool changed = false;
            if (PropertyGrid::Row("Name"))
            {
                ImGui::SetNextItemWidth(-FLT_MIN);
                changed |= ImGui::InputText("##name", &constraint.Name);
            }
            changed |= PropertyGrid::Float("Weight", constraint.Weight, .01f, 0.f, 1.f);
            std::visit(
                [&](auto& ik) {
                    using T = std::decay_t<decltype(ik)>;
                    if constexpr (!std::is_same_v<T, FullBodyIK> && !std::is_same_v<T, TwistDistribution>)
                        ik.Name = constraint.Name;
                    if constexpr (std::is_same_v<T, FullBodyIK>)
                        changed |= EditBody(ik, skeleton, scene, residuals);
                    else if constexpr (std::is_same_v<T, TwistDistribution>)
                    {
                        changed |= JointCombo("Source", ik.Source, skeleton);
                        changed |= JointCombo("Driver (optional)", ik.Driver, skeleton);
                        changed |= PropertyGrid::Vec3("Axis (0 = auto)", ik.Axis, 0.f, .01f);
                        changed |= PropertyGrid::Checkbox("Remove from driver", ik.Remove);
                        if (PropertyGrid::BeginGroup("Twist targets"))
                        {
                            int remove = -1;
                            for (int i = 0; i < int(ik.Targets.size()); ++i)
                            {
                                ImGui::PushID(i);
                                auto& t = ik.Targets[i];
                                if (EntryHeader(t.Joint, i, remove))
                                {
                                    changed |= JointCombo("Joint", t.Joint, skeleton);
                                    changed |= PropertyGrid::Float("Weight", t.Weight, .01f, 0, 1);
                                    PropertyGrid::EndGroup();
                                }
                                ImGui::PopID();
                            }
                            if (remove >= 0)
                            {
                                ik.Targets.erase(ik.Targets.begin() + remove);
                                changed = true;
                            }
                            if (PropertyGrid::Row("") && ImGui::SmallButton(ICON_FA_PLUS " Add target"))
                            {
                                ik.Targets.emplace_back();
                                changed = true;
                            }
                            PropertyGrid::EndGroup();
                        }
                    }
                    else if constexpr (std::is_same_v<T, CopyTransformIK>)
                    {
                        changed |= JointCombo("Source joint", ik.Source, skeleton);
                        changed |= JointCombo("Destination joint", ik.Joint, skeleton);
                        changed |= PropertyGrid::Checkbox("Copy rotation", ik.CopyRotation);
                        changed |= PropertyGrid::Checkbox("Copy location", ik.CopyLocation);
                        changed |= PropertyGrid::Checkbox("World space", ik.WorldSpace);
                        changed |= PropertyGrid::Float("Copy weight", ik.Weight, .01f, 0.f, 1.f);
                    }
                    else if constexpr (std::is_same_v<T, FootPlacementIK>)
                    {
                        if (PropertyGrid::BeginGroup("Legs"))
                        {
                            for (size_t l = 0; l < ik.Legs.size(); ++l)
                            {
                                ImGui::PushID(int(l));
                                auto& leg = ik.Legs[l];
                                changed |= JointCombo("Hip", leg.Hip, skeleton);
                                changed |= JointCombo("Knee", leg.Knee, skeleton);
                                changed |= JointCombo("Ankle", leg.Ankle, skeleton);
                                changed |= JointCombo("Toe (optional)", leg.Toe, skeleton);
                                if (PropertyGrid::Row("Driven constraint"))
                                    changed |= ImGui::InputText("##driven", &leg.DrivenConstraint);
                                changed |= PropertyGrid::Float("Foot height", leg.FootHeight, .001f, 0.f, 2.f);
                                changed |= PropertyGrid::Float("Foot length", leg.FootLength, .001f, 0.f, 2.f);
                                changed |= EntityField("Pole", leg.PoleEntity, scene);
                                changed |= PropertyGrid::Vec3("Pole direction", leg.PoleDirection, {0, 0, 1}, .01f);
                                changed |= PropertyGrid::Float("Lock weight", leg.LockWeight, .01f, 0.f, 1.f);
                                ImGui::PopID();
                            }
                            PropertyGrid::BeginFree();
                            if (ImGui::SmallButton(ICON_FA_PLUS " Leg") && ik.Legs.size() < 16)
                            {
                                ik.Legs.emplace_back();
                                changed = true;
                            }
                            ImGui::SameLine();
                            if (ImGui::SmallButton(ICON_FA_MINUS " Leg") && !ik.Legs.empty())
                            {
                                ik.Legs.pop_back();
                                changed = true;
                            }
                            PropertyGrid::EndFree();
                            PropertyGrid::EndGroup();
                        }
                        if (PropertyGrid::BeginGroup("Pelvis"))
                        {
                            changed |= JointCombo("Joint", ik.Pelvis, skeleton);
                            changed |= PropertyGrid::Float("Adjust speed", ik.PelvisAdjustSpeed, .1f, 0.f, 100.f);
                            changed |= PropertyGrid::Float("Max lower", ik.PelvisMaxLower, .01f, 0.f, 2.f);
                            changed |= PropertyGrid::Float("Max raise", ik.PelvisMaxRaise, .001f, 0.f, 1.f);
                            PropertyGrid::EndGroup();
                        }
                        if (PropertyGrid::BeginGroup("Locking"))
                        {
                            changed |= PropertyGrid::Checkbox("Enabled", ik.Locking);
                            changed |= PropertyGrid::Checkbox("Lock yaw", ik.LockYaw);
                            int source = int(ik.ContactSource);
                            if (PropertyGrid::Row("Contact source") &&
                                ImGui::Combo("##source", &source, "Velocity\0Tracks\0"))
                                ik.ContactSource = FootContactSource(source), changed = true;
                            if (ik.ContactSource == FootContactSource::Tracks)
                                changed |= PropertyGrid::Float(
                                    "Max correction / leg reach", ik.TrackMaxReach, .01f, .01f, 1.f);
                            changed |= PropertyGrid::Float("Contact speed", ik.LockSpeed, .001f, 0.f, 1.f);
                            changed |= PropertyGrid::Float("Max pin distance", ik.LockMaxDistance, .001f, 0.f, 1.f);
                            changed |= PropertyGrid::Float("Release time", ik.ReleaseTime, .001f, 0.f, 2.f);
                            PropertyGrid::EndGroup();
                        }
                        if (PropertyGrid::BeginGroup("Ground"))
                        {
                            if (PropertyGrid::Row("Layer mask"))
                                changed |= ImGui::InputScalar("##mask",
                                                              ImGuiDataType_U32,
                                                              &ik.GroundLayerMask,
                                                              nullptr,
                                                              nullptr,
                                                              "%08X",
                                                              ImGuiInputTextFlags_CharsHexadecimal);
                            changed |= PropertyGrid::Float("Ray start height", ik.RayStartHeight, .01f, 0.f, 5.f);
                            changed |= PropertyGrid::Float("Max step down", ik.MaxStepDown, .01f, 0.f, 2.f);
                            changed |= PropertyGrid::Float("Contact band", ik.ContactBand, .001f, 0.f, 1.f);
                            changed |= PropertyGrid::Float("Rotation weight", ik.RotationWeight, .01f, 0.f, 1.f);
                            float degrees = glm::degrees(ik.RotationLimit);
                            if (PropertyGrid::Float("Rotation limit", degrees, .5f, 0.f, 180.f, "%.0f deg"))
                            {
                                ik.RotationLimit = glm::radians(degrees);
                                changed          = true;
                            }
                            PropertyGrid::EndGroup();
                        }
                    }
                    else
                    {
                        if constexpr (std::is_same_v<std::decay_t<decltype(ik)>, TwoBoneIK>)
                        {
                            changed |= JointCombo("Root", ik.Root, skeleton);
                            changed |= PropertyGrid::Checkbox("2D chain", ik.Planar);
                            if (!ik.Planar)
                                changed |= JointCombo("Middle", ik.Middle, skeleton);
                            changed |= JointCombo("End", ik.End, skeleton);
                        }
                        else
                            for (size_t b = 0; b < ik.Bones.size(); ++b)
                            {
                                ImGui::PushID(int(b));
                                changed |= JointCombo(b ? "" : "Bones", ik.Bones[b].Joint, skeleton);
                                changed |= JointCombo("Aim child (optional)", ik.Bones[b].AimChild, skeleton);
                                ImGui::PopID();
                            }
                        changed |= JointCombo("Target joint", ik.Target.Joint, skeleton);
                        changed |= EntityField("Target entity", ik.Target.Entity, scene);
                        if (!ik.Target.Entity)
                            changed |= PropertyGrid::Vec3("Target point", ik.Target.Position, 0.f, .01f);
                        if constexpr (std::is_same_v<std::decay_t<decltype(ik)>, TwoBoneIK>)
                        {
                            if (ik.Planar)
                                changed |= PropertyGrid::Checkbox("Flip bend", ik.FlipBend);
                            else
                                changed |= EntityField("Pole", ik.PoleEntity, scene);
                            if (!ik.Planar && !ik.PoleEntity)
                                changed |= PropertyGrid::Vec3(
                                    "Pole direction", ik.PoleDirection, TwoBoneIK {}.PoleDirection, .01f);
                            changed |= PropertyGrid::Float("Rotation weight", ik.RotationWeight, .01f, 0.f, 1.f);
                            changed |= PropertyGrid::Checkbox("Stretch", ik.Stretch);
                        }
                        else
                        {
                            float degrees = glm::degrees(ik.AngleLimit);
                            if (PropertyGrid::Float("Angle limit", degrees, .5f, 0.f, 180.f, "%.0f deg"))
                                ik.AngleLimit = glm::radians(degrees), changed = true;
                            PropertyGrid::BeginFree();
                            if (ImGui::SmallButton(ICON_FA_PLUS " Bone"))
                                ik.Bones.push_back({}), changed = true;
                            if (ik.Bones.size() > 1)
                            {
                                ImGui::SameLine();
                                if (ImGui::SmallButton(ICON_FA_MINUS " Bone"))
                                    ik.Bones.pop_back(), changed = true;
                            }
                            PropertyGrid::EndFree();
                        }
                    }
                },
                constraint.Data);
            return changed;
        }

        // Shape keys are grouped by the part of their name before the first '_' or '.'.
        std::string KeyGroup(const std::string& name)
        {
            const auto cut = name.find_first_of("_.");
            return cut == std::string::npos || cut == 0 || cut + 1 == name.size() ? std::string() : name.substr(0, cut);
        }

        bool Matches(const std::string& name, const std::string& filter)
        {
            return filter.empty() ||
                   std::search(name.begin(), name.end(), filter.begin(), filter.end(), [](char a, char b) {
                       return std::tolower((unsigned char)a) == std::tolower((unsigned char)b);
                   }) != name.end();
        }
    } // namespace

    namespace
    {
        uint64_t highlightedEntity = 0;
        int      highlightedRow = -1, highlightedFrame = -2;

        bool EditLimit(IKJointLimit& l, const SkeletonData* skeleton)
        {
            bool changed = JointCombo("Joint", l.Joint, skeleton);
            changed |= PropertyGrid::Checkbox("Enabled", l.Enabled);
            int mode = int(l.Mode);
            if (PropertyGrid::Row("Mode") && ImGui::Combo("##mode", &mode, "Swing / twist\0Per axis\0"))
            {
                l.Mode  = IKLimitMode(mode);
                changed = true;
            }
            auto degrees = glm::degrees(glm::eulerAngles(l.ReferenceRotation));
            if (PropertyGrid::Vec3("Reference (deg)", degrees, glm::vec3(0), .5f))
            {
                l.ReferenceRotation = glm::quat(glm::radians(degrees));
                changed             = true;
            }
            auto angle = [&](const char* label, float& value, float lower = -180.f) {
                float number = glm::degrees(value);
                if (PropertyGrid::Float(label, number, .5f, lower, 180.f, "%.1f deg"))
                {
                    value   = glm::radians(number);
                    changed = true;
                }
            };
            if (l.Mode == IKLimitMode::SwingTwist)
            {
                auto automatic =
                    skeleton ? RestChildDirection(*skeleton, skeleton->FindJoint(l.Joint)) : glm::vec3(0, 1, 0);
                bool useChild = !l.TwistAxis;
                if (PropertyGrid::Checkbox("Use child axis", useChild))
                {
                    if (useChild)
                        l.TwistAxis.reset();
                    else
                        l.TwistAxis = automatic;
                    changed = true;
                }
                auto axis = l.TwistAxis.value_or(automatic);
                ImGui::BeginDisabled(useChild);
                if (PropertyGrid::Vec3("Twist axis", axis, automatic, .01f))
                {
                    l.TwistAxis = axis;
                    changed     = true;
                }
                ImGui::EndDisabled();
                angle("Swing U", l.Swing.x, 0);
                angle("Swing V", l.Swing.y, 0);
                angle("Twist minimum", l.TwistMinimum);
                angle("Twist maximum", l.TwistMaximum);
            }
            else
            {
                const char* names[] = {"X", "Y", "Z"};
                for (int i = 0; i < 3; ++i)
                {
                    ImGui::PushID(i);
                    auto& a    = l.Axes[i];
                    int   kind = int(a.Mode);
                    if (PropertyGrid::Row(names[i]) && ImGui::Combo("##type", &kind, "Free\0Limited\0Locked\0"))
                    {
                        a.Mode  = IKAxisMode(kind);
                        changed = true;
                    }
                    if (a.Mode == IKAxisMode::Limited)
                    {
                        angle("Minimum", a.Minimum);
                        angle("Maximum", a.Maximum);
                    }
                    ImGui::PopID();
                }
            }
            if (changed)
                ValidateJointLimit(l);
            return changed;
        }
    } // namespace

    void DrawJointLimits(DebugDraw& lines, Scene& scene, Entity root)
    {
        const auto& limits   = root.GetComponent<IKComponent>().JointLimits;
        auto        skeleton = ModelSkeleton(root);
        if (!skeleton || limits.empty())
            return;
        auto          pose  = scene.GetSkinningPose(root);
        const auto    world = scene.GetWorldTransform(root);
        AnimationPose fallback;
        if (!pose || pose->Palette.size() < skeleton->Joints.size())
        {
            RestPose(*skeleton, fallback);
            BuildModelPose(*skeleton, fallback);
        }
        auto model = [&](int j) {
            return fallback.Model.empty() ? pose->Palette[j] * glm::inverse(skeleton->Joints[j].InverseBind) :
                                            fallback.Model[j];
        };
        const auto& colors = EditorTheme::Colors();
        for (int i = 0; i < int(limits.size()); ++i)
        {
            const auto& l = limits[i];
            int         j = skeleton->FindJoint(l.Joint);
            if (!l.Enabled || j < 0)
                continue;
            bool        lit  = highlightedEntity == uint64_t(root.GetUUID()) && highlightedRow == i &&
                               ImGui::GetFrameCount() - highlightedFrame <= 1;
            auto        tint = lit ? colors.Accent : colors.TextDim;
            glm::vec4   color(tint.x, tint.y, tint.z, tint.w);
            const auto& joint   = skeleton->Joints[j];
            auto        current = model(j);
            auto        frame =
                (joint.Parent < 0 ? glm::quat(1, 0, 0, 0) : JointTransform::FromMatrix(model(joint.Parent)).Rotation) *
                joint.RestLocal.Rotation * l.ReferenceRotation;
            float size = glm::length(joint.RestLocal.Translation);
            for (const auto& child : skeleton->Joints)
                if (child.Parent == j)
                {
                    size = glm::length(child.RestLocal.Translation);
                    break;
                }
            size         = size > 1e-5f ? size * .55f : .1f;
            auto origin  = glm::vec3(world * current[3]);
            auto point   = [&](glm::vec3 v) { return origin + glm::mat3(world) * (frame * v * size); };
            auto segment = [&](glm::vec3 a, glm::vec3 b) { lines.Line(a, b, color, DebugDepth::Overlay); };
            auto curve   = [&](auto sample, bool cone) {
                auto previous = point(sample(0.f));
                for (int k = 0; k <= 48; ++k)
                {
                    auto next = point(sample(k / 48.f));
                    if (k)
                        segment(previous, next);
                    if (k == 0 || k == 48 || (cone && k % 6 == 0))
                        segment(origin, next);
                    previous = next;
                }
            };
            auto arc = [&](glm::vec3 axis, float lower, float upper) {
                curve(
                    [&](float t) { return glm::angleAxis(glm::mix(lower, upper, t), axis) * SwingBasis(axis) * .65f; },
                    false);
            };
            auto child = RestChildDirection(*skeleton, j);
            if (l.Mode == IKLimitMode::SwingTwist)
            {
                auto axis = l.TwistAxis.value_or(child);
                auto u = SwingBasis(axis), v = glm::cross(axis, u);
                curve(
                    [&](float t) {
                        float a      = t * glm::two_pi<float>();
                        auto  vector = u * (l.Swing.x * std::cos(a)) + v * (l.Swing.y * std::sin(a));
                        float length = glm::length(vector);
                        return length > 0 ? glm::angleAxis(length, vector / length) * axis : axis;
                    },
                    true);
                arc(axis, l.TwistMinimum, l.TwistMaximum);
            }
            else
                for (int k = 0; k < 3; ++k)
                {
                    const auto& a = l.Axes[k];
                    if (a.Mode != IKAxisMode::Free)
                        arc(glm::mat3(1)[k],
                            a.Mode == IKAxisMode::Locked ? 0 : a.Minimum,
                            a.Mode == IKAxisMode::Locked ? 0 : a.Maximum);
                }
            segment(origin,
                    origin + glm::mat3(world) * (JointTransform::FromMatrix(current).Rotation * child * size * 1.4f));
        }
    }

#include "PoseDriverEditor.inl"
    void DrawIK(Entity entity, ComponentUI& ui)
    {
        Scene*                                scene    = ui.GetScene();
        const SkeletonData*                   skeleton = ModelSkeleton(entity);
        IKComponent                           edited   = entity.GetComponent<IKComponent>();
        bool                                  changed  = false;
        std::optional<std::pair<size_t, int>> move; // Constraint and direction (0 removes it).
        if (edited.Constraints.empty())
            ImGui::TextDisabled("Constraints run after the animation, in this order.");
        for (size_t i = 0; i < edited.Constraints.size(); ++i)
        {
            auto&       constraint = edited.Constraints[i];
            const bool  twoBone    = std::holds_alternative<TwoBoneIK>(constraint.Data);
            std::string title      = std::string(twoBone ? ICON_FA_LINK : ICON_FA_EYE) + "  " + constraint.Name;
            ImGui::PushID(int(i));
            bool toggled = false;
            if (PropertyGrid::BeginGroup(title.c_str(), &constraint.Enabled, &toggled))
            {
                changed |= DrawConstraint(
                    constraint, skeleton, scene, FullBodyResiduals(entity.GetComponent<IKComponent>(), i));
                PropertyGrid::BeginFree();
                if (ImGui::SmallButton(ICON_FA_ARROW_UP) && i > 0)
                    move = {i, -1};
                ImGui::SameLine();
                if (ImGui::SmallButton(ICON_FA_ARROW_DOWN) && i + 1 < edited.Constraints.size())
                    move = {i, 1};
                ImGui::SameLine();
                if (ImGui::SmallButton(ICON_FA_TRASH " Remove"))
                    move = {i, 0};
                PropertyGrid::EndFree();
                PropertyGrid::EndGroup();
            }
            changed |= toggled;
            ImGui::PopID();
        }
        if (move)
        {
            auto [i, direction] = *move;
            if (direction == 0)
                edited.Constraints.erase(edited.Constraints.begin() + long(i));
            else
                std::swap(edited.Constraints[i], edited.Constraints[i + direction]);
            changed = true;
        }
        if (PropertyGrid::BeginGroup("Joint Limits"))
        {
            ImGui::PushID("limits");
            int remove = -1;
            for (int i = 0; i < int(edited.JointLimits.size()); ++i)
            {
                ImGui::PushID(i);
                const auto start    = ImGui::GetCursorScreenPos();
                float      width    = ImGui::GetContentRegionAvail().x;
                auto&      limit    = edited.JointLimits[i];
                auto       previous = limit.Joint;
                ImGui::BeginGroup();
                bool modified = false;
                if (EntryHeader(limit.Joint, i, remove))
                {
                    modified = EditLimit(limit, skeleton);
                    PropertyGrid::EndGroup();
                }
                if (modified && !limit.Joint.empty())
                    for (const auto& other : edited.JointLimits)
                        if (&other != &limit &&
                            (other.Joint == limit.Joint ||
                             (skeleton && skeleton->FindJoint(limit.Joint) >= 0 &&
                              skeleton->FindJoint(other.Joint) == skeleton->FindJoint(limit.Joint))))
                            limit.Joint = previous;
                changed |= modified;
                ImGui::EndGroup();
                if (modified || ImGui::IsItemActive() ||
                    ImGui::IsMouseHoveringRect(start, {start.x + width, ImGui::GetCursorScreenPos().y}))
                {
                    highlightedEntity = entity.GetUUID();
                    highlightedRow    = i;
                    highlightedFrame  = ImGui::GetFrameCount();
                }
                ImGui::PopID();
            }
            if (remove >= 0)
            {
                edited.JointLimits.erase(edited.JointLimits.begin() + remove);
                changed = true;
            }
            if (PropertyGrid::Row("") && ImGui::SmallButton(ICON_FA_PLUS " Add limit"))
            {
                edited.JointLimits.emplace_back();
                changed = true;
            }
            ImGui::PopID();
            PropertyGrid::EndGroup();
        }
        const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        if (ImGui::Button(ICON_FA_PLUS "  Two-bone IK", {half, 0}))
            edited.Constraints.push_back({"Limb" + std::to_string(edited.Constraints.size()), true, 1, TwoBoneIK {}}),
                changed = true;
        ImGui::SameLine();
        if (ImGui::Button(ICON_FA_PLUS "  Look-at", {-FLT_MIN, 0}))
            edited.Constraints.push_back(
                {"LookAt" + std::to_string(edited.Constraints.size()), true, 1, LookAtIK {"", {{}}}}),
                changed = true;
        if (ImGui::Button(ICON_FA_PLUS "  Twist Distribution", {-FLT_MIN, 0}))
        {
            edited.Constraints.push_back(
                {"Twist Distribution " + std::to_string(edited.Constraints.size()), true, 1, TwistDistribution {}});
            changed = true;
        }
        if (ImGui::Button(ICON_FA_PLUS "  Copy transform", {half, 0}))
        {
            edited.Constraints.push_back(
                {"Copy" + std::to_string(edited.Constraints.size()), true, 1, CopyTransformIK {}});
            changed = true;
        }
        ImGui::SameLine();
        if (ImGui::Button(ICON_FA_PLUS "  Foot Placement", {-FLT_MIN, 0}))
        {
            edited.Constraints.push_back(
                {"Feet" + std::to_string(edited.Constraints.size()), true, 1, FootPlacementIK {}});
            changed = true;
        }
        if (ImGui::Button(ICON_FA_PLUS "  Full Body IK", {-FLT_MIN, 0}))
        {
            edited.Constraints.push_back(
                {"Full Body IK " + std::to_string(edited.Constraints.size()), true, 1, FullBodyIK {}});
            changed = true;
        }
        if (changed)
        {
            entity.SetComponent<IKComponent>(edited);
            if (scene && entity.HasComponent<AnimatorComponent>())
                scene->ResetAnimator(entity);
        }
    }

    void DrawShapeKeys(Entity entity, ComponentUI& ui)
    {
        Scene*      scene = ui.GetScene();
        const auto  pose  = scene ? scene->GetSkinningPose(entity) : nullptr;
        const auto& c     = entity.GetComponent<ShapeKeysComponent>();
        // Applies new saved weights; a model with an Animator shows them at once.
        const auto save = [&](const std::function<void(ShapeKeysComponent&)>& edit) {
            entity.PatchComponent<ShapeKeysComponent>(edit);
            if (!entity.HasComponent<AnimatorComponent>())
                return;
            auto& a = entity.GetComponent<AnimatorComponent>();
            if (scene && a.Player)
            {
                a.Player->BaseShapeKeyWeights = entity.GetComponent<ShapeKeysComponent>().Weights;
                a.Player->RebuildPose();
                scene->ApplyAnimatorPose(entity, a.Player->GetPose());
            }
        };

        if (PropertyGrid::BeginGroup("Expressions", nullptr, nullptr, c.Expression.IsValid()))
        {
            AssetID expression = c.Expression;
            if (ui.AssetPicker("Asset", AssetType::Expression, expression))
                save([&](ShapeKeysComponent& keys) { keys.Expression = expression, keys.ExpressionSource.reset(); });
            if (c.ExpressionSource && !c.ExpressionSource->GetData().Presets.empty())
            {
                PropertyGrid::BeginFree();
                // Presets as buttons that flow onto as many lines as they need.
                const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
                bool        first = true;
                for (const auto& preset : c.ExpressionSource->GetData().Presets)
                {
                    const float width =
                        ImGui::CalcTextSize(preset.Name.c_str()).x + ImGui::GetStyle().FramePadding.x * 2;
                    if (!first && ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width < right)
                        ImGui::SameLine();
                    first = false;
                    if (ImGui::Button(preset.Name.c_str()))
                        save([&](ShapeKeysComponent& keys) { keys.ApplyPreset(preset.Name); });
                }
                PropertyGrid::EndFree();
            }
            else if (c.Expression.IsValid())
                PropertyGrid::Text("Presets", c.ExpressionSource ? "None in this asset" : "Loading...", true);
            PropertyGrid::EndGroup();
        }

        if (!pose || pose->ShapeKeys.empty())
        {
            ImGui::TextDisabled(pose ? "This model has no shape keys." :
                                       "The model's shape keys appear once it loads.");
            return;
        }
        // Keys the running animation drives this frame show their live value next to the saved one.
        const AnimationPose* live = nullptr;
        if (entity.HasComponent<AnimatorComponent>() && entity.GetComponent<AnimatorComponent>().Player)
            live = &entity.GetComponent<AnimatorComponent>().Player->GetPose();
        static std::map<UUID, std::string> filters;
        auto&                              filter = filters[entity.GetUUID()];
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##filter", ICON_FA_MAGNIFYING_GLASS "  Filter shape keys", &filter);

        std::map<std::string, std::vector<size_t>> groups;
        for (size_t k = 0; k < pose->ShapeKeys.size(); ++k)
            if (Matches(pose->ShapeKeys[k].Name, filter))
                groups[KeyGroup(pose->ShapeKeys[k].Name)].push_back(k);
        const auto drawKey = [&](size_t k) {
            const auto& key   = pose->ShapeKeys[k];
            const auto  found = c.Weights.find(key.Name);
            float       saved = found != c.Weights.end() ? found->second : key.DefaultWeight;
            const bool  driven =
                live && k < live->MorphInfluence.size() && live->MorphInfluence[k] > 0 && k < live->MorphWeights.size();
            const bool modified = found != c.Weights.end() && found->second != key.DefaultWeight;
            if (!PropertyGrid::Row(key.Name.c_str(), driven ? "Driven by the animation now" : nullptr, modified))
                return;
            ImGui::PushID(int(k));
            char format[48];
            if (driven)
                std::snprintf(format, sizeof(format), "%%.2f  " ICON_FA_PERSON_RUNNING " %.2f", live->MorphWeights[k]);
            else
                std::snprintf(format, sizeof(format), "%%.2f");
            if (ImGui::SliderFloat("##weight", &saved, 0.0f, 1.0f, format))
                save([&](ShapeKeysComponent& keys) { keys.Weights[key.Name] = saved; });
            if (PropertyGrid::RowReset(modified))
                save([&](ShapeKeysComponent& keys) { keys.Weights.erase(key.Name); });
            ImGui::PopID();
        };
        if (groups.size() == 1)
        {
            PropertyGrid::Begin("##keys");
            for (size_t k : groups.begin()->second)
                drawKey(k);
            PropertyGrid::End();
        }
        else
            for (const auto& [name, keys] : groups)
            {
                const std::string title =
                    (name.empty() ? std::string("Other") : name) + "  (" + std::to_string(keys.size()) + ")";
                if (PropertyGrid::BeginGroup(title.c_str(), nullptr, nullptr, !filter.empty() || groups.size() <= 3))
                {
                    for (size_t k : keys)
                        drawKey(k);
                    PropertyGrid::EndGroup();
                }
            }
        if (groups.empty())
            ImGui::TextDisabled("No shape key matches the filter.");
    }
    void DrawMeshDeformation(Entity entity, ComponentUI& ui)
    {
        const auto& mesh       = entity.GetComponent<MeshComponent>();
        auto        settings   = mesh.Deformation;
        int         preview    = mesh.PreviewMask;
        const char* channels[] = {"All", "Red", "Green", "Blue", "Alpha"};
        const char* modes[]    = {"Linear", "DQS", "Blend"};
        const char* types[]    = {"Inflate", "Capsule push", "Delta mush", "Custom"};
        const char* spaces[]   = {"Object", "Tangent", "Entity"};
        auto        source     = [&](bool blend, std::optional<AssetID>& texture, int& channel) {
            const char* options[] = {"Vertex colour", "Texture"};
            int         kind      = texture ? 1 : 0;
            if (PropertyGrid::Combo(blend ? "Blend source" : "Mask source", options, 2, kind))
            {
                if (kind)
                {
                    texture.emplace();
                    channel = std::max(0, channel);
                }
                else
                    texture.reset();
            }
            if (texture)
            {
                ui.AssetPicker(blend ? "Blend texture" : "Mask texture", AssetType::Texture, *texture);
                PropertyGrid::Text("UV set", "UV0", true);
            }
            if (blend || texture)
                PropertyGrid::Combo(blend ? "Blend channel" : "Mask channel", channels + 1, 4, channel);
            else
            {
                int index = channel + 1;
                if (PropertyGrid::Combo("Mask", channels, 5, index))
                    channel = index - 1;
            }
        };
        auto driver = [&](Deformer& d) {
            if (!PropertyGrid::Row("Weight driver"))
                return;
            std::string label = d.Driver.empty() ? "None" : (d.PoseDriver ? "Pose / " : "Animator / ") + d.Driver;
            if (!ImGui::BeginCombo("##driver", label.c_str()))
                return;
            if (ImGui::Selectable("None", d.Driver.empty()))
            {
                d.Driver.clear();
                d.PoseDriver = false;
            }
            auto root = ui.GetScene() ? ui.GetScene()->GetDeformationRoot(entity) : Entity {};
            if (!root)
                root = entity;
            std::set<std::string> parameters, outputs;
            if (root.HasComponent<AnimatorComponent>())
            {
                const auto& animator = root.GetComponent<AnimatorComponent>();
                for (const auto& item : animator.Parameters)
                    parameters.insert(item.first);
                auto controller = animator.InlineController ? &*animator.InlineController :
                                  animator.ControllerSource ? &animator.ControllerSource->GetData() :
                                                              nullptr;
                if (controller)
                    for (const auto& p : controller->Parameters)
                        if (p.Type != AnimationParameterType::Trigger)
                            parameters.insert(p.Name);
            }
            if (root.HasComponent<PoseDriverComponent>())
                for (const auto& pose : root.GetComponent<PoseDriverComponent>().Drivers)
                    for (const auto& output : pose.Outputs)
                        if (!output.Name.empty())
                            outputs.insert(output.Name);
            auto choices = [&](const char* title, const auto& names, bool pose) {
                ImGui::PushID(title);
                ImGui::TextDisabled("%s", title);
                for (const auto& name : names)
                    if (ImGui::Selectable(name.c_str(), d.PoseDriver == pose && d.Driver == name))
                    {
                        d.Driver     = name;
                        d.PoseDriver = pose;
                    }
                ImGui::PopID();
            };
            choices("Animator parameter", parameters, false);
            choices("Pose driver output", outputs, true);
            ImGui::EndCombo();
        };
        if (PropertyGrid::BeginGroup("Skinning"))
        {
            int mode = int(settings.Mode);
            if (PropertyGrid::Combo("Mode", modes, 3, mode))
                settings.Mode = SkinningMode(mode);
            if (settings.Mode == SkinningMode::Blend)
                source(true, settings.BlendTexture, settings.BlendChannel);
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Deformer stack"))
        {
            int   remove = -1, move = -1, direction = 0;
            auto& stack = settings.Stack;
            for (int i = 0; i < int(stack.size()); ++i)
            {
                auto& d = stack[i];
                ImGui::PushID(i);
                int step = 0;
                if (EntryHeader(std::to_string(i + 1) + "  " + types[int(d.Type)], i, remove, int(stack.size()), &step))
                {
                    PropertyGrid::Checkbox("Enabled", d.Enabled);
                    int type = int(d.Type), space = int(d.Space);
                    if (PropertyGrid::Combo("Type", types, 4, type))
                        d.Type = DeformerType(type);
                    PropertyGrid::Float("Weight", d.Weight, .01f, 0, 1);
                    driver(d);
                    source(false, d.MaskTexture, d.Mask);
                    bool normals = d.RebuildNormals();
                    if (PropertyGrid::Checkbox("Recompute normals", normals))
                        d.RecomputeNormals = normals;
                    bool show = preview == i;
                    if (PropertyGrid::Checkbox("Show mask", show))
                        preview = show ? i : -1;
                    if (d.Type == DeformerType::Inflate || d.Type == DeformerType::Custom)
                    {
                        if (PropertyGrid::Combo("Space", spaces, 3, space))
                            d.Space = DeformerSpace(space);
                        PropertyGrid::Float("Amount", d.Amount, .001f);
                    }
                    if (d.Type == DeformerType::Push || d.Type == DeformerType::Custom ||
                        d.Space == DeformerSpace::Entity)
                        EntityField("Entity", d.Entity, ui.GetScene());
                    if (d.Type == DeformerType::Push || d.Type == DeformerType::Custom)
                    {
                        PropertyGrid::Vec3("Offset", d.Offset);
                        PropertyGrid::Float("Radius", d.Radius, .01f, 0, 10000);
                        PropertyGrid::Float("Half length", d.HalfLength, .01f, 0, 10000);
                        PropertyGrid::Float("Falloff", d.Falloff, .01f, 0, 10000);
                    }
                    if (d.Type == DeformerType::Custom)
                    {
                        ui.AssetPicker("Shader", AssetType::Shader, d.Shader);
                        if (d.Shader.IsValid() && ui.GetAssets())
                        {
                            auto status = ui.GetAssets()->Request<ShaderDataAsset>(d.Shader);
                            if ((status.Error || (status.IsReady() && !ValidDeformerShader(status.Asset->GetData()))) &&
                                PropertyGrid::Row("Error"))
                            {
                                ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().Warning);
                                ImGui::TextWrapped("%s",
                                                   status.Error ? status.Error->Message.c_str() :
                                                                  "Expected a deformer compute shader with 64 threads "
                                                                  "and the post-skin bindings.");
                                ImGui::PopStyleColor();
                            }
                        }
                    }
                    PropertyGrid::EndGroup();
                }
                if (step)
                {
                    move      = i;
                    direction = step;
                }
                ImGui::PopID();
            }
            if (remove >= 0)
            {
                stack.erase(stack.begin() + remove);
                preview = -1;
            }
            if (move >= 0 && remove < 0)
            {
                std::swap(stack[move], stack[move + direction]);
                preview = -1;
            }
            if (stack.size() < 256 && ImGui::Button("Add deformer", {-1, 0}))
                stack.emplace_back();
            PropertyGrid::EndGroup();
        }
        if (settings != mesh.Deformation || preview != mesh.PreviewMask)
            entity.PatchComponent<MeshComponent>([&](auto& m) {
                m.Deformation = std::move(settings);
                m.PreviewMask = preview;
            });
    }
} // namespace Kans::ComponentEditors
