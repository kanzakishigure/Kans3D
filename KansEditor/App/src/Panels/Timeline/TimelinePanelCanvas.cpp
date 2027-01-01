#include "TimelinePanel.h"
#include <cstdio>
#include <optional>
#include <utility>
#include "Kans3D/Physics/Motion/GeometryCache.h"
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
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Scene/Components/Components.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Timeline/TimelinePatternPhase.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "Kans3D/Timeline/TimelineProperty.h"
#include "../../UI/Widgets/CurveEditor.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Scene/EntityNames.h"
#include "UI/Docking/PanelFocus.h"
#include "TimelineFieldPreview.h"
#include "UI/Fields/AssetChoiceRow.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Widgets/TimelineKeys.h"
#include "TimelinePanelControls.h"

namespace Kans
{
    using namespace TimelineControls;

    namespace TimelineControls
    {
        // The rows scroll down until the last one sits above two empty rows (the drop zone for new bindings).
        float ClampRowScroll(float scroll, size_t rows, float rowHeight, float visible)
        {
            const float content = float(rows + 2) * rowHeight;
            return std::clamp(scroll, 0.0f, std::max(0.0f, content - visible));
        }

        std::string Seconds(double t)
        {
            char text[32];
            std::snprintf(text, sizeof(text), "%.2f s", t);
            return text;
        }
    } // namespace TimelineControls

    namespace
    {
        // The gain of a fade at `x` (0..1 of its length), as the engine shapes it.
        float FadeGain(AudioFadeCurve curve, float x)
        {
            x = std::clamp(x, 0.0f, 1.0f);
            switch (curve)
            {
                case AudioFadeCurve::EqualPower:
                    return std::sin(x * 1.5707963f);
                case AudioFadeCurve::SCurve:
                    return x * x * (3.0f - 2.0f * x);
                default:
                    return x;
            }
        }
    } // namespace

    static std::string SpaceLabel(Scene* scene, Entity e, size_t index)
    {
        if (e && e.HasComponent<MultiParentConstraintComponent>())
        {
            auto& sources = e.GetComponent<MultiParentConstraintComponent>().Sources;
            if (index < sources.size())
            {
                auto& v = sources[index];
                if (auto target = scene->GetEntityByUUID(v.Entity))
                    return EntityLabel(target) + (v.Joint.empty() ? "" : " / " + v.Joint);
            }
        }
        return "Source " + std::to_string(index + 1);
    }

    float  TimelinePanel::ToX(double time) const { return m_CanvasX + float((time - m_Scroll) * m_Zoom); }
    double TimelinePanel::ToTime(float x) const { return m_Scroll + (x - m_CanvasX) / m_Zoom; }

    void TimelinePanel::DrawRuler(ImVec2 origin, float width)
    {
        const auto& p      = EditorTheme::Colors();
        auto*       draw   = ImGui::GetWindowDrawList();
        const float height = HeaderHeight();
        draw->AddRectFilled(origin, {origin.x + width, origin.y + height}, Color(p.Raised));
        if (m_Ruler == 2 && !m_Data.Tempo.empty())
        {
            float nextLabel = origin.x;
            for (double time : TimelineGrid(
                     m_Data.Tempo, std::max(0., m_Scroll), ToTime(origin.x + width), 4, EditorTheme::Px(9.f) / m_Zoom))
            {
                auto  pos   = *TimelineBeat(m_Data.Tempo, time);
                bool  whole = pos.Fraction < 1e-8, bar = whole && pos.Beat == 1;
                float x = ToX(time);
                draw->AddLine({x,
                               origin.y + height * (bar   ? .25f :
                                                    whole ? .6f :
                                                            .8f)},
                              {x, origin.y + ImGui::GetContentRegionAvail().y},
                              Color(p.TextDim,
                                    bar   ? .57f :
                                    whole ? .3f :
                                            .13f));
                if (whole && x >= nextLabel && (bar || m_Zoom > 120))
                {
                    auto label = std::to_string(pos.Bar) + "." + std::to_string(pos.Beat);
                    draw->AddText({x + 3, origin.y + 1}, Color(p.TextDim), label.c_str());
                    nextLabel = x + ImGui::CalcTextSize(label.c_str()).x + 12;
                }
            }
        }
        else
        {
            const double fps  = m_Data.FrameRate > 0 ? m_Data.FrameRate : 30;
            double       step = 1.0 / fps;
            const double steps[] {1, 2, 5, 10, 15, 30, 60, 120, 300, 600};
            for (double s : steps)
            {
                step = s / fps;
                if (step * m_Zoom >= EditorTheme::Px(8.0f))
                    break;
            }
            // Labels at the first whole number of frames (1, 2, 5, 10...) at least 64 px apart.
            double label = step;
            for (double s : steps)
            {
                label = s / fps;
                if (label * m_Zoom >= EditorTheme::Px(64.0f))
                    break;
            }
            label = std::max(label, step);
            for (double t = std::floor(m_Scroll / step) * step; ToX(t) < origin.x + width; t += step)
            {
                if (t < 0)
                    continue;
                const float  x      = ToX(t);
                const double frames = std::round(t * fps), every = std::round(label * fps);
                const bool   major = std::fmod(frames, every) == 0;
                draw->AddLine({x, origin.y + height * (major ? 0.35f : 0.7f)},
                              {x, origin.y + height},
                              Color(p.TextDim, major ? 0.8f : 0.4f));
                if (major)
                    draw->AddText({x + 3, origin.y + 1},
                                  Color(p.TextDim),
                                  (m_Ruler == 1 ? std::to_string(std::llround(frames)) : Seconds(t)).c_str());
            }
        }
        const float end = ToX(m_Data.Length);
        draw->AddLine({end, origin.y}, {end, origin.y + height}, Color(p.Danger, 0.7f), 2.0f);
    }

