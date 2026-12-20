#include <fstream>
#include <misc/cpp/imgui_stdlib.h>
#include "Kans3D/Animation/AnimationProduct.h"
#include "Kans3D/Animation/ContactTracks.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Components/ComponentEditors.h"
#include "RetargetEditor.h"
#include "UI/EditorIcons.h"
#include "UI/PropertyGrid.h"

namespace Kans
{
    void RetargetEditor::Draw(ComponentUI&                                             ui,
                              const std::function<void(const std::filesystem::path&)>& saved,
                              const std::vector<ClipRetargetSettings>*                 settings)
    {
        using namespace ComponentEditors;
        auto& p       = Profile;
        bool  changed = false;
        if (ImGui::Button("Save"))
        {
            std::ofstream file(Path);
            file << SerializeRetargetProfile(p);
            file.close();
            if (file)
                saved(Path);
            else
                Status = "Save failed";
        }
        ImGui::SameLine();
        bool exportClip = ImGui::Button("Export retargeted clip");
        ImGui::TextWrapped("%s", Status.c_str());
        if (PropertyGrid::BeginCard("Retarget", ICON_FA_LINK, "Retarget Profile"))
        {
            if (PropertyGrid::BeginGroup("Skeletons"))
            {
                auto pick = [&](const char* label, AssetType type, AssetID& id, auto& asset) {
                    if (ui.AssetPicker(label, type, id))
                    {
                        asset.reset();
                        changed = true;
                    }
                    if (!asset && id.IsValid() && ui.GetAssets())
                    {
                        using A      = std::remove_const_t<typename std::decay_t<decltype(asset)>::element_type>;
                        auto request = ui.GetAssets()->Request<A>(id);
                        if (request.IsReady())
                        {
                            asset   = request.Asset;
                            changed = true;
                        }
                        else if (request.Error)
                            Status = request.Error->Message;
                    }
                };
                pick("Source", AssetType::Skeleton, p.Source.Skeleton, Source);
                pick("Target", AssetType::Skeleton, p.Target.Skeleton, Target);
                pick("Preview clip", AssetType::AnimationClip, Clip, Motion);
                PropertyGrid::EndGroup();
            }
            const auto* s = Source ? &Source->GetData() : nullptr;
            const auto* t = Target ? &Target->GetData() : nullptr;
            if (s && t && ImGui::Button("Auto-map chains and joints"))
            {
                auto missing = AutoMap(p, *s, *t);
                Status       = std::to_string(missing.size()) + " unmapped";
                for (auto& j : missing)
                    Status += " " + j;
                changed = true;
            }
            if (changed)
                Baked.reset();
            if (s && t && Motion)
            {
                auto& clip = Motion->GetData();
                try
                {
                    auto contacts = settings ? FindClipRetarget(*settings, &clip) : clip.Contacts.get();
                    if (contacts)
                        ImGui::Text("Contact tracks for export: %zu", contacts->Tracks.size());
                    if (!Baked || exportClip)
                        Baked = BakeRetarget(p, *s, *t, clip, {}, contacts);
                    if (exportClip)
                    {
                        auto data = EncodeAnimationClipProduct(*Baked);
                        if (auto* error = std::get_if<AssetError>(&data))
                            Status = error->Message;
                        else
                        {
                            auto& bytes = std::get<std::vector<std::byte>>(data);
                            auto  path  = Path;
                            path.replace_extension(".animclip");
                            for (int i = 2; std::filesystem::exists(path); ++i)
                                path = Path.parent_path() / (Path.stem().string() + std::to_string(i) + ".animclip");
                            std::ofstream file(path, std::ios::binary);
                            file.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                            file.close();
                            if (file)
                                saved(path);
                            else
                                Status = "Export failed";
                        }
                    }
                    if (Playing && clip.Duration > 0)
                        Time = float(std::fmod(Time + ImGui::GetIO().DeltaTime, clip.Duration));
                    if (PropertyGrid::Begin("Preview"))
                    {
                        if (PropertyGrid::Row("Time"))
                        {
                            ImGui::SetNextItemWidth(-EditorTheme::Px(70));
                            ImGui::SliderFloat("##Time", &Time, 0, float(clip.Duration));
                            ImGui::SameLine();
                            if (ImGui::Button(Playing ? "Pause" : "Play"))
                                Playing = !Playing;
                        }
                        PropertyGrid::End();
                    }
                    AnimationPose a, b;
                    SampleAnimation(*s, BindAnimationClip(*s, clip), Time, false, a);
                    SampleAnimation(*t, BindAnimationClip(*t, *Baked), Time, false, b);
                    BuildModelPose(*s, a);
                    BuildModelPose(*t, b);
                    auto  at    = ImGui::GetCursorScreenPos();
                    float width = ImGui::GetContentRegionAvail().x;
                    ImGui::Dummy({width, 200});
                    auto draw = [&](const SkeletonData& rig, const AnimationPose& pose, float x, ImVec4 color) {
                        glm::vec2 low(FLT_MAX), high(-FLT_MAX);
                        auto      project = [&](int i) {
                            auto v = pose.Model[i][3];
                            return glm::vec2(v.x + .35f * v.z, -v.y);
                        };
                        for (int i = 0; i < int(pose.Model.size()); ++i)
                        {
                            low  = glm::min(low, project(i));
                            high = glm::max(high, project(i));
                        }
                        float scale = std::min(155.f / std::max(.001f, high.y - low.y),
                                               width * .42f / std::max(.001f, high.x - low.x));
                        auto  point = [&](int i) {
                            auto v = (project(i) - (low + high) * .5f) * scale;
                            return ImVec2(at.x + x * width + v.x, at.y + 110 + v.y);
                        };
                        auto* list = ImGui::GetWindowDrawList();
                        list->AddText(
                            {at.x + width * x - 26, at.y}, ImGui::GetColorU32(color), x < .5f ? "Source" : "Target");
                        for (int i = 0; i < int(pose.Model.size()); ++i)
                        {
                            int parent = rig.Joints[i].Parent;
                            if (parent >= 0)
                                list->AddLine(point(parent), point(i), ImGui::GetColorU32(color), 2);
                            list->AddCircleFilled(point(i), 3, ImGui::GetColorU32(color));
                        }
                    };
                    draw(*s, a, .25f, EditorTheme::Colors().TextDim);
                    draw(*t, b, .75f, EditorTheme::Colors().Accent);
                }
                catch (const std::exception& e)
                {
                    Status = e.what();
                }
            }
            else if (exportClip)
                Status = "Choose both skeletons and a preview clip";
            changed  = false;
            auto rig = [&](const char* title, RetargetRig& r, const SkeletonData* skeleton) {
                if (!PropertyGrid::BeginGroup(title))
                    return;
                changed |= JointCombo("Root", r.Root, skeleton);
                changed |= JointCombo("Pelvis", r.Pelvis, skeleton);
                int remove = -1;
                PropertyGrid::BeginFree();
                if (ImGui::BeginTable("Chains",
                                      4,
                                      ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
                                          ImGuiTableFlags_SizingStretchSame))
                {
                    for (auto label : {"Name", "Start", "End"})
                        ImGui::TableSetupColumn(label, ImGuiTableColumnFlags_WidthStretch);
                    ImGui::TableSetupColumn("##delete", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
                    ImGui::TableHeadersRow();
                    for (int i = 0; i < int(r.Chains.size()); ++i)
                    {
                        ImGui::PushID(i);
                        auto& c = r.Chains[i];
                        ImGui::TableNextColumn();
                        ImGui::SetNextItemWidth(-FLT_MIN);
                        auto old = c.Name;
                        if (ImGui::InputText("##name", &c.Name))
                        {
                            if (!old.empty())
                                for (auto& m : p.Maps)
                                {
                                    auto& link = (&r == &p.Source) ? m.Source : m.Target;
                                    if (link == old)
                                        link = c.Name;
                                }
                            changed = true;
                        }
                        auto selectJoint = [&](const char* label, std::string& name) {
                            ImGui::TableNextColumn();
                            ImGui::SetNextItemWidth(-FLT_MIN);
                            if (ImGui::BeginCombo(label, name.c_str()))
                            {
                                if (skeleton)
                                    for (auto& j : skeleton->Joints)
                                    {
                                        const auto& key = j.Path.empty() ? j.Name : j.Path;
                                        if (ImGui::Selectable(key.c_str(), name == key))
                                        {
                                            name    = key;
                                            changed = true;
                                        }
                                    }
                                ImGui::EndCombo();
                            }
                        };
                        selectJoint("##start", c.Start);
                        selectJoint("##end", c.End);
                        ImGui::TableNextColumn();
                        if (ImGui::SmallButton(ICON_FA_TRASH))
                            remove = i;
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
                PropertyGrid::EndFree();
                if (remove >= 0)
                {
                    r.Chains.erase(r.Chains.begin() + remove);
                    changed = true;
                }
                if (PropertyGrid::Row("") && ImGui::SmallButton("Add chain"))
                    r.Chains.emplace_back();
                PropertyGrid::EndGroup();
            };
            rig("Source chains", p.Source, s);
            rig("Target chains", p.Target, t);
            if (PropertyGrid::BeginGroup("Chain mapping"))
            {
                int remove = -1;
                PropertyGrid::BeginFree();
                if (ImGui::BeginTable("Maps",
                                      6,
                                      ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
                                          ImGuiTableFlags_SizingStretchSame))
                {
                    for (auto label : {"From", "To", "FK"})
                        ImGui::TableSetupColumn(label, ImGuiTableColumnFlags_WidthStretch);
                    ImGui::TableSetupColumn("IK", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
                    ImGui::TableSetupColumn("Blend", ImGuiTableColumnFlags_WidthStretch);
                    ImGui::TableSetupColumn("##delete", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
                    ImGui::TableHeadersRow();
                    for (int i = 0; i < int(p.Maps.size()); ++i)
                    {
                        ImGui::PushID(i);
                        auto& m      = p.Maps[i];
                        auto  select = [&](const char* label, std::string& name, const RetargetRig& r) {
                            ImGui::TableNextColumn();
                            ImGui::SetNextItemWidth(-FLT_MIN);
                            if (ImGui::BeginCombo(label, name.c_str()))
                            {
                                for (auto& c : r.Chains)
                                    if (ImGui::Selectable(c.Name.c_str()))
                                    {
                                        name    = c.Name;
                                        changed = true;
                                    }
                                ImGui::EndCombo();
                            }
                        };
                        select("##From", m.Source, p.Source);
                        select("##To", m.Target, p.Target);
                        int         mode    = int(m.Mode);
                        const char* modes[] = {"Interpolated", "One-to-one", "None"};
                        ImGui::TableNextColumn();
                        ImGui::SetNextItemWidth(-FLT_MIN);
                        if (ImGui::Combo("##FK", &mode, modes, 3))
                        {
                            m.Mode  = RetargetFK(mode);
                            changed = true;
                        }
                        ImGui::TableNextColumn();
                        changed |= ImGui::Checkbox("##ik", &m.IK);
                        ImGui::TableNextColumn();
                        ImGui::SetNextItemWidth(-FLT_MIN);
                        changed |= ImGui::SliderFloat("##blend", &m.Blend, 0, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                        ImGui::TableNextColumn();
                        if (ImGui::SmallButton(ICON_FA_TRASH))
                            remove = i;
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
                PropertyGrid::EndFree();
                if (remove >= 0)
                {
                    p.Maps.erase(p.Maps.begin() + remove);
                    changed = true;
                }
                if (PropertyGrid::Row("") && ImGui::SmallButton("Add mapping"))
                    p.Maps.emplace_back();
                PropertyGrid::EndGroup();
            }
            if (s && PropertyGrid::BeginGroup("Joint mapping", nullptr, nullptr, false))
            {
                for (auto& j : s->Joints)
                {
                    auto key  = j.Path.empty() ? j.Name : j.Path;
                    auto name = p.Joints.count(key) ? p.Joints.at(key) : std::string();
                    if (JointCombo(key.c_str(), name, t))
                    {
                        p.Joints[key] = name;
                        changed       = true;
                    }
                }
                PropertyGrid::EndGroup();
            }
            if (PropertyGrid::BeginGroup("Pelvis"))
            {
                changed |= PropertyGrid::Float("Height ratio (0 = auto)", p.HeightRatio, .01f, 0, 100);
                changed |= PropertyGrid::Vec3("Scale", p.Scale, 1.f, .01f);
                PropertyGrid::EndGroup();
            }
            if (PropertyGrid::BeginGroup("Retarget pose"))
            {
                JointCombo("Joint", Joint, t);
                if (!Joint.empty())
                {
                    auto angles = p.Pose.count(Joint) ? glm::degrees(glm::eulerAngles(p.Pose.at(Joint))) : glm::vec3(0);
                    if (PropertyGrid::Vec3("Offset (deg)", angles, 0.f, .5f))
                    {
                        p.Pose[Joint] = glm::quat(glm::radians(angles));
                        changed       = true;
                    }
                    if (PropertyGrid::Row(""))
                    {
                        if (ImGui::Button("Reset"))
                        {
                            p.Pose.erase(Joint);
                            changed = true;
                        }
                        ImGui::SameLine();
                        if (t && ImGui::Button("Mirror"))
                        {
                            MirrorOffset(p, *t, Joint);
                            changed = true;
                        }
                    }
                }
                PropertyGrid::EndGroup();
            }
            if (changed)
                Baked.reset();
        }
        PropertyGrid::EndCard();
    }
} // namespace Kans
