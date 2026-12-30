#include <imgui.h>
#include <algorithm>
#include "Kans3D/Animation/AnimatorComponent.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Scene/Components/Components.h"
#include "ComponentEditors.h"
#include "KansEditorCore/Scene/EntityNames.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/PropertyGrid.h"

namespace Kans::ComponentEditors
{
    bool JointCombo(const char* label, std::string& joint, const SkeletonData* skeleton)
    {
        if (!PropertyGrid::Row(label))
            return false;
        ImGui::PushID(label);
        bool changed = false;
        if (ImGui::BeginCombo("##joint", joint.empty() ? "(none)" : joint.c_str(), ImGuiComboFlags_HeightLarge))
        {
            if (ImGui::Selectable("(none)", joint.empty()))
                joint.clear(), changed = true;
            if (skeleton)
                for (const auto& j : skeleton->Joints)
                    if (ImGui::Selectable(j.Name.c_str(), j.Name == joint))
                        joint = j.Name, changed = true;
            ImGui::EndCombo();
        }
        ImGui::PopID();
        return changed;
    }

    void DrawSurfaceAnchor(Entity entity, ComponentUI& ui)
    {
        auto scene = ui.GetScene();
        if (!scene)
            return;
        auto c = entity.GetComponent<SurfaceAnchorComponent>();
        if (PropertyGrid::BeginGroup("Surface"))
        {
            uint64_t id = c.Mesh;
            if (EntityField("Mesh", id, scene))
            {
                c.Mesh     = id;
                c.Topology = 0;
                auto mesh  = scene->GetEntityByUUID(c.Mesh);
                c.Section  = mesh && mesh.HasComponent<MeshComponent>() ?
                                 mesh.GetComponent<MeshComponent>().Section.value_or(0) :
                                 0;
            }
            int section = int(c.Section);
            if (PropertyGrid::Int("Section", section, 0, INT_MAX))
            {
                c.Section  = section;
                c.Topology = 0;
            }
            if (PropertyGrid::Row("Status"))
            {
                SurfaceFrame frame;
                bool         valid  = scene->EvaluateAnchor(c, frame);
                const auto&  colors = EditorTheme::Colors();
                ImGui::TextColored(valid ? colors.Success : colors.Warning, "%s", valid ? "Bound" : "Invalid binding");
            }
            auto source = scene->GetEntityByUUID(c.Mesh);
            if (source && source.HasComponent<MeshComponent>())
            {
                const auto& stack = source.GetComponent<MeshComponent>().Deformation.Stack;
                if (std::any_of(stack.begin(), stack.end(), [](const auto& d) { return d.Enabled && d.Weight > 0; }) &&
                    PropertyGrid::Row("Surface"))
                    ImGui::TextColored(EditorTheme::Colors().Warning, "Before deformers");
            }
            if (PropertyGrid::Row("Binding"))
                ImGui::Text(
                    "Triangle %u   (%.3f, %.3f, %.3f)", c.Triangle, c.Barycentric.x, c.Barycentric.y, c.Barycentric.z);

            // Picking a closest-point target is editor state, not a live constraint dependency.
            static UUID     owner   = 0;
            static uint64_t closest = 0;
            if (owner != entity.GetUUID())
            {
                owner   = entity.GetUUID();
                closest = uint64_t(owner);
            }
            if (EntityActionField("Closest to", closest, scene, "Closest"))
            {
                auto target = scene->GetEntityByUUID(UUID(closest));
                scene->BindAnchor(c, glm::vec3(scene->GetWorldTransform(target)[3]));
            }
            PropertyGrid::BeginFree();
            bool picking = AnchorPickScene == scene && AnchorPickOwner == entity.GetUUID();
            if (ImGui::Button(picking ? "Cancel pick" : "Pick on surface"))
            {
                AnchorPickScene = picking ? nullptr : scene;
                AnchorPickOwner = entity.GetUUID();
            }
            ImGui::SameLine();
            if (ImGui::Button("Rebind"))
                if (auto source = scene->GetEntityByUUID(c.Mesh))
                    if (auto mesh = scene->ResolveMesh(source))
                        AnchorSurface {*mesh, nullptr, glm::mat4(1), true}.Closest(c, c.Rest);
            PropertyGrid::EndFree();
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Follow"))
        {
            PropertyGrid::Float("Position weight", c.PositionWeight, .01f, 0, 1);
            PropertyGrid::Float("Rotation weight", c.RotationWeight, .01f, 0, 1);
            PropertyGrid::Vec3("Offset", c.Offset);
            PropertyGrid::Float("Offset weight", c.OffsetWeight, .01f, 0, 1);
            PropertyGrid::Checkbox("Smooth", c.Smooth);
            PropertyGrid::EndGroup();
        }
        if (entity.GetComponent<SurfaceAnchorComponent>() != c)
            entity.SetComponent<SurfaceAnchorComponent>(c);
    }

    bool PreviewAnchor(Scene&                                                         scene,
                       Entity                                                         owner,
                       glm::vec3                                                      origin,
                       glm::vec3                                                      direction,
                       bool                                                           commit,
                       const std::function<void(glm::vec3, glm::vec3, ImU32, float)>& draw)
    {
        auto         c = owner.GetComponent<SurfaceAnchorComponent>();
        SurfaceFrame frame;
        if (!scene.BindAnchor(c, origin, &direction) || !scene.EvaluateAnchor(c, frame))
            return false;
        for (int i = 0; i < 3; ++i)
            draw(frame.Corners[i], frame.Corners[(i + 1) % 3], ImGui::GetColorU32(EditorTheme::Colors().Accent), 3);
        if (commit)
            owner.SetComponent<SurfaceAnchorComponent>(c);
        return true;
    }

    void DrawMultiParentConstraint(Entity entity, ComponentUI& ui)
    {
        auto scene = ui.GetScene();
        if (!scene)
            return;
        entity.PatchComponent<MultiParentConstraintComponent>([&](auto& c) {
            if (PropertyGrid::Begin("##parent"))
            {
                PropertyGrid::Checkbox("Active", c.Active);
                PropertyGrid::Checkbox("Maintain offset", c.MaintainOffset);
                PropertyGrid::Float("Weight", c.Weight, .01f, 0, 1);
                auto axes = [](const char* label, glm::bvec3& flags) {
                    if (PropertyGrid::Row(label))
                    {
                        ImGui::PushID(label);
                        ImGui::Checkbox("X", &flags.x);
                        ImGui::SameLine();
                        ImGui::Checkbox("Y", &flags.y);
                        ImGui::SameLine();
                        ImGui::Checkbox("Z", &flags.z);
                        ImGui::PopID();
                    }
                };
                axes("Position", c.PositionAxes);
                axes("Rotation", c.RotationAxes);
                PropertyGrid::End();
            }
            if (PropertyGrid::BeginGroup("Sources"))
            {
                auto strongest = std::max_element(
                    c.Sources.begin(), c.Sources.end(), [](auto& a, auto& b) { return a.Weight < b.Weight; });
                size_t selected = strongest - c.Sources.begin();
                for (size_t i = 0; i < c.Sources.size(); ++i)
                {
                    auto&  v      = c.Sources[i];
                    Entity target = scene->GetEntityByUUID(v.Entity);
                    ImGui::PushID(int(i));
                    PropertyGrid::BeginFree();
                    ImGui::Separator();
                    ImGui::TextColored(i == selected && v.Weight > 0 ? EditorTheme::Colors().Accent :
                                                                       EditorTheme::Colors().Text,
                                       "%s",
                                       target ? EntityLabel(target).c_str() : "Unassigned");
                    ImGui::SameLine();
                    bool remove = ImGui::SmallButton(ICON_FA_TRASH " Remove");
                    PropertyGrid::EndFree();
                    uint64_t id      = v.Entity;
                    bool     changed = EntityField("Target", id, scene);
                    if (changed)
                    {
                        v.Entity = UUID(id);
                        v.Joint.clear();
                    }
                    PropertyGrid::Float("Source weight", v.Weight, .01f, 0, 1000);
                    Entity root = target ? scene->GetDeformationRoot(target) : Entity {};
                    if (!root)
                        root = target;
                    Ref<const SkeletonAsset> skeleton;
                    if (root && root.HasComponent<AnimatorComponent>())
                        skeleton = root.GetComponent<AnimatorComponent>().SkeletonSource;
                    else if (root && root.HasComponent<ModelPoseComponent>())
                        skeleton = root.GetComponent<ModelPoseComponent>().SkeletonSource;
                    changed |= JointCombo("Joint", v.Joint, skeleton ? &skeleton->GetData() : nullptr);
                    PropertyGrid::Vec3("Position offset", v.Offset);
                    auto angles = glm::degrees(glm::eulerAngles(v.Rotation));
                    if (PropertyGrid::Vec3("Rotation degrees", angles))
                        v.Rotation = glm::quat(glm::radians(angles));
                    PropertyGrid::BeginFree();
                    if (ImGui::SmallButton("Set offset") || (changed && c.MaintainOffset))
                        scene->SetParentOffset(entity, i);
                    PropertyGrid::EndFree();
                    ImGui::PopID();
                    if (remove)
                        c.Sources.erase(c.Sources.begin() + i--);
                }
                PropertyGrid::BeginFree();
                if (c.Sources.size() < 256 && ImGui::SmallButton(ICON_FA_PLUS " Source"))
                    c.Sources.emplace_back();
                for (auto& warning : scene->GetConstraintWarnings())
                    ImGui::TextWrapped("%s", warning.c_str());
                PropertyGrid::EndFree();
                PropertyGrid::EndGroup();
            }
        });
    }
    void DrawAimConstraint(Entity entity, ComponentUI& ui)
    {
        const AimConstraintComponent defaults;
        const float                  sourceWeight = 1;
        const int                    defaultAim = int(defaults.AimAxis), defaultUp = int(defaults.UpAxis);
        entity.PatchComponent<AimConstraintComponent>([&](auto& c) {
            if (PropertyGrid::Begin("##Aim"))
            {
                PropertyGrid::Checkbox("Active", c.Active, &defaults.Active);
                if (PropertyGrid::Float("Weight", c.Weight, .01f, 0, 1, "%.3f", &defaults.Weight))
                    c.Weight = std::clamp(c.Weight, 0.f, 1.f);
                PropertyGrid::End();
            }
            if (PropertyGrid::BeginGroup("Sources"))
            {
                for (size_t i = 0; i < c.Sources.size(); ++i)
                {
                    ImGui::PushID(int(i));
                    auto&    source = c.Sources[i];
                    uint64_t id     = uint64_t(source.Entity);
                    if (EntityField("Target", id, ui.GetScene()))
                        source.Entity = UUID(id);
                    if (PropertyGrid::Float("Source weight", source.Weight, .01f, 0, 1000, "%.3f", &sourceWeight))
                        source.Weight = std::max(0.f, source.Weight);
                    PropertyGrid::InputText("Joint", source.Joint);
                    PropertyGrid::Vec3("Target offset", source.Offset);
                    PropertyGrid::BeginFree();
                    bool remove = ImGui::SmallButton(ICON_FA_TRASH " Remove source");
                    PropertyGrid::EndFree();
                    if (remove)
                        c.Sources.erase(c.Sources.begin() + i--);
                    ImGui::PopID();
                }
                PropertyGrid::BeginFree();
                if (c.Sources.size() < 256 && ImGui::SmallButton(ICON_FA_PLUS " Source"))
                    c.Sources.push_back({});
                PropertyGrid::EndFree();
                PropertyGrid::EndGroup();
            }
            if (PropertyGrid::BeginGroup("Axes"))
            {
                const char* axes[] = {"+X", "+Y", "+Z", "-X", "-Y", "-Z"};
                int         aim = int(c.AimAxis), up = int(c.UpAxis);
                if (PropertyGrid::Combo("Aim axis", axes, 6, aim, &defaultAim))
                {
                    c.AimAxis = ConstraintAxis(aim);
                    if (aim % 3 == up % 3)
                        c.UpAxis = ConstraintAxis((aim + 1) % 3);
                }
                if (PropertyGrid::Combo("Up axis", axes, 6, up, &defaultUp) && up % 3 != int(c.AimAxis) % 3)
                    c.UpAxis = ConstraintAxis(up);
                if (PropertyGrid::Vec3("World up", c.WorldUp, glm::vec3(0, 1, 0)) && glm::length(c.WorldUp) < 1e-6f)
                    c.WorldUp = {0, 1, 0};
                uint64_t id = uint64_t(c.UpObject);
                if (EntityField("Up object", id, ui.GetScene()))
                    c.UpObject = UUID(id);
                PropertyGrid::EndGroup();
            }
            if (PropertyGrid::BeginGroup("Limits", &c.LimitsEnabled))
            {
                PropertyGrid::Vec3("Minimum degrees", c.MinRotation, -180);
                PropertyGrid::Vec3("Maximum degrees", c.MaxRotation, 180);
                c.MaxRotation = glm::max(c.MinRotation, c.MaxRotation);
                PropertyGrid::EndGroup();
            }
            if (PropertyGrid::BeginGroup("Smoothing"))
            {
                if (PropertyGrid::Float("Max degrees/s",
                                        c.MaxAngularSpeed,
                                        1,
                                        0,
                                        10000,
                                        "%.1f (0 = unlimited)",
                                        &defaults.MaxAngularSpeed))
                    c.MaxAngularSpeed = std::max(0.f, c.MaxAngularSpeed);
                PropertyGrid::EndGroup();
            }
        });
    }
} // namespace Kans::ComponentEditors
