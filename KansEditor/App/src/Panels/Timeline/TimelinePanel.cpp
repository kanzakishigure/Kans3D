#include "TimelinePanel.h"
#include <exception>
#include <set>
#include <system_error>
#include <utility>
#include "Kans3D/Renderer/View/Sorting.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "KansEditorCore/Timeline/TimelineTiming.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <misc/cpp/imgui_stdlib.h>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/MaterialParameterCollection.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Physics/Cloth/ClothPlayback.h"
#include "Kans3D/Physics/Motion/RigidBake.h"
#include "Kans3D/Scene/Components/Components.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Timeline/TimelineAudioPlayer.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "Kans3D/Timeline/TimelineProperty.h"
#include "../../Debug/CaptureControls.h"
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

namespace Kans
{
    using namespace TimelineControls;

    namespace
    {
        constexpr float InspectorWidth = 280.0f, RulerHeight = 24.0f;

        constexpr float ListWidthLowest = 120.0f;
    } // namespace

    namespace TimelineControls
    {
        // A tooltip on the last item (also when disabled) explaining why it is locked.
        void DisabledTooltip(const char* reason)
        {
            if (reason && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", reason);
        }

        void LockedTooltip(bool locked) { DisabledTooltip(locked ? ReadOnlyReason : nullptr); }
    } // namespace TimelineControls

    float TimelinePanel::HeaderHeight() const
    {
        // The ruler and the track list's header (its add-track buttons) share one height, so the rows line up.
        return std::max(EditorTheme::Px(RulerHeight), ImGui::GetFrameHeight() + EditorTheme::Px(4.0f));
    }

    float TimelinePanel::ListWidth() const { return EditorTheme::Px(m_ListWidth); }

    void TimelinePanel::SetListWidth(float pixels)
    {
        m_ListWidth = std::max(ListWidthLowest, pixels / EditorTheme::Scale());
        ImGui::MarkIniSettingsDirty();
    }

    void TimelinePanel::InstallSettingsHandler()
    {
        // The track list's width (at scale 1), with the layout in imgui.ini.
        m_Settings.Install(
            "KansTimeline",
            [this](const char* key, const char* value) {
                if (std::strcmp(key, "ListWidth") == 0)
                    m_ListWidth = std::max(ListWidthLowest, float(std::atof(value)));
            },
            [this](ImGuiTextBuffer& buffer) { buffer.appendf("ListWidth=%.1f\n", m_ListWidth); });
    }

    double TimelinePanel::VisibleSeconds() const
    {
        const float usable = std::max(1.0f, m_CanvasWidth - EditorTheme::Px(8.0f));
        return usable / m_Zoom;
    }

    void TimelinePanel::RecordToolbarItem(const char* name)
    {
        bool enabled = !(GImGui->LastItemData.ItemFlags & ImGuiItemFlags_Disabled);
        m_ToolbarItems.push_back({name, enabled});
        if (!enabled && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s",
                              !m_Loaded                  ? "Open a timeline first." :
                              IsReadOnly()               ? ReadOnlyReason :
                              !std::strcmp(name, "Save") ? "Make a change before saving." :
                                                           "Add to scene to enable this control.");
    }

