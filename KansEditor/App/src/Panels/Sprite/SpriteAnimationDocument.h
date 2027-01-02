#pragma once
#include <misc/cpp/imgui_stdlib.h>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Panels/ContentBrowser/ContentBrowserPanel.h"
#include "KansEditorCore/Assets/AssetDocuments.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Assets/SceneAssetImportQueue.h"
#include "KansEditorCore/Assets/SpriteSequences.h"
#include "SpritePicturePlan.h"
#include "UI/Windows/AssetEditorWindow.h"
#include "UI/Fields/PropertyGrid.h"

namespace Kans
{
    class SpriteAnimationDocument final : public AssetEditorDocument
    {
        using Path = std::filesystem::path;
        EditorAssetImportService&      m_Service;
        SceneAssetImportQueue&         m_Queue;
        ContentBrowserPanel&           m_Browser;
        std::function<AssetManager*()> m_Assets;
        Path                           m_File;
        AssetDocument                  m_History;
        Ref<SpriteAnimation>           m_Data;
        SpriteClock                    m_Clock;
        size_t                         m_Selected = 0, m_Frame = 0, m_Anchor = 0;
        std::vector<SpriteFrame>       m_Clipboard;
        SpritePicturePlan              m_Pictures;
        std::string                    m_Error;
        bool                           m_Onion = false, m_Pivot = true, m_Play = false, m_Repeat = true;
        int                            m_Background  = 0;
        float                          m_Speed       = 1;
        uint32_t                       m_InitialHold = 1;
        void                           Refresh()
        {
            m_Clock    = {};
            m_Play     = false;
            m_Data     = SpriteAnimation::Decode(m_History.Current);
            m_Selected = m_Frame = m_Anchor = 0;
        }
        Ref<const AssetRegistry> m_Registry;
        void                     Scan()
        {
            m_Registry = m_Service.GetRuntimeAssetRegistry();
            if (m_Data && !m_Data->Folder.empty())
                m_Pictures.Scan(m_Service, std::filesystem::u8path(m_Data->Folder), {}, m_Data.get());
        }
        void Commit()
        {
            m_Play  = false;
            m_Clock = {};
            for (auto& a : m_Data->Animations)
            {
                if (a.Frames.empty())
                    a.Loop = a.Loop == SpriteLoop::Range ? SpriteLoop::Once : a.Loop;
                else if (a.Loop == SpriteLoop::Range)
                {
                    a.Last  = std::min(a.Last, a.Frames.size() - 1);
                    a.First = std::min(a.First, a.Last);
                }
            }
            m_History.Commit(m_Data->Encode());
        }
        void Select(size_t i)
        {
            m_Selected = i;
            m_Frame = m_Anchor = 0;
            m_Play             = false;
            m_Clock            = {};
        }
        std::string Unique(std::string base)
        {
            std::string name = base;
            for (int i = 2; m_Data->Find(name); ++i)
                name = base + " " + std::to_string(i);
            return name;
        }

    public:
        struct RowDrag
        {
            const SpriteAnimationDocument* Owner;
            size_t                         Index;
            bool                           CanDrop(const SpriteAnimationDocument& target, size_t count) const
            {
                return Owner == &target && Index < count;
            }
        };