    void TimelinePanel::DrawCanvas(const std::vector<Row>& rows, float rowHeight)
    {
        const auto&    p      = EditorTheme::Colors();
        const ImGuiIO& io     = ImGui::GetIO();
        auto*          draw   = ImGui::GetWindowDrawList();
        const ImVec2   origin = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x, height = std::max(ImGui::GetContentRegionAvail().y, 1.0f);
        m_CanvasX     = origin.x + EditorTheme::Px(8.0f);
        m_CanvasWidth = width;
        m_AudioBoxes.clear();
        m_ParticleBoxes.clear();
        const bool locked    = IsReadOnly();
        const bool following = m_Follow.GetMode() == TimelineFollow::Mode::Following;
        if (locked)
            m_Drag = DragKind::None;
        // Wheel scrolls the rows (together with the names), Shift+wheel or a horizontal wheel pans time,
        // Ctrl+wheel zooms around the mouse, middle drag pans time.
        if (ImGui::IsWindowHovered())
        {
            const float pan = io.MouseWheelH + (io.KeyShift ? io.MouseWheel : 0.0f);
            if (pan != 0 || ImGui::IsMouseDragging(ImGuiMouseButton_Middle) || (io.KeyCtrl && io.MouseWheel != 0))
                m_UserScrolledAt = ImGui::GetTime();
            if (io.KeyCtrl && io.MouseWheel != 0)
            {
                const double at = ToTime(io.MousePos.x);
                m_Zoom          = std::clamp(m_Zoom * std::pow(1.15f, io.MouseWheel), 10.0f, 2000.0f);
                m_Scroll        = at - (io.MousePos.x - m_CanvasX) / m_Zoom;
            }
            else
            {
                if (pan != 0)
                    m_Scroll -= pan * 40.0 / m_Zoom;
                if (!io.KeyShift && io.MouseWheel != 0)
                    m_RowScroll -= io.MouseWheel * rowHeight * 2.0f;
            }
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
                m_Scroll -= io.MouseDelta.x / m_Zoom;
            m_Scroll = std::max(-0.5, m_Scroll);
        }
        // Following: the playhead stays in view, unless the user scrolled a moment ago.
        if (following && ImGui::GetTime() - m_UserScrolledAt > 1.5)
            m_Scroll = std::max(-0.5,
                                TimelineFollow::FollowScroll(m_Scroll,
                                                             (width - EditorTheme::Px(16.0f)) / m_Zoom,
                                                             m_Follow.Time()));
        DrawRuler(origin, width);
        const float rulerHeight = HeaderHeight();
        if (!locked)
        {
            ImGui::SetCursorScreenPos(origin);
            ImGui::InvisibleButton("##ruler", {width, rulerHeight});
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Drag to scrub, Shift-drag for a key range");
            if (ImGui::IsItemActive() && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            {
                if (io.KeyShift)
                    m_BoxStart = io.MousePos;
                else
                    m_Drag = DragKind::Playhead;
            }
            if (ImGui::IsItemActive() && m_Drag == DragKind::None)
            {
                m_From = std::clamp(Snap(ToTime(std::min(io.MousePos.x, m_BoxStart.x))), 0., m_Data.Length);
                m_To   = std::clamp(Snap(ToTime(std::max(io.MousePos.x, m_BoxStart.x))), 0., m_Data.Length);
            }
            if (!m_Tracks.empty() && m_To > m_From)
                draw->AddRectFilled({ToX(m_From), origin.y}, {ToX(m_To), origin.y + height}, Color(p.Accent, .08f));
        }
        if (m_Drag == DragKind::Group)
        {
            if (ImGui::IsKeyPressed(ImGuiKey_Escape) || m_Items.empty())
                m_Drag = DragKind::None;
            else
            {
                m_MoveBy           = ToTime(io.MousePos.x) - m_DragOffset;
                m_Layout.DragDelta = MoveDelta(m_GroupFirst, m_GroupLast, m_MoveBy);
                double at          = m_GroupFirst + m_Layout.DragDelta;
                if (auto beat = TimelineBeat(m_Data.Tempo, at))
                    ImGui::SetTooltip("%.3f s   %lld.%d", at, static_cast<long long>(beat->Bar), beat->Beat);
                else
                    ImGui::SetTooltip("%.3f s", at);
            }
        }
        m_RowScroll = ClampRowScroll(m_RowScroll, rows.size(), rowHeight, height - rulerHeight);
        ImGui::PushClipRect({origin.x, origin.y + rulerHeight}, {origin.x + width, origin.y + height}, true);
        for (size_t r = 0; r < rows.size(); ++r)
        {
            const ImVec2 rowStart {origin.x, origin.y + rulerHeight + r * rowHeight - m_RowScroll},
                rowEnd {origin.x + width, rowStart.y + rowHeight};
            m_Layout.TimeRows.push_back(rowStart.y);
            if (rowEnd.y < origin.y + rulerHeight || rowStart.y > origin.y + height)
                continue;
            if (r % 2)
                draw->AddRectFilled(rowStart, rowEnd, Color(p.Raised, 0.35f));
            ImGui::PushID(int(r));
            DrawRow(rows[r], rowStart, rowEnd);
            ImGui::PopID();
        }
        ImGui::PopClipRect();
        if (m_Drag == DragKind::Box)
        {
            ImRect rect(m_BoxStart, m_BoxStart);
            rect.Add(io.MousePos);
            m_From = std::clamp(ToTime(rect.Min.x), 0., m_Data.Length);
            m_To   = std::clamp(ToTime(rect.Max.x), 0., m_Data.Length);
            draw->AddRectFilled(rect.Min, rect.Max, Color(p.Accent, .2f));
            draw->AddRect(rect.Min, rect.Max, Color(p.Accent));
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                for (size_t i = 0; i < rows.size(); ++i)
                {
                    float y = m_Layout.TimeRows[i];
                    if (y + rowHeight < rect.Min.y || y > rect.Max.y)
                        continue;
                    SelectRange(rows[i].Kind, rows[i].Track, m_From, m_To);
                }
                m_Drag = DragKind::None;
            }
        }
        else if (m_Drag == DragKind::Group)
        {
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                if (std::abs(m_MoveBy * m_Zoom) > 1 && m_Layout.DragDelta != 0)
                    EditSelection(Operation::Move, m_MoveBy);
                m_Drag = DragKind::None;
            }
        }
        else if (m_Drag != DragKind::None)
        {
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                // Keys stay ordered once a drag ends.
                for (auto& t : m_Data.Transforms)
                    SortKeys(t.Position), SortKeys(t.Rotation), SortKeys(t.Scale);
                for (auto& t : m_Data.Properties)
                    SortKeys(t.Curve);
                if (m_Data.Fade)
                    SortKeys(m_Data.Fade->Curve);
                std::stable_sort(m_Data.Events.begin(), m_Data.Events.end(), [](const auto& a, const auto& b) {
                    return a.Time < b.Time;
                });
                m_Drag = DragKind::None;
            }
            else if (m_Drag == DragKind::Playhead)
                SetPlayhead(Snap(ToTime(io.MousePos.x)));
            else if (io.MouseDelta.x != 0)
            {
                const double t     = std::clamp(Snap(ToTime(io.MousePos.x) - m_DragOffset), 0.0, m_Data.Length);
                auto&        sel   = m_DragTarget;
                bool         moved = true;
                const auto   move = [&](double& start, double& end) {
                    const double length = end - start;
                    start               = std::clamp(t, 0.0, m_Data.Length - length);
                    end                 = start + length;
                };
                switch (sel.Kind)
                {
                    case RowKind::Transform: {
                        auto& track = m_Data.Transforms[sel.Track];
                        for (auto* curve : {&track.Position, &track.Rotation, &track.Scale})
                            if (auto* key = KeyAt(*curve, sel.Time))
                                key->Time = t;
                        sel.Time = m_Selected.Time = t;
                        break;
                    }
                    case RowKind::Subsequence: {
                        auto& section = m_Data.Subsequences[sel.Track];
                        if (m_Drag == DragKind::Move)
                            move(section.Start, section.End);
                        else if (m_Drag == DragKind::Start && t < section.End)
                            section.Start = t;
                        else if (m_Drag == DragKind::End && t > section.Start)
                            section.End = t;
                        break;
                    }
                    case RowKind::Warp: {
                        auto& keys = m_Data.Warp.Keys;
                        if ((!sel.Item || keys[sel.Item - 1].Time < t) &&
                            (sel.Item + 1 == keys.size() || keys[sel.Item + 1].Time > t))
                            keys[sel.Item].Time = t;
                        break;
                    }
                    case RowKind::Fade:
                        m_Data.Fade->Curve.Keys[sel.Item].Time = t;
                        break;
                    case RowKind::Property:
                        m_Data.Properties[sel.Track].Curve.Keys[sel.Item].Time = t;
                        break;
                    case RowKind::Pattern: {
                        auto& clip = m_Data.Patterns[sel.Track].Clips[sel.Item];
                        if (m_Drag == DragKind::Move)
                            move(clip.Start, clip.End);
                        else if (m_Drag == DragKind::Start && t < clip.End)
                            clip.Start = t;
                        else if (m_Drag == DragKind::End && t > clip.Start)
                            clip.End = t;
                        break;
                    }
                    case RowKind::Animation: {
                        auto& clip = m_Data.Animations[sel.Track].Clips[sel.Item];
                        if (m_Drag == DragKind::Move)
                            move(clip.Start, clip.End);
                        else if (m_Drag == DragKind::Start && t < clip.End)
                            clip.ClipIn = std::max(0.0, clip.ClipIn + (t - clip.Start) * clip.Speed), clip.Start = t;
                        else if (m_Drag == DragKind::End && t > clip.Start)
                            clip.End = t;
                        else if (m_Drag == DragKind::BlendIn)
                            clip.BlendIn = std::clamp(t - clip.Start, 0.0, clip.End - clip.Start);
                        else if (m_Drag == DragKind::BlendOut)
                            clip.BlendOut = std::clamp(clip.End - t, 0.0, clip.End - clip.Start);
                        break;
                    }
                    case RowKind::Activation: {
                        auto& range = m_Data.Activations[sel.Track].Ranges[sel.Item];
                        if (m_Drag == DragKind::Move)
                            move(range.Start, range.End);
                        else if (m_Drag == DragKind::Start && t < range.End)
                            range.Start = t;
                        else if (m_Drag == DragKind::End && t > range.Start)
                            range.End = t;
                        break;
                    }
                    case RowKind::Particle: {
                        using Edge      = TimelineParticleEditing::Edge;
                        const Edge edge = m_Drag == DragKind::Start ? Edge::Start :
                                          m_Drag == DragKind::End   ? Edge::End :
                                                                      Edge::Move;
                        moved = TimelineParticleEditing::DragSection(m_Data, sel.Track, sel.Item, m_DragParticle, edge, t);
                        break;
                    }
                    case RowKind::Events:
                        m_Data.Events[sel.Item].Time = t;
                        break;
                    case RowKind::Cuts: {
                        auto& cut = m_Data.CameraCuts[sel.Item];
                        if (m_Drag == DragKind::Move)
                            move(cut.Start, cut.End);
                        else if (m_Drag == DragKind::Start && t < cut.End)
                            cut.Start = t;
                        else if (m_Drag == DragKind::End && t > cut.Start)
                            cut.End = t;
                        break;
                    }
                    case RowKind::Audio: {
                        // Applied from the clip as the drag began; a refused position (an overlap) keeps
                        // the last valid one and says why.
                        using Edge       = TimelineAudioEditing::Edge;
                        const Edge edge  = m_Drag == DragKind::Start   ? Edge::Start :
                                           m_Drag == DragKind::End     ? Edge::End :
                                           m_Drag == DragKind::FadeIn  ? Edge::FadeIn :
                                           m_Drag == DragKind::FadeOut ? Edge::FadeOut :
                                                                         Edge::Move;
                        size_t     index = sel.Item;
                        if (auto error = TimelineAudioEditing::DragClip(
                                m_Data, sel.Track, index, m_DragAudio, edge, t, AudioSourceSeconds(m_DragAudio.Clip)))
                        {
                            m_AudioError = *error;
                            m_Status     = "Refused: " + *error;
                            moved        = false;
                        }
                        else
                        {
                            sel.Item = m_Selected.Item = index;
                            m_AudioError.clear();
                            if (m_Status.rfind("Refused", 0) == 0)
                                m_Status.clear();
                        }
                        break;
                    }
                    default:
                        break;
                }
                if (moved)
                    Changed();
            }
        }
        // The playhead over everything; in the play tone while it follows the running player.
        const float  x    = ToX(DisplayTime());
        const ImVec4 head = following ? p.TypeModel : p.Accent;
        draw->AddLine({x, origin.y}, {x, origin.y + height}, Color(head), 2.0f);
        draw->AddTriangleFilled({x - 6, origin.y}, {x + 6, origin.y}, {x, origin.y + 8}, Color(head));
        if (locked)
        {
            // One item over the canvas: the tracks cannot be clicked, and it says why.
            ImGui::SetCursorScreenPos(origin);
            ImGui::InvisibleButton("##locked", {width, height});
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
                ImGui::SetTooltip("%s", ReadOnlyReason);
        }
    }

    void TimelinePanel::BindDropped(Entity entity)
    {
        const auto  name = EntityLabel(entity);
        const auto  base = name.empty() ? "Actor" : name;
        std::string id   = base;
        for (int i = 2;
             Component()->Bindings.count(id) || std::any_of(m_Data.Bindings.begin(),
                                                            m_Data.Bindings.end(),
                                                            [&](const auto& b) { return b.ID == id || b.Name == id; });
             ++i)
            id = base + std::to_string(i);
        m_History.Settle(m_Data, false);
        m_Data.Bindings.push_back({id, id});
        m_Hierarchy.SetSelected(entity);
        // Selecting the dropped actor must not open its own player on the next selection update.
        m_Selection        = {entity.GetUUID()};
        m_AutoBindings[id] = entity.GetUUID();
        SyncAutoBindings();
        Changed();
    }

    void TimelinePanel::DrawSectionDrop(const std::vector<Row>& rows, float rowHeight)
    {
        using EditorTheme::Px;
        constexpr auto menu = "##timelinePlayerDrop";
        if (m_DropMenu && ImGui::BeginPopup(menu))
        {
            const auto drop   = *m_DropMenu;
            auto       entity = GetScene() ? GetScene()->GetEntityByUUID(drop.EntityID) : Entity {};
            if (!entity || IsReadOnly() || (m_PlayMode && m_PlayMode()) ||
                !entity.HasComponent<TimelinePlayerComponent>() ||
                entity.GetComponent<TimelinePlayerComponent>().Timeline != drop.Child)
            {
                Notice("The scene or player changed. Drag the entity again.");
                ImGui::CloseCurrentPopup();
            }
            else
            {
                if (ImGui::MenuItem(("Animate " + EntityLabel(entity) + "###animate").c_str(),
                                    nullptr,
                                    false,
                                    Component() != nullptr))
                    BindDropped(entity);
                m_Layout.AnimateEntity                = GImGui->LastItemData.Rect;
                auto                             file = SourcePath(drop.Child).filename().u8string();
                std::vector<TimelineSubsequence> preview;
                const auto                       reason = PlaceSections(drop, {drop.Child}, preview, false);
                if (ImGui::MenuItem(
                        ("Add its timeline \"" + file + "\"###addTimeline").c_str(), nullptr, false, reason.empty()))
                {
                    std::vector<TimelineSubsequence> sections;
                    auto                             error = PlaceSections(drop, {drop.Child}, sections, true);
                    if (!error.empty())
                        Notice(error);
                }
                m_Layout.AddTimeline = GImGui->LastItemData.Rect;
                if (!reason.empty())
                    ImGui::TextDisabled("%s", reason.c_str());
            }
            ImGui::EndPopup();
        }
        else
            m_DropMenu.reset();

        const auto* payload = ImGui::GetDragDropPayload();
        if (!payload)
            return;
        const auto&  io   = ImGui::GetIO();
        const auto&  area = m_Layout.TimeArea;
        const ImRect target {m_Layout.List.Min, area.Max};
        ImGui::PushClipRect(target.Min, target.Max, false);
        const bool over = ImGui::BeginDragDropTargetCustom(target, ImGui::GetID("##sections"));
        ImGui::PopClipRect();
        if (!over)
            return;
        SectionDrop drop;
        drop.Time = io.KeyShift ? m_Time : std::max(0., Snap(ToTime(io.MousePos.x), io.KeyAlt));
        float y   = area.Min.y + HeaderHeight() - m_RowScroll;
        for (const auto& row : rows)
        {
            if (row.Kind == RowKind::Subsequence && io.MousePos.y >= y && io.MousePos.y < y + rowHeight)
            {
                drop.Track = row.Track;
                break;
            }
            y += rowHeight;
        }
        constexpr auto flags = ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect |
                               ImGuiDragDropFlags_AcceptNoPreviewTooltip;
        std::vector<AssetID> files;
        std::string          error;
        if (payload->IsDataType("asset_payload"))
        {
            const auto file =
                std::filesystem::u8path(std::string(static_cast<const char*>(payload->Data), payload->DataSize));
            if (file.extension() == ".timeline" && Kans::AcceptPanelDrop("asset_payload", flags))
            {
                const auto paths = DraggedFiles ? DraggedFiles(file) : std::vector<std::filesystem::path> {file};
                for (const auto& path : paths)
                {
                    if (Canonical(path) == Canonical(m_File))
                        error = "A timeline cannot contain itself.";
                    files.push_back(FileID(path));
                }
            }
        }
        else if (payload->IsDataType("entity_payload") && payload->DataSize == sizeof(uint64_t) && GetScene() &&
                 Kans::AcceptPanelDrop("entity_payload", flags))
        {
            drop.EntityID = *static_cast<const uint64_t*>(payload->Data);
            auto entity   = GetScene()->GetEntityByUUID(drop.EntityID);
            if (entity && entity.HasComponent<TimelinePlayerComponent>())
                drop.Child = entity.GetComponent<TimelinePlayerComponent>().Timeline;
            if (drop.Child.IsValid())
                files.push_back(drop.Child);
            else if (entity && Component() && !IsReadOnly() && !(m_PlayMode && m_PlayMode()) && payload->IsDelivery())
                BindDropped(entity);
        }
        if (!files.empty())
        {
            std::vector<TimelineSubsequence> sections;
            if (error.empty())
                error = PlaceSections(drop, files, sections, payload->IsDelivery() && !drop.EntityID);
            auto& hint = m_Layout.DropHint;
            if (drop.EntityID && payload->IsDelivery() && !IsReadOnly() && !(m_PlayMode && m_PlayMode()))
            {
                m_DropMenu = drop;
                ImGui::OpenPopup(menu);
            }
            if (!error.empty())
                hint = error;
            else
            {
                const auto& p    = EditorTheme::Colors();
                auto*       draw = ImGui::GetWindowDrawList();
                y                = std::clamp(y, area.Min.y, std::max(area.Min.y, area.Max.y - rowHeight));
                for (const auto& section : sections)
                {
                    const auto   name = SourcePath(section.Child).filename().u8string();
                    const float  left = ToX(section.Start), right = ToX(section.End);
                    const ImRect box {left, y + Px(1), right, y + rowHeight - Px(1)};
                    draw->AddRectFilled(box.Min, box.Max, Color(p.Accent, .8f), Px(3));
                    draw->PushClipRect(box.Min, box.Max, true);
                    draw->AddText(
                        {left + Px(4), y + (rowHeight - ImGui::GetFontSize()) * .5f}, Color(p.Text), name.c_str());
                    draw->PopClipRect();
                    hint += name + "  " + Seconds(section.Start) + " - " + Seconds(section.End) + "\n";
                }
                const double end = sections.back().End;
                if (end > m_Data.Length)
                {
                    const float x = ToX(end);
                    draw->AddLine({x, area.Min.y}, {x, area.Max.y}, Color(p.Accent), Px(2));
                    hint += "Extend timeline to " + Seconds(end);
                }
            }
            ImGui::SetTooltip("%s", hint.c_str());
        }
        ImGui::EndDragDropTarget();
    }

    void TimelinePanel::DrawRow(const Row& row, ImVec2 rowStart, ImVec2 rowEnd)
    {
        const auto& p    = EditorTheme::Colors();
        auto*       draw = ImGui::GetWindowDrawList();
        const float mid = (rowStart.y + rowEnd.y) * 0.5f, half = (rowEnd.y - rowStart.y) * 0.3f;
        const bool  locked    = IsReadOnly();
        const bool  following = m_Follow.GetMode() == TimelineFollow::Mode::Following;
        const bool  hovered   = !locked && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(rowStart, rowEnd);
        const auto& io        = ImGui::GetIO();
        // Whether section `item` of a track list is active at the followed time.
        const auto active = [&](const std::vector<std::vector<size_t>>& tracks, size_t track, size_t item) {
            return track < tracks.size() &&
                   std::find(tracks[track].begin(), tracks[track].end(), item) != tracks[track].end();
        };
        draw->PushClipRect(rowStart, rowEnd, true);
        bool       pressed = false;
        const auto press   = [&](Selection target, DragKind kind, double anchor) {
            if (pressed)
                return;
            pressed = true;
            if (target.Kind != RowKind::Warp && target.Kind != RowKind::Subsequence)
            {
                if (io.KeyCtrl || io.KeyShift)
                {
                    auto list = ItemsOn({target.Kind, target.Track});
                    if (target.Kind == RowKind::Transform)
                        target.End = target.Time;
                    else if (target.Item < list.size())
                        target = list[target.Item];
                    Toggle(target, io.KeyCtrl);
                    return;
                }
                if (!m_Items.empty() && Selected(target))
                {
                    m_GroupFirst = m_Data.Length;
                    m_GroupLast  = 0;
                    for (auto s : m_Items)
                    {
                        m_GroupFirst = std::min(m_GroupFirst, s.Time);
                        m_GroupLast  = std::max(m_GroupLast, std::max(s.Time, s.End));
                    }
                    m_Drag       = DragKind::Group;
                    m_DragOffset = ToTime(io.MousePos.x);
                    return;
                }
            }
            if (target.Kind == RowKind::Transform)
                target.End = target.Time;
            else if (target.Kind != RowKind::Warp && target.Kind != RowKind::Subsequence)
            {
                auto list = ItemsOn({target.Kind, target.Track});
                if (target.Item < list.size())
                    target = list[target.Item];
            }
            Single(target);
            m_DragTarget = target;
            m_Drag       = kind;
            m_DragOffset = ToTime(io.MousePos.x) - anchor;
        };
        auto shift = [&](bool selected) { return selected && m_Drag == DragKind::Group ? m_Layout.DragDelta : 0.; };
        const auto diamond = [&](double time, bool selected, bool missing = false, float offset = 0.f) {
            const float y = mid + offset;
            const float x = ToX(time + shift(selected)), r = half * (row.Kind == RowKind::Warp ? .65f : .9f);
            draw->AddQuadFilled({x, y - r},
                                {x + r, y},
                                {x, y + r},
                                {x - r, y},
                                Color(missing  ? p.Warning :
                                      selected ? p.Accent :
                                                 p.Text,
                                      0.9f));
            return std::abs(io.MousePos.x - x) <= r + 2 && std::abs(io.MousePos.y - y) <= r + 2;
        };
        const auto bar =
            [&](double start, double end, const ImVec4& color, bool selected, const char* text, bool live = false) {
                start += shift(selected);
                end += shift(selected);
                const ImVec2 a {ToX(start), mid - half * 1.4f}, b {ToX(end), mid + half * 1.4f};
                // Following: what runs now is bright and outlined, the rest recedes.
                const float alpha = live ? 0.9f : selected ? 0.75f : following ? 0.25f : 0.45f;
                draw->AddRectFilled(a, b, Color(color, alpha), EditorTheme::Px(3.0f));
                if (live)
                    draw->AddRect(a, b, Color(p.Text, 0.95f), EditorTheme::Px(3.0f), 0, EditorTheme::Px(1.5f));
                else if (selected)
                    draw->AddRect(a, b, Color(p.Text, 0.8f), EditorTheme::Px(3.0f));
                if (text)
                {
                    draw->PushClipRect(a, b, true);
                    draw->AddText({a.x + 4, mid - ImGui::GetFontSize() * 0.5f}, Color(p.Text), text);
                    draw->PopClipRect();
                }
                // Which part the mouse is over: an edge (5 px) or the body.
                if (!hovered || io.MousePos.x < a.x - 3 || io.MousePos.x > b.x + 3)
                    return DragKind::None;
                if (io.MousePos.x < a.x + 5)
                    return DragKind::Start;
                if (io.MousePos.x > b.x - 5)
                    return DragKind::End;
                return DragKind::Move;
            };
        const bool clicked = hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && m_Drag == DragKind::None;
        switch (row.Kind)
        {
            case RowKind::Transform: {
                const auto& track = m_Data.Transforms[row.Track];
                for (double t : KeyTimes(track))
                {
                    const bool selected = Selected({row.Kind, row.Track, 0, t});
                    if (diamond(t, selected) && clicked)
                        press({RowKind::Transform, row.Track, 0, t}, DragKind::Move, t);
                }
                break;
            }
            case RowKind::Warp: {
                const auto& curve  = m_Data.Warp;
                double      extent = std::max(1e-6, m_Data.Length);
                for (auto& key : curve.Keys)
                    extent = std::max(extent, double(key.Value.x));
                auto offset = [&](double source) { return half * .96f * (1 - 2 * float(source / extent)); };
                auto point  = [&](double time, double source) { return ImVec2(ToX(time), mid + offset(source)); };
                draw->AddLine(point(0, 0), point(m_Data.Length, m_Data.Length), Color(p.Text, .28f));
                double t    = std::max(0., m_Scroll);
                double end  = std::min(m_Data.Length, ToTime(draw->GetClipRectMax().x));
                auto   last = point(t, TimelineMap(curve, t));
                while (t < end)
                {
                    t         = std::min(end, t + 2. / m_Zoom);
                    auto next = point(t, TimelineMap(curve, t));
                    draw->AddLine(last, next, Color(p.Accent), EditorTheme::Px(1.6f));
                    last = next;
                }
                for (size_t i = 0; i < curve.Keys.size(); ++i)
                {
                    auto& key = curve.Keys[i];
                    if (diamond(key.Time,
                                m_Selected.Kind == row.Kind && m_Selected.Item == i,
                                false,
                                offset(key.Value.x)) &&
                        clicked)
                        press({row.Kind, 0, i}, DragKind::Move, key.Time);
                }
                break;
            }
            case RowKind::Subsequence: {
                if (row.Track >= m_Data.Subsequences.size())
                    break; // Removed in the track list earlier this frame.
                const auto group = m_Data.Subsequences[row.Track].Row;
                for (size_t i = row.Track; i < m_Data.Subsequences.size() && (group || i == row.Track); ++i)
                {
                    if (group != m_Data.Subsequences[i].Row)
                        continue;
                    auto&       section = m_Data.Subsequences[i];
                    std::string name;
                    for (auto& c : m_Choices)
                        if (c.ID == section.Child)
                            name = c.Name;
                    auto child    = ChildAsset(section.Child);
                    bool missing  = !child;
                    char trim[48] = "end";
                    if (section.TrimOut)
                        std::snprintf(trim, sizeof(trim), "%.2f", section.TrimOut);
                    char label[256];
                    std::snprintf(label,
                                  sizeof(label),
                                  "%s \xc2\xb7 %.2f\xe2\x80\x93%s",
                                  missing ? "Missing" : name.c_str(),
                                  section.TrimIn,
                                  trim);
                    auto part = bar(section.Start,
                                    section.End,
                                    missing ? p.Warning : p.TypeModel,
                                    m_Selected.Kind == row.Kind && m_Selected.Track == i,
                                    label,
                                    following && m_Active.Time >= section.Start &&
                                        (m_Active.Time < section.End || section.Hold));
                    if (child && section.Loops != 1 && section.End > section.Start && section.Rate > 0)
                    {
                        const double span =
                            (section.TrimOut ? section.TrimOut : child->GetData().Length) - section.TrimIn;
                        double left  = std::max(section.Start, ToTime(draw->GetClipRectMin().x));
                        double right = std::min(section.End, ToTime(draw->GetClipRectMax().x));
                        // Invert the monotone section map at repeat boundaries. Skip subpixel repeats.
                        while (span > 0 && left < right)
                        {
                            double repeat = std::floor(section.Elapsed(left) / span) + 1;
                            if ((section.Loops && repeat >= section.Loops) || repeat * span > section.Elapsed(right))
                                break;
                            double lo = left, hi = right;
                            for (int step = 0; step < 40; ++step)
                            {
                                auto t = (lo + hi) * .5;
                                if (section.Elapsed(t) < repeat * span)
                                    lo = t;
                                else
                                    hi = t;
                            }
                            float x = ToX(hi);
                            if (x >= ToX(section.End) - 1)
                                break;
                            draw->AddLine({x, mid - half * 1.28f},
                                          {x, mid + half * 1.28f},
                                          Color(p.Text, .8f),
                                          EditorTheme::Px(1.5f));
                            left = hi + 1. / m_Zoom;
                        }
                    }
                    if (part != DragKind::None && clicked)
                    {
                        if (ImGui::IsMouseDoubleClicked(0))
                        {
                            pressed = true;
                            m_Enter = i;
                        }
                        else
                            press({row.Kind, i, 0}, part, part == DragKind::End ? section.End : section.Start);
                    }
                }
                break;
            }
            case RowKind::Fade:
            case RowKind::Property: {
                const auto& keys =
                    row.Kind == RowKind::Fade ? m_Data.Fade->Curve.Keys : m_Data.Properties[row.Track].Curve.Keys;
                for (size_t i = 0; i < keys.size(); ++i)
                {
                    const bool selected = Selected({row.Kind, row.Track, i});
                    if (diamond(keys[i].Time, selected) && clicked)
                        press({row.Kind, row.Track, i, keys[i].Time}, DragKind::Move, keys[i].Time);
                }
                break;
            }
            case RowKind::Pattern: {
                auto& track = m_Data.Patterns[row.Track];
                for (size_t i = 0; i < track.Clips.size(); ++i)
                {
                    auto& c        = track.Clips[i];
                    bool  selected = Selected({row.Kind, row.Track, i});
                    auto  part     = bar(c.Start, c.End, p.Accent, selected, nullptr);
                    auto  asset    = c.Preset.IsValid() ? ChildAsset(c.Preset) : nullptr;
                    auto& pattern =
                        asset && asset->GetData().PatternPreset ? *asset->GetData().PatternPreset : c.Pattern;
                    int width = track.Members.empty() ? 4 : PropertyWidth({track.Members.front(), track.Path});
                    if (!width)
                        width = 4;
                    const ImU32 colors[] = {IM_COL32(222, 82, 74, 255), IM_COL32(104, 186, 92, 255),
                                            IM_COL32(72, 132, 232, 255), IM_COL32_WHITE};
                    auto preview = pattern;
                    preview.Combine = PatternCombine::Replace;
                    const float left = ToX(c.Start + shift(selected)), right = ToX(c.End + shift(selected));
                    const float start = std::max(left, ImGui::GetWindowPos().x);
                    const float end = std::min(right, ImGui::GetWindowPos().x + ImGui::GetWindowWidth());
                    std::vector<glm::vec4> samples;
                    glm::vec4 low(FLT_MAX), high(-FLT_MAX);
                    const double delay = pattern.Phase(0, track.Members.size());
                    for (float x = start; x < end; x += 2)
                    {
                        double t = c.Start + (x - left) / (right - left) * (c.End - c.Start);
                        auto value = c.Apply(preview, m_Data.Tempo, t, delay, glm::vec4(0));
                        samples.push_back(value);
                        low = glm::min(low, value);
                        high = glm::max(high, value);
                    }
                    float floorValue = FLT_MAX, ceiling = -FLT_MAX;
                    for (int channel = 0; channel < width; ++channel)
                        if (high[channel] > low[channel])
                        {
                            floorValue = std::min(floorValue, low[channel]);
                            ceiling = std::max(ceiling, high[channel]);
                        }
                    for (int channel = 0; channel < width; ++channel)
                    {
                        if (high[channel] <= low[channel])
                            continue;
                        ImVec2 previous;
                        for (size_t j = 0; j < samples.size(); ++j)
                        {
                            float y = (samples[j][channel] - floorValue) / (ceiling - floorValue);
                            ImVec2 point {start + 2 * float(j), mid + .85f * half * (1 - 2 * y)};
                            if (j)
                                draw->AddLine(previous, point, width == 1 ? Color(p.Text) : colors[channel], 1.5f);
                            previous = point;
                        }
                    }
                    if (clicked && part != DragKind::None)
                        press({row.Kind, row.Track, i}, part, part == DragKind::End ? c.End : c.Start);
                }
                break;
            }
            case RowKind::Animation: {
                const auto& clips = m_Data.Animations[row.Track].Clips;
                for (size_t i = 0; i < clips.size(); ++i)
                {
                    const auto& clip = clips[i];
                    const bool  selected = Selected({row.Kind, row.Track, i});
                    std::string name = "Clip";
                    for (const auto& choice : m_Choices)
                        if (choice.ID == clip.Clip)
                            name = choice.Name;
                    auto part = bar(clip.Start, clip.End, p.TypeModel, selected, name.c_str(), active(m_Active.Animations, row.Track, i));
                    // Blend handles: triangles at the start and end, dragged inwards.
                    const float in  = ToX(shift(selected) + clip.Start + clip.BlendIn),
                                out = ToX(shift(selected) + clip.End - clip.BlendOut);
                    draw->AddTriangleFilled({ToX(shift(selected) + clip.Start), mid + half * 1.4f},
                                            {in, mid - half * 1.4f},
                                            {in, mid + half * 1.4f},
                                            Color(p.Text, 0.25f));
                    draw->AddTriangleFilled({out, mid - half * 1.4f},
                                            {ToX(shift(selected) + clip.End), mid + half * 1.4f},
                                            {out, mid + half * 1.4f},
                                            Color(p.Text, 0.25f));
                    if (hovered && io.KeyAlt && part != DragKind::None)
                        part = io.MousePos.x <
                                       (ToX(shift(selected) + clip.Start) + ToX(shift(selected) + clip.End)) * 0.5f ?
                                   DragKind::BlendIn :
                                   DragKind::BlendOut;
                    if (part != DragKind::None && clicked)
                        press({RowKind::Animation, row.Track, i, clip.Start},
                              part,
                              part == DragKind::End ? clip.End : clip.Start);
                    if (part == DragKind::Start || part == DragKind::End)
                        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                }
                break;
            }
            case RowKind::Space: {
                auto& track = m_Data.Spaces[row.Track];
                auto bound = BoundEntity(track.Binding);
                for (size_t i = 0; i < track.Keys.size(); ++i)
                {
                    auto& key = track.Keys[i];
                    auto index = SpaceIndex(bound, key.SourceID);
                    if (diamond(key.Time, Selected({row.Kind, row.Track, i}), !index) && hovered && clicked)
                        press({RowKind::Space, row.Track, i, key.Time}, DragKind::None, key.Time);
                    draw->AddText({ToX(key.Time + shift(Selected({row.Kind, row.Track, i}))) + half + 3,
                                   mid - ImGui::GetFontSize() * .5f},
                                  Color(index ? p.Text : p.Warning),
                                  index ? SpaceLabel(GetScene(), bound, *index).c_str() : "Missing source");
                }
                break;
            }
            case RowKind::Activation: {
                const auto& ranges = m_Data.Activations[row.Track].Ranges;
                for (size_t i = 0; i < ranges.size(); ++i)
                {
                    const bool selected = Selected({row.Kind, row.Track, i});
                    auto part = bar(ranges[i].Start, ranges[i].End, p.Success, selected, "Active",
                                    active(m_Active.Activations, row.Track, i));
                    if (part != DragKind::None && clicked)
                        press({RowKind::Activation, row.Track, i, ranges[i].Start},
                              part,
                              part == DragKind::End ? ranges[i].End : ranges[i].Start);
                }
                break;
            }
            case RowKind::Particle: {
                const auto&                         sections = m_Data.Particles[row.Track].Sections;
                std::vector<std::pair<float, float>> spans;
                for (size_t i = 0; i < sections.size(); ++i)
                {
                    const bool selected = Selected({row.Kind, row.Track, i});
                    bar(sections[i].Start, sections[i].End, p.TypeShader, selected, "Particles",
                        active(m_Active.Particles, row.Track, i));
                    spans.emplace_back(ToX(sections[i].Start + shift(selected)),
                                       ToX(sections[i].End + shift(selected)));
                    m_ParticleBoxes.push_back(
                        {row.Track, i, ImRect({spans.back().first, mid - half * 1.4f}, {spans.back().second, mid + half * 1.4f})});
                }
                // One hit for the whole lane: short sections keep a move target, a shared boundary picks one side.
                using Edge = TimelineParticleEditing::Edge;
                const auto hit =
                    hovered ? TimelineParticleEditing::HitSection(spans, io.MousePos.x) : std::nullopt;
                if (hit && hit->Part != Edge::Move)
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                if (hit && clicked)
                {
                    const auto& section = sections[hit->Section];
                    const auto  part    = hit->Part == Edge::Start ? DragKind::Start :
                                          hit->Part == Edge::End   ? DragKind::End :
                                                                     DragKind::Move;
                    press({RowKind::Particle, row.Track, hit->Section, section.Start},
                          part,
                          part == DragKind::End ? section.End : section.Start);
                    m_DragParticle = section;
                }
                break;
            }
            case RowKind::Events:
                for (size_t i = 0; i < m_Data.Events.size(); ++i)
                {
                    const auto& e        = m_Data.Events[i];
                    const bool  selected = Selected({row.Kind, row.Track, i});
                    const float x        = ToX(e.Time + shift(selected));
                    if (!following)
                    {
                        draw->AddLine({x, rowStart.y + 2}, {x, rowEnd.y - 2}, Color(p.Warning), 2.0f);
                        draw->AddText({x + 4, mid - ImGui::GetFontSize() * 0.5f},
                                      Color(selected ? p.Text : p.Warning),
                                      e.Name.c_str());
                    }
                    else
                    {
                        // Fired events are filled (and flash as they fire); pending ones are hollow.
                        const auto  state = m_Follow.EventState(i);
                        const float r     = half * 0.75f;
                        const bool  fired = state != TimelineFollow::Marker::Pending;
                        draw->AddLine(
                            {x, rowStart.y + 2}, {x, rowEnd.y - 2}, Color(p.Warning, fired ? 0.9f : 0.35f), 1.0f);
                        if (state == TimelineFollow::Marker::Flash)
                            draw->AddCircleFilled({x, mid}, r * 2.4f, Color(p.Warning, 0.35f));
                        if (fired)
                            draw->AddCircleFilled({x, mid}, r, Color(p.Warning));
                        else
                        {
                            draw->AddCircleFilled({x, mid}, r, Color(p.Panel));
                            draw->AddCircle({x, mid}, r, Color(p.Warning, 0.8f), 0, EditorTheme::Px(1.5f));
                        }
                        draw->AddText({x + r + 4, mid - ImGui::GetFontSize() * 0.5f},
                                      Color(fired ? p.Text : p.TextDim),
                                      e.Name.c_str());
                    }
                    if (hovered && std::abs(io.MousePos.x - x) < 6 && clicked)
                        press({RowKind::Events, 0, i, e.Time}, DragKind::Move, e.Time);
                }
                break;
            case RowKind::Cuts:
                for (size_t i = 0; i < m_Data.CameraCuts.size(); ++i)
                {
                    const auto& cut      = m_Data.CameraCuts[i];
                    const bool  selected = Selected({row.Kind, row.Track, i});
                    std::string name     = ICON_FA_VIDEO " ";
                    for (const auto& b : m_Data.Bindings)
                        if (b.ID == cut.Binding)
                            name += b.Name;
                    auto part = bar(cut.Start, cut.End, p.TypeScene, selected, name.c_str(),
                                    std::find(m_Active.CameraCuts.begin(), m_Active.CameraCuts.end(), i) !=
                                        m_Active.CameraCuts.end());
                    if (part != DragKind::None && clicked)
                        press({RowKind::Cuts, 0, i, cut.Start}, part, part == DragKind::End ? cut.End : cut.Start);
                }
                break;
            case RowKind::Audio: {
                const auto& track = m_Data.Audio[row.Track];
                const float top = mid - half * 1.4f, bottom = mid + half * 1.4f;
                for (size_t i = 0; i < track.Clips.size(); ++i)
                {
                    const auto& clip = track.Clips[i];
                    const bool  selected = Selected({row.Kind, row.Track, i});
                    std::string name = "Audio";
                    for (const auto& choice : m_Choices)
                        if (choice.ID == clip.Clip)
                            name = choice.Name;
                    if (track.Mute)
                        name += "  (muted)";
                    auto part =
                        bar(clip.Start, clip.End, p.TypeAudio, selected, nullptr, active(m_Active.Audio, row.Track, i));
                    const float  a = ToX(shift(selected) + clip.Start), b = ToX(shift(selected) + clip.End);
                    AudioClipBox box;
                    box.Track = row.Track;
                    box.Clip  = i;
                    box.Bar   = {{a, top}, {b, bottom}};
                    // The waveform of the visible part, from the clip's cached peak envelope.
                    const float left = std::max(a, rowStart.x), right = std::min(b, rowEnd.x);
                    if (right - left >= 1.0f)
                    {
                        const size_t columns = size_t(right - left);
                        const double from    = clip.ClipIn + (ToTime(left) - clip.Start - shift(selected));
                        const double to = clip.ClipIn + (ToTime(left + float(columns)) - clip.Start - shift(selected));
                        const auto&  peaks   = WaveformColumns(clip, from, to, columns);
                        const float  centre = (top + bottom) * 0.5f, reach = (bottom - top) * 0.5f - 2.0f;
                        const ImU32  wave = Color(p.Text, track.Mute ? 0.2f : 0.5f);
                        for (size_t x = 0; x < peaks.size(); ++x)
                        {
                            const float h = std::max(0.5f, peaks[x] / 255.0f * reach);
                            draw->AddRectFilled({left + x, centre - h}, {left + x + 1, centre + h}, wave);
                        }
                        box.WaveformColumns = peaks.size();
                    }
                    // Fade ramps: the attenuated part above each curve is shaded.
                    const auto ramp = [&](double from, double to, AudioFadeCurve curve, bool in) {
                        if (to <= from)
                            return;
                        constexpr int steps = 16;
                        ImVec2        previous;
                        for (int k = 0; k <= steps; ++k)
                        {
                            const float  f = float(k) / steps;
                            const float  g = FadeGain(curve, in ? f : 1.0f - f);
                            const ImVec2 at {ToX(shift(selected) + from + (to - from) * f),
                                             bottom - (bottom - top) * g};
                            if (k)
                            {
                                draw->AddQuadFilled(
                                    {previous.x, top}, {at.x, top}, at, previous, Color(p.Panel, 0.55f));
                                draw->AddLine(previous, at, Color(p.Text, 0.9f), EditorTheme::Px(1.5f));
                            }
                            previous = at;
                        }
                    };
                    ramp(clip.Start, clip.Start + clip.FadeIn.Length, clip.FadeIn.Curve, true);
                    ramp(clip.End - clip.FadeOut.Length, clip.End, clip.FadeOut.Curve, false);
                    // Fade handles at the top of the bar, dragged inwards.
                    const float handle = EditorTheme::Px(3.5f);
                    box.FadeIn         = {ToX(shift(selected) + clip.Start + clip.FadeIn.Length), top + handle + 1.0f};
                    box.FadeOut        = {ToX(shift(selected) + clip.End - clip.FadeOut.Length), top + handle + 1.0f};
                    for (const ImVec2 at : {box.FadeIn, box.FadeOut})
                        draw->AddRectFilled({at.x - handle, at.y - handle},
                                            {at.x + handle, at.y + handle},
                                            Color(selected ? p.Accent : p.Text, 0.95f),
                                            EditorTheme::Px(1.0f));
                    // The name over the waveform, with a shadow so it stays readable.
                    draw->PushClipRect({a, top}, {b, bottom}, true);
                    const ImVec2 label {a + EditorTheme::Px(4.0f) + handle * 2.0f, mid - ImGui::GetFontSize() * 0.5f};
                    draw->AddText({label.x + 1.0f, label.y + 1.0f}, Color(p.Panel, 0.9f), name.c_str());
                    draw->AddText(label, Color(p.Text), name.c_str());
                    draw->PopClipRect();
                    const auto isNearHandle = [&](ImVec2 at) {
                        return hovered && std::abs(io.MousePos.x - at.x) <= handle + 3.0f &&
                               std::abs(io.MousePos.y - at.y) <= handle + 3.0f;
                    };
                    if (isNearHandle(box.FadeIn))
                        part = DragKind::FadeIn;
                    else if (isNearHandle(box.FadeOut))
                        part = DragKind::FadeOut;
                    if (part != DragKind::None && clicked)
                    {
                        const double anchor = part == DragKind::End     ? clip.End :
                                              part == DragKind::FadeIn  ? clip.Start + clip.FadeIn.Length :
                                              part == DragKind::FadeOut ? clip.End - clip.FadeOut.Length :
                                                                          clip.Start;
                        press({RowKind::Audio, row.Track, i, clip.Start}, part, anchor);
                        m_DragAudio = clip;
                    }
                    if (part != DragKind::None && part != DragKind::Move)
                        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                    m_AudioBoxes.push_back(box);
                }
                break;
            }
            case RowKind::Binding:
                if (auto e = BoundEntity(row.Binding); e && e.HasComponent<GeometryCacheComponent>())
                {
                    auto& c       = e.GetComponent<GeometryCacheComponent>();
                    auto  product = c.Product ? c.Product : c.Runtime ? c.Runtime->Source : nullptr;
                    if (product || c.Asset.IsValid())
                    {
                        double start = 0, end = product ? product->Frames() / product->FPS : m_Data.Length;
                        for (auto& g : m_Data.Geometry)
                            if (g.Binding == row.Binding)
                            {
                                start = g.Start;
                                end   = g.End;
                            }
                        bar(start, end, p.Success, false, "Geometry cache");
                    }
                }
                if (m_Bake && row.Binding == m_BakingBinding && m_BakedThrough > 0)
                    bar(0, m_BakedThrough, p.Success, false, "Baking");
                for (auto& track : m_Data.Transforms)
                    if (track.SimulationBake && track.Binding == row.Binding && !track.Position.Keys.empty())
                        bar(0, track.Position.Keys.back().Time, p.Success, false, "Baked simulation");
                if (const auto& b = m_Data.Bindings[row.Track]; b.Kind == TimelineBindingKind::Spawnable)
                {
                    const auto range = TimelineBindingRange(m_Data, b);
                    bar(range.Start, range.End, p.TextDim, false, "Spawned");
                }
                break;
        }
        draw->PopClipRect();
        if (locked)
            return; // Nothing to click or add while the scene plays.
        // A click on empty space moves the playhead; a right-click adds at the playhead.
        ImGui::SetCursorScreenPos(rowStart);
        ImGui::InvisibleButton(
            "##rowcanvas", {rowEnd.x - rowStart.x, rowEnd.y - rowStart.y}, ImGuiButtonFlags_MouseButtonRight);
        if (clicked && !pressed && m_Drag == DragKind::None)
        {
            if (!io.KeyCtrl && !io.KeyShift)
                Single({});
            m_BoxStart = io.MousePos;
            SetPlayhead(Snap(ToTime(io.MousePos.x)));
            m_Drag = DragKind::Box;
        }
        // An audio clip dropped from the Content Browser lands where it is dropped.
        if (row.Kind == RowKind::Audio && !DraggingTimeline() && ImGui::BeginDragDropTarget())
        {
            if (const auto* payload = Kans::AcceptPanelDrop("asset_payload"))
                if (const AssetID clip = AudioChoice(*payload); clip.IsValid())
                    AddAudioClip(row.Track, clip, Snap(std::max(0.0, ToTime(io.MousePos.x))));
            ImGui::EndDragDropTarget();
        }
        // Particle sections are added where the row was right-clicked.
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
            m_MenuTime = std::clamp(Snap(ToTime(io.MousePos.x)), 0.0, m_Data.Length);
        if (ImGui::BeginPopupContextItem("##add"))
        {
            const double t = Snap(m_Time);
            switch (row.Kind)
            {
                case RowKind::Binding:
                    DrawAddTrackMenu(row.Binding);
                    break;
                case RowKind::Transform:
                    if (ImGui::MenuItem(ICON_FA_KEY "  Key the transform here"))
                        KeyTransform(BoundEntity(row.Binding));
                    break;
                case RowKind::Fade:
                    if (ImGui::MenuItem(ICON_FA_KEY "  Add key here"))
                    {
                        auto& curve = m_Data.Fade->Curve;
                        SetKey(curve, t, {std::clamp(curve.Sample(t).x, 0.f, 1.f), 0, 0, 0});
                        Single({});
                        Changed();
                    }
                    break;
                case RowKind::Warp:
                    if (ImGui::MenuItem("Add time warp key"))
                    {
                        SetKey(m_Data.Warp, t, glm::vec4(float(TimelineMap(m_Data.Warp, t))));
                        Single({});
                        Changed();
                    }
                    break;
                case RowKind::Property:
                    if (ImGui::MenuItem(ICON_FA_KEY "  Add key here",
                                        nullptr,
                                        false,
                                        !m_Data.Properties[row.Track].UseTimelineTime))
                    {
                        auto&     track = m_Data.Properties[row.Track];
                        glm::vec4 value = track.Sample(t);
                        SetKey(track.Curve, t, value);
                        if (track.IsDiscrete())
                            if (auto* key = KeyAt(track.Curve, t))
                                key->Interpolation = TimelineInterpolation::Constant;
                        if (track.Path == "Camera.Output")
                        {
                            if (auto* key = KeyAt(track.Curve, t))
                            {
                                auto owner         = BoundEntity(track.Binding);
                                key->Sprite        = owner && owner.HasComponent<CameraComponent>() ?
                                                         owner.GetComponent<CameraComponent>().Output :
                                                         AssetID {};
                                key->Interpolation = TimelineInterpolation::Constant;
                            }
                        }
                        if (track.Path == "Sprite.Sprite")
                            if (auto* key = KeyAt(track.Curve, t))
                            {
                                auto owner         = BoundEntity(track.Binding);
                                key->Sprite        = owner && owner.HasComponent<SpriteRendererComponent>() ?
                                                         owner.GetComponent<SpriteRendererComponent>().Sprite :
                                                         AssetID {};
                                key->Interpolation = TimelineInterpolation::Constant;
                            }
                        if (track.FieldType == "int" || track.FieldType == "bool")
                            for (auto& key : track.Curve.Keys)
                                key.Interpolation = TimelineInterpolation::Constant;
                        Single({});
                        Changed();
                    }
                    break;
                case RowKind::Animation:
                    if (ImGui::BeginMenu(ICON_FA_PLUS "  Add clip here"))
                    {
                        for (const auto& choice : m_Choices)
                            if (choice.Type == (m_Data.Animations[row.Track].Sprites ? AssetType::SpriteAnimation :
                                                                                       AssetType::AnimationClip) &&
                                MenuChoice(choice))
                            {
                                double length = 1;
                                if (m_Assets && choice.Type == AssetType::AnimationClip)
                                    if (auto status = m_Assets->Request<AnimationClipAsset>(choice.ID);
                                        status.IsReady())
                                        length = std::max(status.Asset->GetData().Duration, 1e-3);
                                TimelineAnimationSection clip;
                                clip.Clip     = choice.ID;
                                clip.Start    = t;
                                clip.End      = std::min(t + length, std::max(m_Data.Length, t + length));
                                m_Data.Length = std::max(m_Data.Length, clip.End);
                                m_Data.Animations[row.Track].Clips.push_back(clip);
                                Changed();
                            }
                        AssetFileRows(m_Data.Animations[row.Track].Sprites ? AssetType::SpriteAnimation :
                                                                             AssetType::AnimationClip,
                                      [](const std::string&) { return true; });
                        ImGui::EndMenu();
                    }
                    break;
                case RowKind::Pattern:
                    if (ImGui::MenuItem(ICON_FA_PLUS "  Add pattern clip here"))
                    {
                        SetPlayhead(t);
                        AddPatternClip(row.Track);
                    }
                    break;
                case RowKind::Audio:
                    if (ImGui::BeginMenu(ICON_FA_PLUS "  Add audio clip here"))
                    {
                        bool any = false;
                        for (const auto& choice : m_Choices)
                            if (choice.Type == AssetType::AudioClip)
                            {
                                any = true;
                                if (MenuChoice(choice))
                                    AddAudioClip(row.Track, choice.ID, t);
                            }
                        if (!any)
                            ImGui::TextDisabled("Import an audio file to add it.");
                        ImGui::EndMenu();
                    }
                    break;
                case RowKind::Space: {
                    auto e = BoundEntity(row.Binding);
                    if (e && e.HasComponent<MultiParentConstraintComponent>() &&
                        ImGui::BeginMenu("Switch to source here"))
                    {
                        auto count = e.GetComponent<MultiParentConstraintComponent>().Sources.size();
                        for (uint32_t i = 0; i < count; ++i)
                        {
                            ImGui::PushID(int(i));
                            if (ImGui::MenuItem(SpaceLabel(GetScene(), e, i).c_str()))
                                RecordSpace(row.Track, m_Time, i);
                            ImGui::PopID();
                        }
                        ImGui::EndMenu();
                    }
                    break;
                }
                case RowKind::Activation:
                    if (ImGui::MenuItem(ICON_FA_PLUS "  Add active range here"))
                        m_Data.Activations[row.Track].Ranges.push_back({t, std::min(m_Data.Length, t + 1)}), Changed();
                    break;
                case RowKind::Particle:
                    if (ImGui::MenuItem(ICON_FA_PLUS "  Add particle section here"))
                    {
                        if (const auto added = TimelineParticleEditing::AddSection(m_Data, row.Track, m_MenuTime))
                        {
                            // Select the new section: the indices after it moved up by one.
                            Single({RowKind::Particle, row.Track, *added, m_MenuTime});
                            Changed();
                        }
                        else
                            m_Status = "Refused: no room for a particle section here.";
                    }
                    break;
                case RowKind::Events:
                    if (ImGui::MenuItem(ICON_FA_PLUS "  Add event here"))
                    {
                        TimelineEvent e;
                        e.Time = t;
                        e.Name = "Event" + std::to_string(m_Data.Events.size());
                        m_Data.Events.push_back(e);
                        Changed();
                    }
                    break;
                case RowKind::Cuts:
                    if (ImGui::BeginMenu(ICON_FA_PLUS "  Add cut here"))
                    {
                        for (const auto& b : m_Data.Bindings)
                        {
                            Entity e = BoundEntity(b.ID);
                            if (e && e.HasComponent<CameraComponent>() && ImGui::MenuItem(b.Name.c_str()))
                                m_Data.CameraCuts.push_back({t, std::min(m_Data.Length, t + 1), b.ID}), Changed();
                        }
                        ImGui::TextDisabled("Bind a camera entity to cut to it.");
                        ImGui::EndMenu();
                    }
                    break;
            }
            ImGui::EndPopup();
        }
    }
} // namespace Kans
