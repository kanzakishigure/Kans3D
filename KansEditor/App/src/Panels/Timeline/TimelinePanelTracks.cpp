#include "TimelinePanel.h"
#include <exception>
#include <stdexcept>
#include <utility>
#include "Kans3D/Renderer/View/Sorting.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "KansEditorCore/Timeline/TimelineTiming.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <misc/cpp/imgui_stdlib.h>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/AudioClipData.h"
#include "Kans3D/Asset/Runtime/MaterialParameterCollection.h"
#include "Kans3D/Asset/Runtime/ModelData.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Physics/Cloth/ClothPlayback.h"
#include "Kans3D/Physics/Motion/RigidBake.h"
#include "Kans3D/Scene/Components/Components.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "Kans3D/Timeline/TimelineProperty.h"
#include "KansEditorCore/Timeline/TimelineScriptFields.h"
#include "Components/ComponentEditors.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Workspace/EditorProgress.h"
#include "KansEditorCore/Scene/EntityNames.h"
#include "KansEditorCore/UI/SourceBuild.h"
#include "UI/Docking/PanelFocus.h"
#include "TimelineFieldPreview.h"
#include "UI/Fields/AssetChoiceRow.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/PropertyGrid.h"
#include "UI/Widgets/TimelineKeys.h"
#include "TimelinePanelControls.h"

namespace Kans::TimelineControls
{
    // A clip is laid out by its length, which a file that was never imported does not tell: choosing one
    // imports it with the menu left open, then it can be added.
    bool MenuChoice(const EditorAssetChoice& choice)
    {
        if (choice.Imported)
            return ImGui::MenuItem(choice.Name.c_str());
        AssetChoiceRow(choice, false, ImGuiSelectableFlags_DontClosePopups);
        return false;
    }

    bool DraggingTimeline()
    {
        auto* payload = ImGui::GetDragDropPayload();
        return payload && payload->IsDataType("asset_payload") &&
               std::filesystem::u8path(std::string(static_cast<const char*>(payload->Data), payload->DataSize))
                       .extension() == ".timeline";
    }

    std::string PropertyLabel(const std::string& path)
    {
        auto label = path.substr(path.find('.') + 1);
        for (size_t i = 1; i < label.size(); ++i)
            if (label[i] == '.')
                label[i] = ' ';
            else if (label[i] >= 'A' && label[i] <= 'Z' && label[i - 1] >= 'a' && label[i - 1] <= 'z')
                label.insert(i++, " ");
        return label;
    }
} // namespace Kans::TimelineControls

namespace Kans
{
    using namespace TimelineControls;

    std::vector<std::string> TimelinePanel::CommonProperties(const std::vector<std::string>& members) const
    {
        std::vector<std::string> paths;
        if (members.empty())
            return paths;
        auto offer = [&](std::string path) {
            if (path == "Sprite.Sprite" || path == "Camera.Output")
                return;
            glm::vec4 v {};
            for (const auto& id : members)
                if (!BoundEntity(id) || !TimelineProperty(*GetScene(), BoundEntity(id), path, v, false))
                    return;
            paths.push_back(path);
        };
        for (const auto& path : TimelinePropertyPaths())
            offer(path);
        if (auto entity = BoundEntity(members.front()))
            for (auto& path : EntityRecordPaths(entity))
                offer(path);
        for (auto& track : m_Data.Properties)
            if (!track.Binding.empty() && std::find(paths.begin(), paths.end(), track.Path) == paths.end())
                offer(track.Path);
        return paths;
    }