    void TimelinePanel::Draw()
    {
        if (m_Bake)
        {
            try
            {
                if (m_Bake())
                {
                    if (m_Progress)
                        m_Progress->Finish(m_BakeTask, EditorProgressState::Succeeded);
                    m_Bake = {};
                }
            }
            catch (const std::exception& ex)
            {
                m_Status = ex.what();
                if (m_Progress)
                    m_Progress->Finish(m_BakeTask, EditorProgressState::Failed, m_Status);
                m_Bake = {};
            }
        }
        m_LastDrawnFrame = ImGui::GetFrameCount();
        m_Focused        = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        Scene* scene     = GetScene();
        Refresh();
        const bool play = m_PlayMode && m_PlayMode();
        auto       status = [&] {
            const auto& message = !m_FileNotice.empty()                                 ? m_FileNotice :
                                        !m_Notice.empty() && ImGui::GetTime() < m_NoticeUntil ? m_Notice :
                                                                                                m_Status;
            if (message.empty())
                return;
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(message.c_str());
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", message.c_str());
        };
        TimelinePlayerComponent defaults;
        auto*                   c = Component();
        if (!c)
            c = &defaults;
        const bool open     = m_Loaded;
        bool readOnly = false;
        if (open)
        {
            m_Follow.Update(m_Owner ? scene : nullptr, m_Asset, play, ImGui::GetTime());
            readOnly = IsReadOnly();
            m_Active = m_Follow.GetMode() == TimelineFollow::Mode::Following ? TimelineSectionsAt(m_Data, m_Follow.Time()) :
                                                                              TimelineActiveSections {};
            const auto& io = ImGui::GetIO();
            if (m_Focused && !readOnly && io.KeyCtrl && !io.WantTextInput)
            {
                if (ImGui::IsKeyPressed(ImGuiKey_Z, true))
                    io.KeyShift ? Redo() : Undo();
                else if (ImGui::IsKeyPressed(ImGuiKey_Y, true))
                    Redo();
            }
            if (m_Playing && !readOnly)
            {
                // Playing is not a seek: the audio keeps its schedule unless the playhead wraps.
                const bool seek = m_AudioSeek;
                double     next = m_Time + io.DeltaTime * std::max(0.0, c->Speed);
                // With audio as the clock, the playhead follows the music as the running player does.
                if (m_Data.Warp.Keys.empty() && m_Audio && m_AudioPlaying &&
                    c->ClockSource == TimelineClockSource::Audio && c->Speed > 0)
                    if (const auto clock = m_Audio->GetClockTime(c->AudioClockTrack))
                        next = *clock;
                bool wrapped = false;
                if (next >= m_Data.Length)
                {
                    wrapped = c->Loop;
                    next = c->Loop ? std::fmod(next, std::max(m_Data.Length, 1e-6)) : m_Data.Length, m_Playing = c->Loop;
                }
                SetPlayhead(next);
                m_AudioSeek = seek || wrapped;
            }
        }
        else
            m_Active = {};

        if (open && m_Data.PatternPreset)
        {
            DrawNavigation();
            if (!m_Data.PatternPreset)
                return;
            ImGui::BeginDisabled(readOnly);
            if (ImGui::Button("Save preset"))
                Save();
            LockedTooltip(readOnly);
            ImGui::SameLine();
            status();
            if (ImGui::BeginChild("##patternEditor", {std::min(EditorTheme::Px(520), ImGui::GetContentRegionAvail().x), 0}))
                DrawInspector();
            ImGui::EndChild();
            ImGui::EndDisabled();
            m_History.Settle(m_Data, ImGui::IsAnyItemActive());
            return;
        }

        // The regions, as Unreal's Sequencer: the toolbar along the top; the track list on the left (its add-track
        // buttons above it) and the time area on the right, split by a draggable divider; the transport under the
        // list and the visible-range bar under the time area; the selected item's editor at the right edge.
        using EditorTheme::Px;
        const ImVec2 origin   = ImGui::GetCursorScreenPos();
        const ImVec2 avail    = ImGui::GetContentRegionAvail();
        const float  spacing  = Px(4.0f);
        const float  barRow   = ImGui::GetFrameHeight() + Px(6.0f);
        const float  right    = origin.x + std::max(avail.x, 1.0f);
        const float  bottom   = origin.y + std::max(avail.y, barRow * 3.0f);
        const float  top      = origin.y + 2 * barRow + spacing;
        const float  rowsEnd  = bottom - barRow - spacing;
        const float  mainEnd  = std::max(origin.x + Px(200.0f), right - Px(InspectorWidth) - spacing);
        const float  divider  = Px(6.0f);
        const float  list     = std::clamp(ListWidth(), Px(ListWidthLowest), std::max(Px(ListWidthLowest), mainEnd - origin.x - divider - Px(160.0f)));
        const float  timeLeft = origin.x + list + divider;
        m_Layout              = {};
        m_Layout.Toolbar      = {origin.x, origin.y, right, origin.y + 2 * barRow};
        m_Layout.List         = {origin.x, top, origin.x + list, rowsEnd};
        m_Layout.Divider      = {origin.x + list, top, timeLeft, rowsEnd};
        m_Layout.TimeArea     = {timeLeft, top, mainEnd, rowsEnd};
        m_Layout.Transport    = {origin.x, rowsEnd + spacing, origin.x + list, bottom};
        m_Layout.RangeBar     = {timeLeft, rowsEnd + spacing, mainEnd, bottom};
        m_Layout.Inspector    = {mainEnd + spacing, top, right, rowsEnd};
        m_ToolbarItems.clear();

        ImGui::SetCursorScreenPos(m_Layout.Toolbar.Min);
        auto previous = m_File;
        DrawNavigation();
        if (previous != m_File || m_Loaded != open)
            return;
        ImGui::SetCursorScreenPos({origin.x, origin.y + barRow});
        DrawToolbar(open);
        if (open)
            UpdatePreview();

        const auto rows      = open ? Rows() : std::vector<Row> {};
        const float rowHeight = ImGui::GetFrameHeight() + Px(4.0f);
        const auto child     = [](const char* id, const ImRect& rect, ImGuiWindowFlags flags = 0) {
            ImGui::SetCursorScreenPos(rect.Min);
            return ImGui::BeginChild(id, {std::max(rect.GetWidth(), 1.0f), std::max(rect.GetHeight(), 1.0f)}, ImGuiChildFlags_None,
                                     flags | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        };
        ImGui::SetCursorScreenPos(m_Layout.List.Min);
        if (open ? child("##names", m_Layout.List) :
                   ImGui::BeginChild("##emptyNames", {list, ImMax(1.f, m_Layout.List.GetHeight())}))
        {
            DrawListHeader(open, readOnly, scene);
            if (open)
                DrawNames(rows, rowHeight);
            else
            {
                ImGui::SetCursorPos({Px(6), HeaderHeight() + Px(6)});
                if (!m_Status.empty())
                    ImGui::TextWrapped("%s", m_Status.c_str());
                else if (m_Owner && !m_Asset.IsValid())
                    ImGui::TextWrapped("This Timeline Player has no timeline yet.");
                else if (m_Asset.IsValid())
                    ImGui::TextWrapped("Waiting for the timeline source.");
                DrawChoices(false);
            }
        }
        ImGui::EndChild();

        // The divider: dragging it sets the track list's width, kept in imgui.ini.
        ImGui::SetCursorScreenPos(m_Layout.Divider.Min);
        ImGui::InvisibleButton("##ListDivider", {std::max(m_Layout.Divider.GetWidth(), 1.0f), std::max(m_Layout.Divider.GetHeight(), 1.0f)});
        if (ImGui::IsItemActivated())
            m_DividerGrab = ImGui::GetIO().MousePos.x - m_Layout.Divider.Min.x;
        if (ImGui::IsItemActive())
            SetListWidth(ImGui::GetIO().MousePos.x - m_DividerGrab - origin.x);
        const bool overDivider = ImGui::IsItemHovered() || ImGui::IsItemActive();
        if (overDivider)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        {
            const float x = IM_ROUND(m_Layout.Divider.GetCenter().x);
            ImGui::GetWindowDrawList()->AddLine({x, top}, {x, rowsEnd},
                                                overDivider ? Color(EditorTheme::Colors().Accent) : ImGui::GetColorU32(ImGuiCol_Separator),
                                                overDivider ? Px(2.0f) : 1.0f);
        }

        if (child("##canvas", m_Layout.TimeArea))
        {
            if (open)
            {
                DrawCanvas(rows, rowHeight);
                DrawSectionDrop(rows, rowHeight);
            }
            else
            {
                ImGui::SetCursorPos({Px(8), HeaderHeight() + Px(8)});
                ImGui::TextWrapped("Or drop a timeline file here");
                ImGui::SetCursorPos({0, 0});
                const ImVec2 at = ImGui::GetCursorScreenPos();
                ImGui::GetWindowDrawList()->AddRectFilled(at, {at.x + ImGui::GetContentRegionAvail().x, at.y + HeaderHeight()},
                                                          Color(EditorTheme::Colors().Raised));
                m_CanvasWidth = ImGui::GetContentRegionAvail().x;
            }
        }
        ImGui::EndChild();

        if (!open && ImGui::BeginDragDropTargetCustom({origin, {right, bottom}}, ImGui::GetID("##dropTimeline")))
        {
            if (auto payload = Kans::AcceptPanelDrop("asset_payload"))
            {
                auto file =
                    std::filesystem::u8path(std::string(static_cast<const char*>(payload->Data), payload->DataSize));
                if (file.extension() == ".timeline")
                    OpenFile(file);
                else
                    Notice("Drop a .timeline file here.");
            }
            ImGui::EndDragDropTarget();
        }
        if (child("##transport", m_Layout.Transport))
            DrawTransport(open);
        ImGui::EndChild();
        if (child("##range", m_Layout.RangeBar))
            DrawRangeBar(open);
        ImGui::EndChild();
        if (child("##status", {mainEnd + spacing, rowsEnd + spacing, right, bottom}))
            status();
        ImGui::EndChild();

        ImGui::SetCursorScreenPos(m_Layout.Inspector.Min);
        if (ImGui::BeginChild("##inspector", {std::max(m_Layout.Inspector.GetWidth(), 1.0f), std::max(m_Layout.Inspector.GetHeight(), 1.0f)}, ImGuiChildFlags_Borders))
        {
            if (open)
            {
                ImGui::BeginDisabled(readOnly);
                DrawInspector();
                ImGui::EndDisabled();
            }
        }
        ImGui::EndChild();
        if (!open)
            return;
        if (!readOnly && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::IsAnyItemActive())
        {
            if (ImGui::GetIO().KeyCtrl)
            {
                if (ImGui::IsKeyPressed(ImGuiKey_C))
                    EditSelection(Operation::Copy);
                if (ImGui::IsKeyPressed(ImGuiKey_V))
                    EditSelection(Operation::Paste);
                if (ImGui::IsKeyPressed(ImGuiKey_D))
                    EditSelection(Operation::Duplicate);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_Delete))
                DeleteSelection();
            if (ImGui::IsKeyPressed(ImGuiKey_Space))
                SetPlaying(!m_Playing);
        }
        // After the frame's edits and playhead moves: the preview's audio follows them, and the
        // frame's edits become one undo step once no drag or field is active.
        UpdatePreviewAudio();
        m_History.Settle(m_Data, m_KeyGesture || m_Drag != DragKind::None || ImGui::IsAnyItemActive());
        if (m_EditPreset.IsValid())
        {
            for (const auto& choice : m_Choices)
                if (choice.ID == m_EditPreset)
                {
                    OpenFile(choice.SourcePath);
                    break;
                }
            m_EditPreset = {};
        }
        if (m_Enter)
        {
            EnterSubsequence(*m_Enter);
            m_Enter.reset();
        }
    }