    private:
        void List()
        {
            auto& rows = m_Data->Animations;
            if (ImGui::Button("New"))
            {
                SpriteMovement row;
                row.Name = Unique("Animation");
                rows.push_back(row);
                Select(rows.size() - 1);
                Commit();
            }
            if (!rows.empty())
            {
                ImGui::SameLine();
                if (ImGui::Button("Duplicate"))
                {
                    auto copy = rows[m_Selected];
                    copy.Name = Unique(copy.Name);
                    rows.push_back(std::move(copy));
                    Select(rows.size() - 1);
                    Commit();
                }
                if (ImGui::Button("Delete animation"))
                {
                    rows.erase(rows.begin() + m_Selected);
                    Select(0);
                    Commit();
                }
            }
            for (size_t i = 0; i < rows.size(); ++i)
            {
                ImGui::PushID(int(i));
                if (ImGui::Selectable(rows[i].Name.c_str(), i == m_Selected))
                    Select(i);
                if (ImGui::BeginDragDropSource())
                {
                    RowDrag drag {this, i};
                    ImGui::SetDragDropPayload("sprite_movement", &drag, sizeof(drag));
                    ImGui::TextUnformatted(rows[i].Name.c_str());
                    ImGui::EndDragDropSource();
                }
                if (ImGui::BeginDragDropTarget())
                {
                    if (auto p = ImGui::AcceptDragDropPayload("sprite_movement"))
                    {
                        auto drag = *static_cast<const RowDrag*>(p->Data);
                        auto from = drag.Index;
                        if (drag.CanDrop(*this, rows.size()))
                        {
                            auto value = std::move(rows[from]);
                            rows.erase(rows.begin() + from);
                            rows.insert(rows.begin() + i, std::move(value));
                            Select(i);
                            Commit();
                        }
                    }
                    ImGui::EndDragDropTarget();
                }
                ImGui::PopID();
            }
            if (!m_Data->Folder.empty())
            {
                if (ImGui::Button("Check folder"))
                    Scan();
                if (!m_Pictures.Draw(m_Service, [&] { Scan(); }))
                    return;
                auto& additions = m_Pictures.Sequences;
                for (size_t i = 0; i < additions.size(); ++i)
                {
                    auto& row = additions[i].Movement;
                    if (ImGui::Button((std::to_string(row.Frames.size()) + " new frames in " + row.Name).c_str()))
                    {
                        auto found = std::find_if(
                            rows.begin(), rows.end(), [&](const SpriteMovement& a) { return a.Name == row.Name; });
                        if (found == rows.end())
                            rows.push_back(row);
                        else
                            found->Frames.insert(found->Frames.end(), row.Frames.begin(), row.Frames.end());
                        additions.erase(additions.begin() + i);
                        Commit();
                        break;
                    }
                }
            }
        }
        void Details(SpriteMovement& a)
        {
            bool changed = false;
            if (PropertyGrid::BeginGroup("Animation"))
            {
                auto name = a.Name;
                if (PropertyGrid::InputText("Name", name) && !name.empty() && !m_Data->Find(name))
                {
                    a.Name  = name;
                    changed = true;
                }
                if (PropertyGrid::Row("Rate"))
                {
                    double rate = a.Rate;
                    if (ImGui::InputDouble("##rate", &rate, 0, 0, "%.2f") && rate > 0 && std::isfinite(rate))
                    {
                        a.Rate  = rate;
                        changed = true;
                    }
                }
                int mode = int(a.Loop);
                if (PropertyGrid::Row("Loop") && ImGui::Combo("##loop", &mode, "Once\0Loop\0Back and forth\0Range\0"))
                {
                    a.Loop = SpriteLoop(mode);
                    if (!a.Frames.empty())
                        a.Last = a.Frames.size() - 1;
                    changed = true;
                }
                if (a.Loop == SpriteLoop::Range)
                {
                    int range[] = {int(a.First + 1), int(a.Last + 1)};
                    if (PropertyGrid::Row("Range") && ImGui::DragInt2("##range", range, 1, 1, int(a.Frames.size())))
                    {
                        a.First = std::max(1, range[0]) - 1;
                        a.Last  = std::max(1, range[1]) - 1;
                        changed = true;
                    }
                }
                PropertyGrid::EndGroup();
            }
            if (m_Frame < a.Frames.size() && PropertyGrid::BeginGroup("Frame"))
            {
                auto& frame = a.Frames[m_Frame];
                auto  hold  = frame.Hold;
                if (PropertyGrid::Row("Hold") && ImGui::InputScalar("##hold", ImGuiDataType_U32, &hold) && hold)
                {
                    for (size_t i = std::min(m_Frame, m_Anchor); i <= std::max(m_Frame, m_Anchor); ++i)
                        a.Frames[i].Hold = hold;
                    changed = true;
                }
                std::string label = "Missing";
                if (frame.Sprite.IsValid() && m_Assets())
                {
                    auto sprite = m_Assets()->Request<SpriteAsset>(frame.Sprite);
                    if (sprite.IsReady())
                        label = sprite.Asset->Region.Name;
                    else if (sprite.State == AssetLoadState::Loading)
                        label = "Loading";
                }
                if (PropertyGrid::Row("Sprite"))
                {
                    ImGui::BeginDisabled();
                    ImGui::InputText("##sprite", &label, ImGuiInputTextFlags_ReadOnly);
                    ImGui::EndDisabled();
                }
                for (size_t i = 0; i < frame.Events.size(); ++i)
                {
                    auto& cue = frame.Events[i];
                    ImGui::PushID(int(i));
                    auto eventName = cue.Name;
                    if (PropertyGrid::InputText("Event", eventName) && !eventName.empty())
                    {
                        cue.Name = std::move(eventName);
                        changed  = true;
                    }
                    changed |= PropertyGrid::InputText("Text", cue.Text);
                    bool number = cue.Number.has_value();
                    if (PropertyGrid::Checkbox("Use number", number))
                    {
                        cue.Number = number ? std::optional<double>(0) : std::nullopt;
                        changed    = true;
                    }
                    if (cue.Number && PropertyGrid::Row("Number"))
                        changed |= ImGui::InputDouble("##number", &*cue.Number, 0, 0);
                    bool remove = ImGui::SmallButton("Remove event");
                    ImGui::PopID();
                    if (remove)
                    {
                        frame.Events.erase(frame.Events.begin() + i);
                        changed = true;
                        break;
                    }
                }
                if (ImGui::Button("Add event"))
                {
                    frame.Events.push_back({"Event"});
                    changed = true;
                }
                PropertyGrid::EndGroup();
            }
            if (changed)
                Commit();
        }
        void Preview(SpriteMovement& a, float height)
        {
            auto count = a.Frames.size();
            if (count)
            {
                if (ImGui::Button(m_Play ? "Pause" : "Play"))
                {
                    m_Play = !m_Play;
                    if (m_Play && (!m_Clock.Clip || m_Clock.Finished || m_Clock.Frame != m_Frame))
                    {
                        if (m_Clock.Finished)
                            m_Frame = 0;
                        m_Clock.Library = m_Data;
                        m_Clock.Play(a.Name);
                        m_Clock.Seek(m_Frame);
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("<"))
                {
                    m_Play   = false;
                    m_Anchor = m_Frame = (m_Frame + count - 1) % count;
                }
                ImGui::SameLine();
                if (ImGui::Button(">"))
                {
                    m_Play   = false;
                    m_Anchor = m_Frame = (m_Frame + 1) % count;
                }
                ImGui::SameLine();
                ImGui::Checkbox("Repeat", &m_Repeat);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(65);
                ImGui::DragFloat("##speed", &m_Speed, .01f, 0, 0, "%.2fx");
                if (m_Play)
                {
                    m_Clock.Step(ImGui::GetIO().DeltaTime * m_Speed,
                                 {},
                                 m_Repeat ? (a.Loop == SpriteLoop::Once ? SpriteLoop::Loop : a.Loop) :
                                            SpriteLoop::Once);
                    if (m_Clock.Finished)
                    {
                        m_Play = false;
                    }
                    m_Anchor = m_Frame = m_Clock.Frame;
                }
            }
            ImGui::Checkbox("Onion skin", &m_Onion);
            ImGui::SameLine();
            ImGui::Checkbox("Pivot", &m_Pivot);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(90);
            ImGui::Combo("##background", &m_Background, "Dark\0Light\0Grey\0");
            auto   pos   = ImGui::GetCursorScreenPos();
            auto   width = ImGui::GetContentRegionAvail().x;
            auto*  draw  = ImGui::GetWindowDrawList();
            ImVec2 center(pos.x + width * .5f, pos.y + height * .5f);
            ImGui::InvisibleButton("##preview", {std::max(1.f, width), height});
            ImVec2 bottom(pos.x + width, pos.y + height);
            draw->AddRectFilled(pos,
                                bottom,
                                m_Background == 0 ? IM_COL32(28, 29, 32, 255) :
                                m_Background == 1 ? IM_COL32(245, 245, 245, 255) :
                                                    IM_COL32(112, 112, 112, 255));
            draw->PushClipRect(pos, bottom, true);
            auto picture = [&](size_t i, int alpha) {
                auto  id      = a.Frames[i].Sprite;
                auto  texture = m_Browser.SpriteThumbnail(id, 512);
                auto* assets  = m_Assets();
                if (!assets)
                    return;
                auto sprite = assets->Request<SpriteAsset>(id);
                if (sprite.State == AssetLoadState::Failed)
                {
                    auto text = a.Name + " frame " + std::to_string(i + 1) + ": missing sprite";
                    draw->AddText(pos, IM_COL32(255, 98, 80, 255), text.c_str());
                    return;
                }
                if (!sprite.IsReady() || !texture)
                    return;
                auto&  region = sprite.Asset->Region;
                float  scale  = std::min(width, height) / 256.f;
                float  w = region.Rect.z * scale, h = region.Rect.w * scale;
                ImVec2 start(center.x - w * region.Pivot.x, center.y - h * (1 - region.Pivot.y));
                draw->AddImage(ImTextureID(texture->GetImGuiTextureID()),
                               start,
                               {start.x + w, start.y + h},
                               {0, 1},
                               {1, 0},
                               IM_COL32(255, 255, 255, alpha));
            };
            if (count)
            {
                if (m_Onion && m_Frame)
                    picture(m_Frame - 1, 60);
                if (m_Onion && m_Frame + 1 < count)
                    picture(m_Frame + 1, 60);
                picture(m_Frame, 255);
            }
            if (m_Pivot)
            {
                draw->AddLine({center.x - 6, center.y}, {center.x + 6, center.y}, IM_COL32(255, 176, 34, 255));
                draw->AddLine({center.x, center.y - 6}, {center.x, center.y + 6}, IM_COL32(255, 176, 34, 255));
            }
            draw->PopClipRect();
        }
        void Strip(SpriteMovement& a)
        {
            auto& frames = a.Frames;
            auto  first = std::min(m_Anchor, m_Frame), last = std::max(m_Anchor, m_Frame);
            if (!frames.empty())
            {
                if (ImGui::SmallButton("Copy"))
                    m_Clipboard.assign(frames.begin() + first, frames.begin() + last + 1);
                ImGui::SameLine();
                if (ImGui::SmallButton("Reverse"))
                {
                    std::reverse(frames.begin() + first, frames.begin() + last + 1);
                    Commit();
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Delete"))
                {
                    frames.erase(frames.begin() + first, frames.begin() + last + 1);
                    m_Frame = m_Anchor = 0;
                    Commit();
                }
                ImGui::SameLine();
            }
            if (ImGui::SmallButton("Paste") && !m_Clipboard.empty())
            {
                auto pos = frames.empty() ? 0 : m_Frame + 1;
                frames.insert(frames.begin() + pos, m_Clipboard.begin(), m_Clipboard.end());
                m_Frame = m_Anchor = pos;
                Commit();
            }
            ImGui::BeginChild("Frames", {0, 112}, false, ImGuiWindowFlags_HorizontalScrollbar);
            float unit = ImGui::GetTextLineHeight() * 3;
            for (size_t i = 0; i < frames.size(); ++i)
            {
                auto& f = frames[i];
                ImGui::PushID(int(i));
                auto  pos   = ImGui::GetCursorScreenPos();
                float width = unit * f.Hold;
                if (ImGui::Selectable("##frame",
                                      i >= std::min(m_Frame, m_Anchor) && i <= std::max(m_Frame, m_Anchor),
                                      0,
                                      {width - 6, unit + 20}))
                {
                    m_Play  = false;
                    m_Frame = i;
                    if (!ImGui::GetIO().KeyShift)
                        m_Anchor = i;
                }
                if (ImGui::IsItemVisible())
                {
                    auto draw = ImGui::GetWindowDrawList();
                    if (!f.Events.empty())
                        draw->AddTriangleFilled(
                            {pos.x, pos.y}, {pos.x + 10, pos.y}, {pos.x + 5, pos.y + 8}, IM_COL32(255, 180, 48, 255));
                    draw->AddText(
                        {pos.x + 12, pos.y}, ImGui::GetColorU32(ImGuiCol_Text), std::to_string(i + 1).c_str());
                    if (auto texture = m_Browser.SpriteThumbnail(f.Sprite, 128))
                    {
                        auto scale = (unit - 8) / std::max(texture->GetWidth(), texture->GetHeight());
                        draw->AddImage(ImTextureID(texture->GetImGuiTextureID()),
                                       {pos.x, pos.y + 20},
                                       {pos.x + texture->GetWidth() * scale, pos.y + 20 + texture->GetHeight() * scale},
                                       {0, 1},
                                       {1, 0});
                    }
                }
                if (ImGui::BeginDragDropSource())
                {
                    RowDrag drag {this, i};
                    ImGui::SetDragDropPayload("sprite_frame", &drag, sizeof(drag));
                    ImGui::Text("Frame %zu", i + 1);
                    ImGui::EndDragDropSource();
                }
                if (ImGui::BeginDragDropTarget())
                {
                    if (auto p = ImGui::AcceptDragDropPayload("sprite_frame"))
                    {
                        auto drag = *static_cast<const RowDrag*>(p->Data);
                        auto from = drag.Index;
                        if (drag.CanDrop(*this, frames.size()))
                        {
                            if (from < i)
                                std::rotate(frames.begin() + from, frames.begin() + from + 1, frames.begin() + i + 1);
                            else
                                std::rotate(frames.begin() + i, frames.begin() + from, frames.begin() + from + 1);
                            m_Frame = m_Anchor = i;
                            Commit();
                        }
                    }
                    ImGui::EndDragDropTarget();
                }
                ImGui::SameLine(0, 0);
                ImGui::Button("##edge", {6, unit + 20});
                if (ImGui::IsItemActivated())
                    m_InitialHold = f.Hold;
                if (ImGui::IsItemActive())
                    f.Hold = uint32_t(
                        std::max(1.0, std::round(double(m_InitialHold) + ImGui::GetMouseDragDelta().x / unit)));
                if (ImGui::IsItemDeactivated() && f.Hold != m_InitialHold)
                    Commit();
                ImGui::PopID();
                ImGui::SameLine();
            }
            ImGui::Button("Drop sprites", {120, unit + 20});
            ImGui::EndChild();
            if (ImGui::BeginDragDropTarget())
            {
                if (auto p = ImGui::AcceptDragDropPayload("sprite_asset"))
                {
                    auto id = AssetID::FromString(std::string(static_cast<const char*>(p->Data), p->DataSize));
                    if (id.IsValid())
                    {
                        frames.push_back({id});
                        Commit();
                    }
                }
                if (auto p = ImGui::AcceptDragDropPayload("asset_payload"))
                {
                    auto path  = std::filesystem::u8path(std::string(static_cast<const char*>(p->Data), p->DataSize));
                    auto paths = m_Browser.GetSelectedFiles();
                    if (std::find(paths.begin(), paths.end(), path) == paths.end())
                        paths = {path};
                    std::set<Path> files;
                    for (auto& file : paths)
                        files.insert(m_Service.LogicalSourcePath(file).GetPath());
                    try
                    {
                        auto additions = SpriteSequences(m_Service.GetKnownSources(), {}, files);
                        if (additions.empty())
                            m_Error = "Prepare sprites in Picture import settings first.";
                        else
                        {
                            for (auto& seq : additions)
                                frames.insert(frames.end(), seq.Movement.Frames.begin(), seq.Movement.Frames.end());
                            Commit();
                            m_Error.clear();
                        }
                    }
                    catch (const std::exception& e)
                    {
                        m_Error = e.what();
                    }
                }
                ImGui::EndDragDropTarget();
            }
        }

    public:
        SpriteAnimationDocument(EditorAssetImportService&      service,
                                SceneAssetImportQueue&         queue,
                                ContentBrowserPanel&           browser,
                                std::function<AssetManager*()> assets,
                                Path                           path,
                                AssetDocument*                 draft = nullptr) :
            m_Service(service), m_Queue(queue), m_Browser(browser), m_Assets(std::move(assets)), m_File(std::move(path))
        {
            if (draft && !draft->Current.empty())
            {
                m_Data    = SpriteAnimation::Decode(draft->Current);
                m_History = std::exchange(*draft, AssetDocument {});
                Scan();
            }
            else
                Revert();
        }
        const Path& GetFile() const override { return m_File; }
        void        SetFile(const Path& path) override { m_File = path; }
        bool        IsDirty() const override { return m_History.Dirty(); }
        bool        CanUndo() const override { return !m_History.Undo.empty(); }
        bool        CanRedo() const override { return !m_History.Redo.empty(); }
        void        Undo() override
        {
            if (CanUndo())
            {
                m_History.Step(false);
                Refresh();
            }
        }
        void Redo() override
        {
            if (CanRedo())
            {
                m_History.Step(true);
                Refresh();
            }
        }
        AutosaveSource CaptureAutosave() override
        {
            return {m_File, "Sprite animation", [text = m_History.Current] { return text; }};
        }
        void Recover(const std::string& text)
        {
            m_History.Commit(text);
            Refresh();
        }
        void Revert() override
        {
            auto data = ReadProductFile(m_File);
            if (auto e = std::get_if<AssetError>(&data))
            {
                m_Error = e->Message;
                return;
            }
            auto&       bytes = std::get<std::vector<std::byte>>(data);
            std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            try
            {
                m_Data = SpriteAnimation::Decode(text);
                m_History.Reset(text, m_Data->Encode());
                Select(0);
                m_Error.clear();
                Scan();
            }
            catch (const std::exception& e)
            {
                m_Error = e.what();
            }
        }
        bool Save() override
        {
            if (!m_Data || m_Service.IsReadOnly(m_File))
                return false;
            if (IsDirty())
                if (auto error = m_History.Save(m_File, m_History.Current))
                {
                    m_Error = error->Message;
                    return false;
                }
            m_Queue.Request({m_File});
            m_Error.clear();
            return true;
        }
        AssetDocument* ToolDocument(bool refresh)
        {
            if (refresh)
                Refresh();
            return &m_History;
        }
        void DrawPanel(const std::string&) override
        {
            if (!m_Error.empty())
                ImGui::TextWrapped("%s", m_Error.c_str());
            if (!m_Data)
                return;
            m_Browser.UpdateThumbnails();
            if (!m_Data->Folder.empty() && m_Registry != m_Service.GetRuntimeAssetRegistry())
            {
                try
                {
                    Scan();
                }
                catch (const std::exception& e)
                {
                    m_Error = e.what();
                }
            }
            auto  size   = ImGui::GetContentRegionAvail();
            float scale  = ImGui::GetTextLineHeight() / 14.f;
            bool  narrow = size.x < 680 * scale;
            ImGui::BeginDisabled(m_Service.IsReadOnly(m_File));
            ImGui::BeginChild("Animations", {narrow ? 0.f : 175.f * scale, narrow ? 105.f : 0.f});
            List();
            ImGui::EndChild();
            if (!m_Data->Animations.empty())
            {
                auto& a = m_Data->Animations[m_Selected];
                if (!narrow)
                    ImGui::SameLine();
                ImGui::BeginChild("Playback",
                                  {narrow ? 0.f : std::max(100.f, ImGui::GetContentRegionAvail().x - 250 * scale),
                                   narrow ? 375.f : 0.f});
                Preview(a, narrow ? 155.f : std::max(110.f, size.y - 235));
                Strip(a);
                ImGui::EndChild();
                if (!narrow)
                    ImGui::SameLine();
                ImGui::BeginChild("Selection", {0, narrow ? 350.f : 0.f});
                Details(a);
                ImGui::EndChild();
            }
            ImGui::EndDisabled();
        }
    };
} // namespace Kans