    void TimelinePanel::AddMembers(std::vector<std::string>& members, const std::string& binding)
    {
        auto* component = Component();
        if (!component)
            return;
        std::vector<std::string> selected;
        for (auto [kind, index] : m_Tracks)
            if (kind == RowKind::Binding && index < m_Data.Bindings.size())
                selected.push_back(m_Data.Bindings[index].ID);
        if (!binding.empty() && std::find(selected.begin(), selected.end(), binding) == selected.end())
            selected = {binding};
        auto add = [&](const std::string& id) {
            if (std::find(members.begin(), members.end(), id) == members.end())
                members.push_back(id);
        };
        auto visit = [&](auto&& self, Entity e) -> void {
            if (!selected.empty())
            {
                for (const auto& id : selected)
                    if (BoundEntity(id) == e)
                        add(id);
            }
            else if (m_Hierarchy.IsSelected(e) && e.GetUUID() != m_Owner)
            {
                auto found = std::find_if(m_Data.Bindings.begin(), m_Data.Bindings.end(),
                                          [&](auto& entry) { return BoundEntity(entry.ID) == e; });
                if (found != m_Data.Bindings.end())
                    add(found->ID);
                else
                {
                    auto name = e.GetComponent<TagComponent>().Tag;
                    if (name.empty())
                        name = "Member";
                    auto id = name;
                    for (int n = 2; component->Bindings.count(id) || std::any_of(m_Data.Bindings.begin(),
                         m_Data.Bindings.end(), [&](auto& b) { return b.ID == id || b.Name == id; }); ++n)
                        id = name + std::to_string(n);
                    m_Data.Bindings.push_back({id, id});
                    component->Bindings[id] = e.GetUUID();
                    add(id);
                }
            }
            for (Entity child : GetScene()->GetChildren(e))
                self(self, child);
        };
        for (Entity root : GetScene()->GetRootEntities())
            visit(visit, root);
        for (const auto& id : selected)
            add(id);
    }

    void TimelinePanel::AddPatternTrack(const std::string& binding)
    {
        auto& track = m_Data.Patterns.emplace_back();
        AddMembers(track.Members, binding);
        auto paths = CommonProperties(track.Members);
        track.Path = paths.empty() ? "Transform.Rotation" : paths.front();
        AddPatternClip(m_Data.Patterns.size() - 1);
    }