    void TimelinePanel::DrawListHeader(bool open, bool readOnly, Scene* scene)
    {
        // Above the track list, as tall as the ruler: the add-track buttons.
        using EditorTheme::Px;
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddRectFilled(at, {at.x + ImGui::GetContentRegionAvail().x, at.y + HeaderHeight()},
                                                  Color(EditorTheme::Colors().Raised));
        ImGui::SetCursorScreenPos({at.x + Px(4.0f), at.y + (HeaderHeight() - ImGui::GetFrameHeight()) * 0.5f});
        ImGui::BeginDisabled(!open || readOnly);
        if (ImGui::Button(ICON_FA_PLUS " " ICON_FA_MUSIC "##AudioTrack"))
            AddAudioTrack();
        RecordToolbarItem("Audio track");
        if (readOnly)
            LockedTooltip(readOnly);
        else if (open && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("A 2D audio track (drop an audio clip here to add one with it)");
        if (open && !readOnly && ImGui::BeginDragDropTarget())
        {
            if (const auto* payload = Kans::AcceptPanelDrop("asset_payload"))
                if (const AssetID clip = AudioChoice(*payload); clip.IsValid())
                    AddAudioClip(AddAudioTrack(), clip, Snap(m_Time));
            ImGui::EndDragDropTarget();
        }
        ImGui::SameLine();
        if (ImGui::Button("+ Sequence"))
            ImGui::OpenPopup("Sequence");
        RecordToolbarItem("Sequence");
        if (ImGui::BeginPopup("Sequence"))
        {
            if (ImGui::MenuItem(ICON_FA_CHART_LINE "  Pattern track"))
            {
                AddPatternTrack();
            }
            if (ImGui::MenuItem("Fade", nullptr, false, !m_Data.Fade))
            {
                SetKey(m_Data.Fade.emplace().Curve, 0, glm::vec4(0));
                Single({RowKind::Fade, 0, 0});
                Changed();
            }
            if (ImGui::MenuItem("Time warp", nullptr, false, m_Data.Warp.Keys.empty()))
            {
                SetKey(m_Data.Warp, 0, glm::vec4(0));
                SetKey(m_Data.Warp, m_Data.Length, glm::vec4(float(m_Data.Length)));
                SelectWarp(0);
                Changed();
            }
            for (auto& choice : m_Choices)
                if (choice.Type == AssetType::Timeline && MenuChoice(choice))
                    AddSubsequence(choice.ID);
            ImGui::EndPopup();
        }
        const bool collections = open && scene && !scene->GetMaterialParameterCollections().empty();
        if (collections)
        {
            ImGui::SameLine(0.0f, Px(2.0f));
            if (ImGui::Button(ICON_FA_PLUS " " ICON_FA_SLIDERS "##MaterialParameterTrack"))
                ImGui::OpenPopup("##materialParameterTrack");
            RecordToolbarItem("Material parameter track");
            if (readOnly)
                LockedTooltip(readOnly);
            else if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Material parameter track");
        }
        ImGui::EndDisabled();
        if (collections && ImGui::BeginPopup("##materialParameterTrack"))
        {
            for (const auto& id : scene->GetMaterialParameterCollections())
                if (const auto asset = scene->GetMaterialParameterCollection(id))
                {
                    const auto& collection = asset->GetData();
                    if (ImGui::BeginMenu(collection.Name.c_str()))
                    {
                        for (const auto& p : collection.Parameters)
                        {
                            const auto path   = "MaterialParameters." + collection.Name + "." + p.Name;
                            const bool exists = std::any_of(m_Data.Properties.begin(),
                                                            m_Data.Properties.end(),
                                                            [&](const auto& track) { return track.Path == path; });
                            if (ImGui::BeginMenu(p.Name.c_str(), !exists))
                            {
                                const bool keyed = ImGui::MenuItem("Keyframed");
                                const bool clock =
                                    p.Type == MaterialParameterType::Scalar && ImGui::MenuItem("Timeline time");
                                if (keyed || clock)
                                {
                                    TimelinePropertyTrack track;
                                    track.Path            = path;
                                    track.UseTimelineTime = clock;
                                    if (keyed)
                                        SetKey(track.Curve,
                                               std::clamp(Snap(m_Time), 0.0, m_Data.Length),
                                               scene->GetMaterialParameter(collection.Name, p.Name)
                                                   .value_or(p.Default));
                                    m_Data.Properties.push_back(std::move(track));
                                    Changed();
                                }
                                ImGui::EndMenu();
                            }
                        }
                        ImGui::EndMenu();
                    }
                }
            ImGui::EndPopup();
        }
        ImGui::SetCursorScreenPos(at);
    }

    std::string TimelinePanel::FollowPillLabel() const
    {
        const bool following = m_Follow.GetMode() == TimelineFollow::Mode::Following;
        std::string label    = following ? std::string(ICON_FA_EYE "  Following ") + m_Follow.FollowedName() :
                                           std::string(ICON_FA_LOCK "  Not playing in this scene");
        if (following && m_Follow.Targets().size() > 1)
            label += "  " ICON_FA_CARET_DOWN;
        return label;
    }

    void TimelinePanel::DrawToolbar(bool open)
    {
        using EditorTheme::Px;
        const bool  locked = open && IsReadOnly();
        const float y      = ImGui::GetCursorScreenPos().y + Px(3.0f);
        const float left   = ImGui::GetCursorScreenPos().x;
        ImGui::SetCursorScreenPos({left + Px(4.0f), y});
        // The actions on the left; with no timeline open they are all disabled.
        ImGui::BeginDisabled(!open || !m_Dirty || locked);
        if (ImGui::Button(ICON_FA_FLOPPY_DISK "  Save"))
            Save();
        RecordToolbarItem("Save");
        ImGui::EndDisabled();
        LockedTooltip(locked);
        ImGui::SameLine();
        ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical);
        ImGui::SameLine();
        ImGui::BeginDisabled(!open || locked || !m_Owner);
        if (m_AutoKey)
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, .24f, .22f, 1));
        bool armed = m_AutoKey;
        bool toggle = ImGui::Checkbox("Auto key", &armed);
        if (m_AutoKey)
            ImGui::PopStyleColor();
        if (toggle)
            SetAutoKey(armed, m_AddTracks);
        RecordToolbarItem("Auto key");
        if (open && !m_Owner && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Add to scene to record changes to bound entities.");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(Px(132));
        int mode = int(m_AddTracks);
        if (ImGui::Combo("##AutoTracks", &mode, "Existing tracks\0Add tracks\0"))
            m_AddTracks = mode != 0;
        RecordToolbarItem("Auto key mode");
        ImGui::SameLine();
        bool preview = m_Previewing;
        if (ImGui::Checkbox("Preview", &preview))
            SetPreview(preview);
        RecordToolbarItem("Preview");
        if (open && !m_Owner && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Add to scene to preview bound entities.");
        else if (locked)
            LockedTooltip(locked);
        else if (ImGui::IsItemHovered())
            ImGui::SetTooltip(
                "Shows the timeline in the scene at the playhead; the scene is restored when preview ends.");
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!open || !m_Previewing || locked);
        bool camera = m_ViewingCamera;
        if (ImGui::Checkbox(ICON_FA_VIDEO " Cuts", &camera) && m_ViewThrough)
            m_ViewThrough(m_ViewingCamera = camera);
        RecordToolbarItem("Cuts");
        if (locked)
            LockedTooltip(locked);
        else if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s",
                              !m_Owner      ? "Add to scene to use camera cuts." :
                              !m_Previewing ? "Enable Preview to use camera cuts." :
                                              "View the preview through the primary camera");
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!open || locked);
        ImGui::Checkbox(ICON_FA_MAGNET, &m_SnapEnabled);
        m_Layout.Magnet = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
        RecordToolbarItem("Snap");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Snap (hold Alt to invert)");
        ImGui::SameLine();
        m_Layout.MissingTempo = open && m_SnapMode != SnapMode::Frame && m_Data.Tempo.empty();
        if (ImGui::Button(m_Layout.MissingTempo ? "No tempo - add marker###time" : "Time###time"))
            ImGui::OpenPopup("Timing");
        m_Layout.TimingButton = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
        ImGui::SetNextWindowSizeConstraints({Px(380), 0}, {Px(500), Px(580)});
        if (ImGui::BeginPopup("Timing"))
        {
            DrawTiming();
            ImGui::EndPopup();
        }
        RecordToolbarItem("Time");
        if (locked)
            LockedTooltip(locked);
        else if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Ruler, tempo, snapping and key on grid");
        ImGui::SameLine();
        float length = float(m_Data.Length), rate = float(m_Data.FrameRate);
        ImGui::SetNextItemWidth(Px(70.0f));
        if (ImGui::DragFloat("##length", &length, 0.05f, 0.1f, 3600.0f, "%.2f s"))
            m_Data.Length = std::max(0.1f, length), Changed();
        RecordToolbarItem("Length");
        if (locked)
            LockedTooltip(locked);
        else if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Length");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(Px(60.0f));
        if (ImGui::DragFloat("##fps", &rate, 0.1f, 1.0f, 240.0f, "%.0f fps"))
            m_Data.FrameRate = std::max(1.0f, rate), Changed();
        RecordToolbarItem("Frame rate");
        LockedTooltip(locked);
        ImGui::EndDisabled();
        UpdateSavedStatus(m_Service, m_File, m_Status);

    }

    void TimelinePanel::DrawChoices(bool menu)
    {
        auto              players = Players();
        std::set<AssetID> assigned;
        for (auto player : players)
            assigned.insert(player.GetComponent<TimelinePlayerComponent>().Timeline);
        std::vector<std::filesystem::path> files;
        if (menu)
            for (auto& file : m_Files)
            {
                std::error_code ec;
                auto            id = FileID(file);
                if ((!id.IsValid() || !assigned.count(id)) && std::filesystem::is_regular_file(file, ec))
                    files.push_back(file);
            }
        bool search = menu && players.size() + files.size() >= 10;
        if (search)
        {
            if (ImGui::IsWindowAppearing())
            {
                m_Filter.clear();
                ImGui::SetKeyboardFocusHere();
            }
            ImGui::SetNextItemWidth(-1);
            ImGui::InputTextWithHint("##search", "Search timelines", &m_Filter);
        }
        auto item = [&](const std::string& label, bool current, const std::string& key) {
            if (search && !ImStristr(label.c_str(), nullptr, m_Filter.c_str(), nullptr))
                return false;
            ImGui::PushID(key.c_str());
            bool picked = menu ? ImGui::MenuItem((label + "###open").c_str(), nullptr, current) :
                                 ImGui::Selectable((label + "###open").c_str(), current);
            ImGui::PopID();
            return picked;
        };
        for (auto player : players)
        {
            auto id    = player.GetComponent<TimelinePlayerComponent>().Timeline;
            auto file  = SourcePath(id);
            auto label = (id.IsValid() ? (file.empty() ? "Missing timeline" : file.stem().u8string()) : "No timeline") +
                         " (" + player.GetComponent<TagComponent>().Tag + ")";
            if (item(label, m_Owner == player.GetUUID(), std::to_string(uint64_t(player.GetUUID()))))
            {
                OpenPlayer(player, true);
                if (ShowTimeline)
                    ShowTimeline();
            }
        }
        for (auto& file : files)
            if (item(file.stem().u8string() + " (not in the scene)", !m_Owner && file == m_File, file.u8string()))
                OpenFile(file);
        if (menu)
            ImGui::Separator();
        bool play = m_PlayMode && m_PlayMode();
        ImGui::BeginDisabled(play);
        if (menu ? ImGui::MenuItem("New timeline...") : ImGui::Button("New timeline"))
            CreateAsset();
        ImGui::EndDisabled();
        if (play && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Stop Play to create a timeline.");
    }

    void TimelinePanel::DrawNavigation()
    {
        using EditorTheme::Px;
        auto arrow = [&](bool forward) {
            bool disabled = (forward ? m_Forward : m_Back).empty();
            ImGui::BeginDisabled(disabled);
            if (ImGui::ArrowButton(forward ? "##forward" : "##back", forward ? ImGuiDir_Right : ImGuiDir_Left))
                Navigate(forward);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s",
                                  disabled ? "Open another timeline to build history." :
                                  forward  ? "Forward" :
                                             "Back");
            ImGui::SameLine();
        };
        arrow(false);
        arrow(true);
        ImGui::Checkbox("Pin", &m_Pinned);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Keep this timeline open");
        if (!m_Parents.empty())
        {
            ImGui::SameLine();
            if (ImGui::Button(("< " + m_Parents.back().File.stem().u8string() + "###parent").c_str()))
                LeaveSubsequence();
        }
        if (!m_Owner && m_Loaded && m_Parents.empty())
        {
            ImGui::SameLine();
            std::error_code error;
            bool            exists = std::filesystem::is_regular_file(m_File, error);
            const char*     reason =
                !exists                    ? "Restore the missing timeline file first." :
                !GetScene()                ? "Open a scene first." :
                m_PlayMode && m_PlayMode() ? "Stop Play to add a player." :
                !m_Asset.IsValid()         ? "Wait for the timeline to build or import it in the Content Browser." :
                                             nullptr;
            ImGui::BeginDisabled(reason);
            if (ImGui::Button("Add to scene"))
            {
                StopPreview();
                auto entity = GetScene()->CreateEntity(m_File.stem().u8string());
                if (m_Hierarchy.PrefabRoot)
                    GetScene()->SetParent(entity, GetScene()->GetEntityByUUID(m_Hierarchy.PrefabRoot), {}, false);
                entity.AddComponent<TimelinePlayerComponent>().Timeline = m_Asset;
                m_Owner                                                 = entity.GetUUID();
                m_Hierarchy.SetSelected(entity);
            }
            ImGui::EndDisabled();
            DisabledTooltip(reason);
        }
        if (m_Loaded && m_Follow.ReadOnly())
        {
            ImGui::SameLine();
            DrawFollowPill();
        }
        ImGui::SameLine();
        float width = std::clamp(ImGui::GetContentRegionAvail().x, Px(100), Px(300));
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImMax(0.f, ImGui::GetContentRegionAvail().x - width));
        std::string label = m_File.empty() ? "No timeline" : m_File.stem().u8string();
        if (Component())
            label += " (" + GetScene()->GetEntityByUUID(m_Owner).GetComponent<TagComponent>().Tag + ")";
        else if (m_Loaded)
            label += " (not in the scene)";
        if (HasChanges())
            label = "* " + label;
        ImGui::SetNextItemWidth(width);
        bool shown = ImGui::BeginCombo("##timeline", label.c_str(), ImGuiComboFlags_HeightLarge);
        if (shown)
        {
            DrawChoices(true);
            ImGui::EndCombo();
        }
        m_Layout.AssetName = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
    }

    void TimelinePanel::DrawTransport(bool open)
    {
        // Under the track list: go to start, play / pause, go to end, and the playhead's time and frame.
        using EditorTheme::Px;
        const bool locked = open && IsReadOnly();
        ImGui::SetCursorScreenPos({ImGui::GetWindowPos().x + Px(4.0f), ImGui::GetWindowPos().y + Px(3.0f)});
        ImGui::BeginDisabled(!open || locked);
        if (ImGui::Button(ICON_FA_BACKWARD_FAST))
            SetPlayhead(0);
        RecordToolbarItem("Go to start");
        LockedTooltip(locked);
        ImGui::SameLine();
        if (ImGui::Button(m_Playing ? ICON_FA_PAUSE "###PlayPause" : ICON_FA_PLAY "###PlayPause"))
            SetPlaying(!m_Playing);
        RecordToolbarItem("Play");
        LockedTooltip(locked);
        ImGui::SameLine();
        if (ImGui::Button(ICON_FA_FORWARD_FAST))
            SetPlayhead(m_Data.Length);
        RecordToolbarItem("Go to end");
        LockedTooltip(locked);
        ImGui::EndDisabled();
        DrawRecord();
        if (!open || (!m_Owner && m_Follow.ReadOnly()))
            return;
        ImGui::SameLine();
        const double fps  = m_Data.FrameRate > 0 ? m_Data.FrameRate : 30;
        const double time = DisplayTime();
        ImGui::AlignTextToFramePadding();
        m_Layout.Readout = Seconds(time) + "  " ICON_FA_FILM " " + std::to_string(std::lround(time * fps));
        if (auto beat = TimelineBeat(m_Data.Tempo, time))
            m_Layout.Readout += "  " + std::to_string(beat->Bar) + "." + std::to_string(beat->Beat);
        ImGui::TextUnformatted(m_Layout.Readout.c_str());
    }

    void TimelinePanel::DrawRangeBar(bool open)
    {
        // Under the time area: the visible part of the timeline as a thumb on a track. Dragging the thumb pans,
        // dragging its ends zooms; the visible range's start and end in seconds on either side.
        using EditorTheme::Px;
        const auto&    p      = EditorTheme::Colors();
        const ImGuiIO& io     = ImGui::GetIO();
        auto*          draw   = ImGui::GetWindowDrawList();
        const ImVec2   at     = ImGui::GetWindowPos();
        const ImVec2   size   = ImGui::GetWindowSize();
        const double   shown  = VisibleSeconds();
        const std::string from = Seconds(m_Scroll), to = Seconds(m_Scroll + shown);
        const float    label  = ImGui::CalcTextSize("0000.00 s").x + Px(8.0f);
        const float    height = std::min(size.y - Px(6.0f), ImGui::GetFrameHeight() - Px(4.0f));
        const ImRect   track {at.x + label, at.y + (size.y - height) * 0.5f, at.x + size.x - label, at.y + (size.y + height) * 0.5f};
        m_Layout.RangeTrack = track;
        draw->AddRectFilled(track.Min, track.Max, Color(p.Raised), Px(3.0f));
        const float textY = at.y + (size.y - ImGui::GetFontSize()) * 0.5f;
        draw->AddText({track.Min.x - Px(4.0f) - ImGui::CalcTextSize(from.c_str()).x, textY}, Color(p.TextDim), from.c_str());
        draw->AddText({track.Max.x + Px(4.0f), textY}, Color(p.TextDim), to.c_str());
        if (!open || track.GetWidth() < Px(24.0f))
        {
            m_RangeDrag = RangeDrag::None;
            return;
        }
        // The bar spans the timeline and whatever is in view beyond it; kept while a drag lasts.
        if (m_RangeDrag == RangeDrag::None)
        {
            m_RangeFrom = std::min(0.0, m_Scroll);
            m_RangeTo   = std::max(m_Data.Length, m_Scroll + shown);
        }
        const double span    = std::max(1e-6, m_RangeTo - m_RangeFrom);
        const auto   toX     = [&](double t) { return track.Min.x + float((t - m_RangeFrom) / span) * track.GetWidth(); };
        const auto   toTime  = [&](float x) { return m_RangeFrom + double(x - track.Min.x) / track.GetWidth() * span; };
        const float  handle  = Px(6.0f);
        float        x0 = toX(m_Scroll), x1 = toX(m_Scroll + shown);
        if (x1 - x0 < handle * 3.0f)
            x1 = x0 + handle * 3.0f;
        m_Layout.RangeThumb = {x0, track.Min.y, x1, track.Max.y};
        const ImRect start {x0, track.Min.y, x0 + handle, track.Max.y}, end {x1 - handle, track.Min.y, x1, track.Max.y},
            body {x0 + handle, track.Min.y, x1 - handle, track.Max.y};
        const auto button = [&](const char* id, const ImRect& rect, RangeDrag kind) {
            ImGui::SetCursorScreenPos(rect.Min);
            ImGui::InvisibleButton(id, {std::max(rect.GetWidth(), 1.0f), std::max(rect.GetHeight(), 1.0f)});
            if (ImGui::IsItemActivated())
            {
                m_RangeDrag       = kind;
                m_RangeGrab       = io.MousePos.x;
                m_RangeGrabScroll = m_Scroll;
                m_RangeGrabEnd    = m_Scroll + shown;
            }
            if (kind != RangeDrag::Pan && (ImGui::IsItemHovered() || ImGui::IsItemActive()))
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            return ImGui::IsItemHovered() || ImGui::IsItemActive();
        };
        const bool hot = button("##RangeStart", start, RangeDrag::Start) | button("##RangeEnd", end, RangeDrag::End) |
                         button("##RangeBody", body, RangeDrag::Pan);
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            m_RangeDrag = RangeDrag::None;
        const float usable  = std::max(1.0f, m_CanvasWidth - Px(8.0f));
        const double lowest = usable / 2000.0, highest = usable / 10.0; // The zoom's limits, in seconds shown.
        const double moved  = double(io.MousePos.x - m_RangeGrab) / track.GetWidth() * span;
        switch (m_RangeDrag)
        {
            case RangeDrag::Pan:
                m_Scroll = std::max(-0.5, m_RangeGrabScroll + moved);
                break;
            case RangeDrag::Start: {
                // The end stays: the start sets how much is shown.
                const double begin = std::clamp(toTime(io.MousePos.x), m_RangeGrabEnd - highest, m_RangeGrabEnd - lowest);
                m_Zoom             = float(usable / (m_RangeGrabEnd - begin));
                m_Scroll           = std::max(-0.5, m_RangeGrabEnd - usable / m_Zoom);
                break;
            }
            case RangeDrag::End: {
                const double finish = std::clamp(toTime(io.MousePos.x), m_RangeGrabScroll + lowest, m_RangeGrabScroll + highest);
                m_Zoom              = float(usable / (finish - m_RangeGrabScroll));
                break;
            }
            default:
                break;
        }
        if (m_RangeDrag != RangeDrag::None)
            m_UserScrolledAt = ImGui::GetTime(); // A following window leaves the view alone for a moment.
        draw->AddRectFilled(m_Layout.RangeThumb.Min, m_Layout.RangeThumb.Max,
                            Color(hot || m_RangeDrag != RangeDrag::None ? p.Accent : p.TextDim, hot ? 0.8f : 0.55f), Px(3.0f));
        draw->AddLine({start.Max.x, track.Min.y + Px(3.0f)}, {start.Max.x, track.Max.y - Px(3.0f)}, Color(p.Panel), 1.0f);
        draw->AddLine({end.Min.x, track.Min.y + Px(3.0f)}, {end.Min.x, track.Max.y - Px(3.0f)}, Color(p.Panel), 1.0f);
    }

    void TimelinePanel::DrawFollowPill()
    {
        using EditorTheme::Px;
        const auto& p         = EditorTheme::Colors();
        const bool  following = m_Follow.GetMode() == TimelineFollow::Mode::Following;
        const auto& targets   = m_Follow.Targets();
        const bool  choose    = following && targets.size() > 1;
        // The play tone (as in the band) while following; dim while nothing plays the timeline.
        const ImVec4 tone  = following ? p.TypeModel : p.TextDim;
        const std::string label = FollowPillLabel();
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, ImGui::GetFrameHeight() * 0.5f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {Px(EditorTheme::Space3), ImGui::GetStyle().FramePadding.y});
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4 {tone.x, tone.y, tone.z, 0.18f});
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4 {tone.x, tone.y, tone.z, choose ? 0.30f : 0.18f});
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4 {tone.x, tone.y, tone.z, choose ? 0.40f : 0.18f});
        ImGui::PushStyleColor(ImGuiCol_Text, following ? p.Text : p.TextDim);
        if (ImGui::Button((label + "###follow").c_str()) && choose)
            ImGui::OpenPopup("##FollowTargets");
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar(2);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s%s",
                              ReadOnlyReason,
                              choose ? "\nSeveral entities play this timeline: choose which one to follow." : "");
        if (ImGui::BeginPopup("##FollowTargets"))
        {
            for (const auto& target : targets)
            {
                ImGui::PushID(int(uint64_t(target.Entity) & 0x7fffffff));
                if (ImGui::Selectable(target.Name.empty() ? "(unnamed)" : target.Name.c_str(),
                                      target.Entity == m_Follow.Followed()))
                    m_Follow.Follow(target.Entity);
                ImGui::PopID();
            }
            ImGui::EndPopup();
        }
    }
} // namespace Kans