    void TimelinePanel::DrawNames(const std::vector<Row>& rows, float rowHeight)
    {
        const bool  locked = IsReadOnly();
        const auto& p    = EditorTheme::Colors();
        auto*       draw = ImGui::GetWindowDrawList();
        // Rows sit at the same fixed pitch and vertical scroll as the canvas, so names and tracks line up.
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const float  w      = ImGui::GetContentRegionAvail().x;
        const float  ruler  = HeaderHeight();
        const float  height = std::max(ImGui::GetContentRegionAvail().y, 1.0f);
        if (ImGui::IsWindowHovered() && ImGui::GetIO().MouseWheel != 0)
            m_RowScroll -= ImGui::GetIO().MouseWheel * rowHeight * 2.0f;
        m_RowScroll = ClampRowScroll(m_RowScroll, rows.size(), rowHeight, height - ruler);
        ImGui::PushClipRect({origin.x, origin.y + ruler}, {origin.x + w, origin.y + height}, true);
        for (size_t r = 0; r < rows.size(); ++r)
        {
            const auto&  row = rows[r];
            const ImVec2 rowStart {origin.x, origin.y + ruler + r * rowHeight - m_RowScroll};
            m_Layout.ListRows.push_back(rowStart.y);
            if (rowStart.y + rowHeight < origin.y + ruler || rowStart.y > origin.y + height)
                continue;
            ImGui::PushID(int(r));
            const bool header = row.Kind == RowKind::Subsequence || row.Kind == RowKind::Warp ||
                                row.Kind == RowKind::Binding || row.Kind == RowKind::Events ||
                                row.Kind == RowKind::Cuts;
            if (header)
                draw->AddRectFilled(
                    rowStart, {rowStart.x + w, rowStart.y + rowHeight - 1}, Color(p.Hover), EditorTheme::Px(3.0f));
            std::string label;
            switch (row.Kind)
            {
                case RowKind::Warp:
                    label = ICON_FA_CHART_LINE "  Time warp";
                    break;
                case RowKind::Subsequence:
                    label = ICON_FA_FILM "  Subsequence";
                    break;
                case RowKind::Binding: {
                    const auto& b      = m_Data.Bindings[row.Track];
                    Entity      entity = BoundEntity(b.ID);
                    label = std::string(b.Kind == TimelineBindingKind::Spawnable ? ICON_FA_CUBES : ICON_FA_CUBE) +
                            "  " + b.Name +
                            (b.Kind == TimelineBindingKind::Spawnable ? "" :
                             entity                                   ? "  (" + EntityLabel(entity) + ")" :
                                                                        "  Not bound");
                    break;
                }
                case RowKind::Transform:
                    label = "    Transform";
                    break;
                case RowKind::Animation:
                    label = m_Data.Animations[row.Track].Sprites ? "    Sprite Animation" : "    Animation";
                    break;
                case RowKind::Space:
                    label = "    Space switches";
                    break;
                case RowKind::Activation:
                    label = "    Active";
                    break;
                case RowKind::Particle:
                    label = "    Particles";
                    break;
                case RowKind::Fade:
                    label = ICON_FA_CHART_LINE "  Fade";
                    break;
                case RowKind::Property:
                    label = "    " + m_Data.Properties[row.Track].Path;
                    if (const auto& track = m_Data.Properties[row.Track]; !track.FieldType.empty())
                    {
                        auto target = FindField(BoundEntity(track.Binding), track, m_Service);
                        if (!target.Slot)
                            label = "Off  " + track.Path;
                        else
                        {
                            label = "    " + target.Name;
                            if (track.InstanceID)
                                label += " (Script " + std::to_string(target.Number) + ")";
                            if (m_Previewing && !track.Curve.Keys.empty())
                                label +=
                                    "  " + PreviewValue(track, track.Sample(TimelineMap(m_Data.Warp, m_Time)));
                        }
                    }
                    if (const auto path = MaterialParameterPath(m_Data.Properties[row.Track].Path))
                    {
                        label = std::string(path->first) + "." + std::string(path->second);
                        if (m_Data.Properties[row.Track].UseTimelineTime)
                            label += " (Timeline time)";
                    }
                    break;
                case RowKind::Pattern:
                    label = ICON_FA_CHART_LINE "  Pattern  " + PropertyLabel(m_Data.Patterns[row.Track].Path);
                    break;
                case RowKind::Audio: {
                    const auto& track = m_Data.Audio[row.Track];
                    label = (row.Binding.empty() ? std::string(ICON_FA_MUSIC "  Audio") : std::string("    Audio")) +
                            "  " + (track.Bus.empty() ? std::string(MasterAudioBus) : track.Bus);
                    break;
                }
                case RowKind::Events:
                    label = ICON_FA_FLAG "  Events";
                    break;
                case RowKind::Cuts:
                    label = ICON_FA_VIDEO "  Camera cuts";
                    break;
            }
            ImGui::SetCursorScreenPos(
                {rowStart.x + EditorTheme::Px(6.0f), rowStart.y + (rowHeight - ImGui::GetFrameHeight()) * 0.5f});
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label.c_str());
            if (row.Kind == RowKind::Property && !m_Data.Properties[row.Track].FieldType.empty() &&
                ImGui::IsItemHovered())
                ImGui::SetTooltip("%s\nScript effects are visible only in Play.%s",
                                  m_Data.Properties[row.Track].Path.c_str(),
                                  label.rfind("Off", 0) == 0 ? "\nScript or field unavailable. Right-click to repair." :
                                                               "");
            if (row.Kind == RowKind::Cuts && !m_Active.CameraCuts.empty())
            {
                // The cut the running player shows now.
                const auto& cut = m_Data.CameraCuts[m_Active.CameraCuts.front()];
                for (const auto& b : m_Data.Bindings)
                    if (b.ID == cut.Binding)
                    {
                        ImGui::SameLine();
                        ImGui::TextColored(p.TypeScene, ICON_FA_VIDEO " %s", b.Name.c_str());
                    }
            }
            if (row.Kind == RowKind::Transform)
            {
                // Keys the bound entity's current transform at the playhead.
                ImGui::SameLine(w - ImGui::GetFrameHeight());
                bool bound = bool(BoundEntity(row.Binding));
                ImGui::BeginDisabled(locked || !bound);
                if (ImGui::SmallButton(ICON_FA_KEY))
                    KeyTransform(BoundEntity(row.Binding));
                ImGui::EndDisabled();
                if (locked)
                    LockedTooltip(locked);
                else if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("%s",
                                      bound ? "Key the entity's transform at the playhead" :
                                              "Bind an entity in the scene to key its transform.");
            }
            bool overButton = false;
            if (row.Kind == RowKind::Audio)
            {
                // Mute toggles at once (one undo step); a click elsewhere on the row selects the track.
                const bool muted = m_Data.Audio[row.Track].Mute;
                ImGui::SameLine(w - ImGui::GetFrameHeight());
                ImGui::BeginDisabled(locked);
                ImGui::PushStyleColor(ImGuiCol_Text, muted ? p.Warning : p.TextDim);
                if (ImGui::SmallButton(muted ? ICON_FA_VOLUME_XMARK "###mute" : ICON_FA_VOLUME_HIGH "###mute"))
                {
                    auto settings = m_Data.Audio[row.Track];
                    settings.Mute = !muted;
                    if (!TimelineAudioEditing::SetTrack(m_Data, row.Track, settings))
                        Changed();
                }
                ImGui::PopStyleColor();
                overButton = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
                ImGui::EndDisabled();
                if (locked)
                    LockedTooltip(locked);
                else if (overButton)
                    ImGui::SetTooltip(muted ? "Unmute the track" : "Mute the track");
            }
            ImGui::SetCursorScreenPos(rowStart);
            ImGui::InvisibleButton("##row", {w, rowHeight}, ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonLeft);
            const bool editable =
                row.Kind != RowKind::Binding && row.Kind != RowKind::Warp && row.Kind != RowKind::Subsequence;
            if (m_Tracks.count({row.Kind, row.Track}))
                draw->AddRectFilled(rowStart, {rowStart.x + w, rowStart.y + rowHeight}, Color(p.Accent, .25f));
            if ((editable || row.Kind == RowKind::Binding) && !locked && !overButton && ImGui::IsItemClicked(ImGuiMouseButton_Left))
                SelectTrack(row.Kind, row.Track, ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift);
            if (!locked && ImGui::BeginPopupContextItem("##rowmenu"))
            {
                if (row.Kind == RowKind::Property && !m_Data.Properties[row.Track].FieldType.empty())
                    DrawScriptMenu(row.Binding, &m_Data.Properties[row.Track]);
                if (editable && ImGui::MenuItem("Select all in track"))
                    SelectTrack(row.Kind, row.Track, ImGui::GetIO().KeyCtrl, true);
                if (editable && ImGui::MenuItem("Paste at playhead", nullptr, false, !m_Clipboard.Items.empty()))
                {
                    if (!m_Tracks.count({row.Kind, row.Track}))
                        SelectTrack(row.Kind, row.Track);
                    EditSelection(Operation::Paste);
                }
                if (row.Kind == RowKind::Binding)
                {
                    DrawAddTrackMenu(row.Binding);
                    ImGui::Separator();
                    Entity picked = m_Hierarchy.GetSelected();
                    if (ImGui::MenuItem("Bind the selected entity", nullptr, false, bool(picked) && Component()))
                        GetScene()->GetEntityByUUID(m_Owner).PatchComponent<TimelinePlayerComponent>(
                            [&](auto& c) { c.Bindings[row.Binding] = picked.GetUUID(); }),
                            m_PlayerDirty = true;
                    if (ImGui::MenuItem(ICON_FA_TRASH "  Remove binding and its tracks"))
                    {
                        const auto id    = row.Binding;
                        const auto erase = [&](auto& tracks) {
                            tracks.erase(std::remove_if(tracks.begin(),
                                                        tracks.end(),
                                                        [&](const auto& t) { return t.Binding == id; }),
                                         tracks.end());
                        };
                        erase(m_Data.Geometry), erase(m_Data.Transforms), erase(m_Data.Animations),
                            erase(m_Data.Spaces), erase(m_Data.Activations), erase(m_Data.Properties),
                            erase(m_Data.Particles), erase(m_Data.Audio);
                        for (auto& track : m_Data.Patterns)
                            track.Members.erase(std::remove(track.Members.begin(), track.Members.end(), id),
                                                track.Members.end());
                        m_Data.Bindings.erase(m_Data.Bindings.begin() + long(row.Track));
                        Single({});
                        Changed();
                    }
                }
                else if (row.Kind != RowKind::Events && row.Kind != RowKind::Cuts &&
                         ImGui::MenuItem(ICON_FA_TRASH "  Remove track"))
                {
                    switch (row.Kind)
                    {
                        case RowKind::Warp:
                            m_Data.Warp.Keys.clear();
                            break;
                        case RowKind::Subsequence: {
                            auto& sections = m_Data.Subsequences;
                            if (const auto group = sections[row.Track].Row)
                                sections.erase(std::remove_if(sections.begin(),
                                                              sections.end(),
                                                              [group](const auto& s) { return s.Row == group; }),
                                               sections.end());
                            else
                                sections.erase(sections.begin() + row.Track);
                            break;
                        }
                        case RowKind::Transform:
                            m_Data.Transforms.erase(m_Data.Transforms.begin() + long(row.Track));
                            break;
                        case RowKind::Animation:
                            m_Data.Animations.erase(m_Data.Animations.begin() + long(row.Track));
                            break;
                        case RowKind::Space:
                            m_Data.Spaces.erase(m_Data.Spaces.begin() + long(row.Track));
                            break;
                        case RowKind::Activation:
                            m_Data.Activations.erase(m_Data.Activations.begin() + long(row.Track));
                            break;
                        case RowKind::Particle:
                            m_Data.Particles.erase(m_Data.Particles.begin() + long(row.Track));
                            break;
                        case RowKind::Fade:
                            m_Data.Fade.reset();
                            break;
                        case RowKind::Property:
                            m_Data.Properties.erase(m_Data.Properties.begin() + long(row.Track));
                            break;
                        case RowKind::Pattern:
                            m_Data.Patterns.erase(m_Data.Patterns.begin() + row.Track);
                            break;
                        case RowKind::Audio:
                            m_Data.Audio.erase(m_Data.Audio.begin() + long(row.Track));
                            break;
                        default:
                            break;
                    }
                    Single({});
                    Changed();
                }
                ImGui::EndPopup();
            }
            ImGui::PopID();
        }
        // Blank space under the track names also accepts audio.
        ImGui::SetCursorScreenPos({origin.x, origin.y + ruler + rows.size() * rowHeight - m_RowScroll});
        const ImVec2 rest = ImGui::GetContentRegionAvail();
        ImGui::InvisibleButton("##drop", {std::max(rest.x, 1.0f), std::max(rest.y, ImGui::GetFrameHeight())});
        if (rows.size() <= 2)
            draw->AddText(
                {ImGui::GetItemRectMin().x + EditorTheme::Px(6.0f), ImGui::GetItemRectMin().y + EditorTheme::Px(4.0f)},
                Color(p.TextDim),
                m_Owner ? "Drop entities here to animate them" : "Add to scene to bind entities");
        if (!locked && !DraggingTimeline() && ImGui::BeginDragDropTarget())
        {
            // An audio clip from the Content Browser starts a 2D audio track at the playhead.
            if (const auto* payload = Kans::AcceptPanelDrop("asset_payload"))
                if (const AssetID clip = AudioChoice(*payload); clip.IsValid())
                    AddAudioClip(AddAudioTrack(), clip, Snap(m_Time));

            ImGui::EndDragDropTarget();
        }
        ImGui::PopClipRect();
    }

    void TimelinePanel::DrawSimulationActions(Entity e)
    {
        if (!PropertyGrid::BeginGroup("Simulation cache"))
            return;
        auto found = std::find_if(
            m_Data.Bindings.begin(), m_Data.Bindings.end(), [&](const auto& b) { return BoundEntity(b.ID) == e; });
        bool bound  = found != m_Data.Bindings.end();
        bool cached = e.HasComponent<GeometryCacheComponent>();
        if (PropertyGrid::Row(""))
        {
            const char* reason = !bound       ? "Open a timeline bound to this entity." :
                                 IsReadOnly() ? ReadOnlyReason :
                                 m_Bake       ? "Wait for the current simulation to finish." :
                                                nullptr;
            ImGui::BeginDisabled(reason || cached);
            if (ImGui::SmallButton("Bake simulation"))
                BeginBake(found->ID);
            ImGui::EndDisabled();
            DisabledTooltip(reason ? reason : cached ? "Clear the existing cache before baking again." : nullptr);
            ImGui::SameLine();
            ImGui::BeginDisabled(reason || !cached);
            if (ImGui::SmallButton("Clear cache"))
            {
                e.RemoveComponent<GeometryCacheComponent>();
                Changed();
            }
            ImGui::EndDisabled();
            DisabledTooltip(reason ? reason : !cached ? "Bake the simulation to create a cache first." : nullptr);
        }
        if (!bound)
            PropertyGrid::Text("Binding", "Open the bound timeline");
        PropertyGrid::EndGroup();
    }

    void TimelinePanel::BeginBake(const std::string& binding)
    {
        auto               e     = BoundEntity(binding);
        auto               scene = GetScene();
        if (!scene || !e || IsReadOnly() || m_Bake)
            return;
        if (!std::isfinite(m_Data.Length * m_Data.FrameRate) || m_Data.Length < 0 || m_Data.FrameRate <= 0 ||
            m_Data.Length * m_Data.FrameRate >= UINT32_MAX - 4)
        {
            m_Status = "Invalid simulation length or frame rate";
            return;
        }
        Ref<ClothPlayback> cloth;
        Ref<RigidBake>     rigid;
        try
        {
            if (e.HasComponent<ClothComponent>())
            {
                auto r = scene->GetClothState(e);
                if (!r || !r->BindingValid || !r->Stream)
                    throw std::runtime_error("Preview cloth to load its mesh first");
                cloth           = CreateRef<ClothPlayback>(*r, e.GetComponent<ClothComponent>(), m_Data.FrameRate);
                cloth->Interval = m_Data.SnapshotInterval;
                cloth->Budget   = m_Data.ReplayBudget;
                if (!Component())
                    throw std::runtime_error("Missing timeline player");
                cloth->BindInputs(*scene, e.GetUUID(), m_Data, *Component(), m_Player.get());
            }
            else
                rigid = CreateRef<RigidBake>(*scene, e.GetUUID(), binding, m_Data.FrameRate);
        }
        catch (const std::exception& ex)
        {
            m_Status = ex.what();
            return;
        }
        if (m_Progress)
            m_BakeTask = m_Progress->Begin(EditorProgressCategory::Import, "Bake simulation");
        m_BakingBinding = binding;
        m_BakedThrough  = 0;
        auto owner  = m_Owner;
        auto id     = e.GetUUID();
        auto frames = uint32_t(std::floor(m_Data.Length * m_Data.FrameRate)) + 1;
        m_Bake      = [=, frame = 0u, cache = Ref<GeometryCache>()]() mutable {
            if (IsReadOnly() || GetScene() != scene || owner != m_Owner || !BoundEntity(binding) ||
                BoundEntity(binding).GetUUID() != id)
                throw std::runtime_error("Simulation binding changed");
            auto end = std::min(frames, frame + 4);
            if (cloth)
                cache = cloth->Bake(end, cache);
            else
                while (frame < end)
                {
                    rigid->Next();
                    ++frame;
                }
            frame = end;
            m_BakedThrough = std::min(m_Data.Length, frame / m_Data.FrameRate);
            if (m_Progress)
                m_Progress->Update(m_BakeTask, binding, frame, frames);
            if (frame < frames)
                return false;
            auto target = BoundEntity(binding);
            if (cloth)
            {
                if (target.HasComponent<GeometryCacheComponent>())
                    throw std::runtime_error("Clear existing cache first");
                GeometryCacheComponent c;
                c.Product = cache;
                target.AddComponent<GeometryCacheComponent>(c);
            }
            else
                m_Data.Transforms.push_back(std::move(rigid->Track));
            Changed();
            return true;
        };
    }

    void TimelinePanel::DrawScriptMenu(const std::string& binding, TimelinePropertyTrack* repair)
    {
        auto e = BoundEntity(binding);
        if (!e || !e.HasComponent<ScriptComponent>() || !ImGui::BeginMenu(repair ? "Repair field" : "Script"))
            return;
        const auto& entries = e.GetComponent<ScriptComponent>().Entries;
        const auto& choices = ScriptChoices(m_Service);
        if (choices.empty())
            ImGui::TextDisabled("Build scripts to list exposed fields.");
        for (size_t i = 0; i < entries.size(); ++i)
        {
            const auto& entry    = entries[i];
            const bool  repeated = std::count_if(entries.begin(), entries.end(), [&](const auto& other) {
                                      return other.ClassName == entry.ClassName;
                                  }) > 1;
            const auto  title    = entry.ClassName + (repeated ? " (Script " + std::to_string(i + 1) + ")" : "");
            if (!ImGui::BeginMenu(title.c_str()))
                continue;
            for (const auto& field : choices)
                if (field.Class == entry.ClassName && (!repair || repair->FieldType == field.Type))
                {
                    const auto path = "Script/" + entry.ClassName + "/" + field.Name;
                    const auto slot = repeated ? entry.InstanceID : 0;
                    const bool used =
                        std::any_of(m_Data.Properties.begin(), m_Data.Properties.end(), [&](const auto& row) {
                            return row.Binding == binding && row.Path == path && row.InstanceID == slot;
                        });
                    if (!ImGui::MenuItem(field.Name.c_str(), nullptr, false, !used))
                        continue;
                    if (repair)
                    {
                        repair->Path       = path;
                        repair->InstanceID = slot;
                    }
                    else
                    {
                        TimelinePropertyTrack track {binding, path, {}, false, field.Type, slot};
                        SetKey(track.Curve, 0, {});
                        if (field.Type == "bool" || field.Type == "int")
                            track.Curve.Keys.front().Interpolation = TimelineInterpolation::Constant;
                        m_Data.Properties.push_back(std::move(track));
                        Single({RowKind::Property, m_Data.Properties.size() - 1, 0});
                    }
                    Changed();
                }
            ImGui::EndMenu();
        }
        ImGui::EndMenu();
    }
    void TimelinePanel::DrawAddTrackMenu(const std::string& binding)
    {
        DrawScriptMenu(binding, nullptr);
        if (auto e = BoundEntity(binding))
        {
            auto& tracks = m_Data.Transforms;
            auto  track  = std::find_if(tracks.begin(), tracks.end(), [&](auto& t) { return t.Binding == binding; });
            bool  cloth  = e.HasComponent<ClothComponent>();
            if (cloth || e.HasComponent<RigidBodyComponent>())
            {
                if (cloth && ImGui::BeginMenu("Simulation settings"))
                {
                    int interval = int(m_Data.SnapshotInterval), budget = int(m_Data.ReplayBudget);
                    if (ImGui::InputInt("Snapshot interval", &interval))
                        m_Data.SnapshotInterval = uint32_t(std::max(1, interval)), Changed();
                    if (ImGui::InputInt("Replay budget", &budget))
                        m_Data.ReplayBudget = uint32_t(std::max(1, budget)), Changed();
                    ImGui::EndMenu();
                }
                bool cached =
                    cloth ? e.HasComponent<GeometryCacheComponent>() : track != tracks.end() && track->SimulationBake;
                if (ImGui::MenuItem(
                        "Bake simulation", nullptr, false, !m_Bake && !cached && (cloth || track == tracks.end())))
                    BeginBake(binding);
                if (ImGui::MenuItem("Clear cache", nullptr, false, !m_Bake && cached))
                {
                    if (cloth)
                        e.RemoveComponent<GeometryCacheComponent>();
                    else
                        tracks.erase(track);
                    Changed();
                }
            }
            if (e.HasComponent<GeometryCacheComponent>())
            {
                auto& sections = m_Data.Geometry;
                auto  g = std::find_if(sections.begin(), sections.end(), [&](auto& v) { return v.Binding == binding; });
                if (g == sections.end())
                {
                    if (ImGui::MenuItem(ICON_FA_FILM "  Geometry cache section"))
                    {
                        sections.push_back({binding, 0, m_Data.Length});
                        Changed();
                    }
                }
                else if (ImGui::BeginMenu(ICON_FA_FILM "  Geometry cache section"))
                {
                    if (ImGui::InputDouble("Start", &g->Start) | ImGui::InputDouble("End", &g->End) |
                        ImGui::InputDouble("Offset", &g->Offset) | ImGui::InputDouble("Rate", &g->Rate) |
                        ImGui::Checkbox("Loop", &g->Loop))
                        Changed();
                    if (ImGui::MenuItem("Remove section"))
                    {
                        sections.erase(g);
                        Changed();
                    }
                    ImGui::EndMenu();
                }
            }
        }
        if (ImGui::MenuItem(ICON_FA_ARROWS_MOVE "  Transform track"))
            m_Data.Transforms.push_back({binding, false}), Changed();
        if (ImGui::MenuItem(ICON_FA_IMAGE "  Sprite Animation"))
        {
            m_Data.Animations.push_back({binding, {}, {}, true});
            Changed();
        }
        if (ImGui::MenuItem(ICON_FA_PERSON_RUNNING "  Animation track"))
            m_Data.Animations.push_back({binding}), Changed();
        if (std::none_of(m_Data.Spaces.begin(), m_Data.Spaces.end(), [&](auto& t) { return t.Binding == binding; }) &&
            ImGui::MenuItem("Space switch track"))
            m_Data.Spaces.push_back({binding}), Changed();
        if (ImGui::MenuItem(ICON_FA_EYE "  Activation track"))
            m_Data.Activations.push_back({binding, {{0, m_Data.Length}}}), Changed();
        if (ImGui::MenuItem(ICON_FA_CHART_LINE "  Pattern track"))
        {
            AddPatternTrack(binding);
        }
        if (ImGui::MenuItem(ICON_FA_MUSIC "  Audio track"))
            AddAudioTrack(binding);
        if (ImGui::BeginMenu(ICON_FA_SLIDERS "  Property track"))
        {
            if (auto e = BoundEntity(binding);
                e && e.HasComponent<SpriteRendererComponent>() && ImGui::MenuItem("Sprite"))
            {
                TimelinePropertyTrack track;
                track.Binding = binding;
                track.Path    = "Sprite.Sprite";
                TimelineKey key;
                key.Time          = std::clamp(Snap(m_Time), 0.0, m_Data.Length);
                key.Interpolation = TimelineInterpolation::Constant;
                key.Sprite        = e.GetComponent<SpriteRendererComponent>().Sprite;
                track.Curve.Keys.push_back(key);
                m_Data.Properties.push_back(std::move(track));
                Changed();
            }
            for (const auto& path : CommonProperties({binding}))
                if (ImGui::MenuItem((PropertyLabel(path) + "##" + path).c_str()))
                {
                    m_Data.Properties.push_back({binding, path});
                    Changed();
                }
            ImGui::Separator();
            ImGui::SetNextItemWidth(EditorTheme::Px(200.0f));
            ImGui::InputTextWithHint(
                "##path", "Light.Intensity, Material.0.Glow", m_PropertyPath, sizeof(m_PropertyPath));
            if (ImGui::Button("Add") && m_PropertyPath[0])
            {
                TimelinePropertyTrack track;
                track.Binding = binding;
                track.Path    = m_PropertyPath;
                m_Data.Properties.push_back(track);
                Changed();
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndMenu();
        }
    }
} // namespace Kans
