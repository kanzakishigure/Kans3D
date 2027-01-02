#include "TimelinePanel.h"
#include <exception>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>
#include <system_error>
#include <utility>
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <misc/cpp/imgui_stdlib.h>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Physics/Cloth/ClothPlayback.h"
#include "Kans3D/Physics/Motion/RigidBake.h"
#include "Kans3D/Scene/Components/Components.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Timeline/Import/TimelineImporter.h"
#include "Kans3D/Timeline/TimelineAudioPlayer.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "Kans3D/Timeline/TimelineProperty.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Scene/EntityNames.h"
#include "KansEditorCore/Panels/ContentBrowser/BrowserModel.h"
#include "KansEditorCore/UI/SourceBuild.h"
#include "UI/Docking/PanelFocus.h"
#include "TimelineFieldPreview.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Widgets/TimelineKeys.h"
#include "TimelinePanelControls.h"

namespace Kans
{
    using namespace TimelineControls;

    namespace TimelineControls
    {
        // A preset entered from its clip has a parent but no subsequence binding map.
        constexpr size_t PresetSection   = size_t(-1);

        std::filesystem::path Canonical(const std::filesystem::path& path)
        {
            std::error_code error;
            auto            result = std::filesystem::weakly_canonical(path, error);
            return error ? path : result;
        }
    } // namespace TimelineControls

    TimelinePlayerComponent* TimelinePanel::Component() const
    {
        auto* scene = GetScene();
        if (!scene || !m_Owner)
            return nullptr;
        Entity owner = scene->GetEntityByUUID(m_Owner);
        return owner && owner.HasComponent<TimelinePlayerComponent>() ? &owner.GetComponent<TimelinePlayerComponent>() :
                                                                        nullptr;
    }

    Entity TimelinePanel::BoundEntity(const std::string& binding) const
    {
        auto* c = Component();
        if (!c)
            return {};
        auto key = binding;
        for (auto it = m_Parents.rbegin(); it != m_Parents.rend(); ++it)
        {
            if (it->Section == PresetSection)
                return {};
            const auto& section = it->Data.Subsequences.at(it->Section);
            if (auto entity = section.Entities.find(key); entity != section.Entities.end())
                return GetScene()->GetEntityByUUID(entity->second);
            if (auto host = section.Bindings.find(key); host != section.Bindings.end())
                key = host->second;
        }
        auto found = c->Bindings.find(key);
        return found == c->Bindings.end() ? Entity {} : GetScene()->GetEntityByUUID(found->second);
    }

    std::vector<Entity> TimelinePanel::Players() const
    {
        std::vector<Entity> result;
        if (auto scene = GetScene())
        {
            auto stack = scene->GetRootEntities();
            std::reverse(stack.begin(), stack.end());
            while (!stack.empty())
            {
                auto entity = stack.back();
                stack.pop_back();
                if (entity.HasComponent<TimelinePlayerComponent>())
                    result.push_back(entity);
                auto children = scene->GetChildren(entity);
                stack.insert(stack.end(), children.rbegin(), children.rend());
            }
        }
        return result;
    }

    AssetID TimelinePanel::FileID(const std::filesystem::path& file) const
    {
        auto path = Canonical(file);
        for (const auto& choice : m_Choices)
            if (choice.Type == AssetType::Timeline && Canonical(choice.SourcePath) == path)
                return choice.ID;
        return {};
    }

    std::filesystem::path TimelinePanel::SourcePath(AssetID id) const
    {
        for (const auto& choice : m_Choices)
            if (choice.Type == AssetType::Timeline && id.IsValid() && choice.ID == id)
                return choice.SourcePath;
        return {};
    }

    void TimelinePanel::Select(const std::vector<UUID>& ids)
    {
        m_Hierarchy.SetSelected({});
        if (GetScene())
            for (auto id : ids)
                m_Hierarchy.ToggleSelected(GetScene()->GetEntityByUUID(id));
    }

    bool TimelinePanel::IsReadOnly() const { return m_Follow.ReadOnly() || m_Source.ReadOnly; }

    AssetDocument* TimelinePanel::ToolDocument(const std::filesystem::path& file, bool editing)
    {
        auto document = [&](TimelineAudioEditing::History& history, const TimelineData& data, bool dirty) {
            if (history.HasPending() || !history.Problem().empty())
                throw std::runtime_error(history.Problem().empty() ? "Finish editing the timeline first" :
                                                                     history.Problem());
            history.Document.Materialize();
            if ((editing || dirty) && history.Document.Current != TimelineImporter::SerializeSource(data))
                throw std::runtime_error("Save or discard the open timeline edits first");
            return &history.Document;
        };
        if (m_Loaded && Canonical(m_File) == Canonical(file))
            return document(m_History, m_Data, m_Dirty);
        for (auto& parent : m_Parents)
            if (Canonical(parent.File) == Canonical(file))
                return document(parent.History, parent.Data, parent.Dirty);
        const auto key = Canonical(file);
        if (!editing && !m_ToolDocuments.count(key))
            return nullptr;
        auto& doc        = m_ToolDocuments[key];
        doc.HistoryLimit = TimelineAudioEditing::History::MaxSteps;
        return &doc;
    }

    void TimelinePanel::RefreshPanel(const std::filesystem::path& file)
    {
        auto refresh = [&](const AssetDocument& doc, TimelineData& data, Source& source, bool& dirty) {
            data  = DecodeTimelineNode(YAML::Load(doc.Current));
            dirty = doc.Dirty();
            if (source.Text != doc.Disk)
            {
                source.Text     = doc.Disk;
                source.Modified = std::filesystem::last_write_time(file);
            }
        };
        if (m_Loaded && Canonical(m_File) == Canonical(file))
        {
            StopPreview();
            refresh(m_History.Document, m_Data, m_Source, m_Dirty);
            Single({});
            m_Taps.clear();
            m_AutoBindings.clear();
            m_Watched.clear();
            m_Time        = std::clamp(m_Time, 0., m_Data.Length);
            m_PlayerDirty = m_NeedsEvaluate = m_AudioDirty = true;
            m_AudioError.clear();
            m_CheckedChange.reset();
        }
        for (auto& parent : m_Parents)
            if (Canonical(parent.File) == Canonical(file))
                refresh(parent.History.Document, parent.Data, parent.Original, parent.Dirty);
    }

    bool TimelinePanel::HasChanges() const
    {
        return m_Dirty ||
               std::any_of(m_ToolDocuments.begin(),
                           m_ToolDocuments.end(),
                           [](const auto& item) { return item.second.Dirty(); }) ||
               std::any_of(m_Parents.begin(), m_Parents.end(), [](const Parent& parent) { return parent.Dirty; });
    }

    bool TimelinePanel::HasChanges(const std::filesystem::path& file) const
    {
        auto it = m_ToolDocuments.find(Canonical(file));
        return (it != m_ToolDocuments.end() && it->second.Dirty()) ||
               (m_Dirty && Canonical(m_File) == Canonical(file)) ||
               std::any_of(m_Parents.begin(), m_Parents.end(), [&](const Parent& parent) {
                   return parent.Dirty && Canonical(parent.File) == Canonical(file);
               });
    }

    void TimelinePanel::Switch(bool all, std::function<void()> action)
    {
        CaptureEdits();
        // Background drafts follow their file into the panel and survive navigation.
        if (!m_Dirty && (!all || std::none_of(m_Parents.begin(), m_Parents.end(), [](const Parent& parent) {
                return parent.Dirty;
            })))
            return action();
        if (!ConfirmSwitch)
        {
            m_Status = "Save changes before switching timelines.";
            return;
        }
        ConfirmSwitch(all, [this, scene = GetScene(), action = std::move(action)] {
            if (scene != GetScene())
            {
                Notice("Scene changed. Timeline switch cancelled.");
                return;
            }
            action();
        });
    }

    TimelinePanel::Visit TimelinePanel::Current() const
    {
        Visit visit;
        visit.Owner = m_Owner;
        for (auto& parent : m_Parents)
            visit.Path.push_back({parent.File, parent.ID, parent.Time, parent.Scroll, parent.Rows, parent.Section});
        visit.Path.push_back({m_File, m_Asset, m_Time, m_Scroll, m_RowScroll, 0});
        return visit;
    }

    void TimelinePanel::Remember()
    {
        if (m_Loaded || m_Owner)
            m_Back.push_back(Current());
        m_Forward.clear();
    }

    void TimelinePanel::Start(UUID owner, AssetID id, std::filesystem::path file)
    {
        StopPreview();
        m_Parents.clear();
        m_Notice.clear();
        m_Owner = owner;
        m_Scene = GetScene();
        m_Follow.Follow(owner);
        m_Asset = id;
        m_Drag  = DragKind::None;
        Single({});
        m_Time = m_Scroll = m_RowScroll = 0;
        Load(std::move(file));
        if (!owner && !m_File.empty() && std::find(m_Files.begin(), m_Files.end(), m_File) == m_Files.end())
            m_Files.push_back(m_File);
    }

    void TimelinePanel::OpenFile(const std::filesystem::path& file)
    {
        SyncScene();
        if (ShowTimeline)
            ShowTimeline();
        auto id = FileID(file);
        if (m_EditPreset.IsValid() && id == m_EditPreset)
        {
            Remember();
            Push(PresetSection, id);
            return;
        }
        Entity owner;
        if (id.IsValid())
            for (auto entity : Players())
                if (entity.GetComponent<TimelinePlayerComponent>().Timeline == id)
                {
                    if (!owner || m_Hierarchy.IsSelected(entity))
                        owner = entity;
                    if (entity == m_Hierarchy.GetSelected())
                        break;
                }
        if (owner)
            return OpenPlayer(owner, true);
        if (!m_Owner && m_Parents.empty() && m_Loaded && Canonical(m_File) == Canonical(file))
        {
            m_Pinned = true;
            return;
        }
        Switch(true, [this, file, id] {
            Remember();
            Start(0, id, file);
            m_Pinned = true;
        });
    }

    void TimelinePanel::Open(Entity owner) { OpenPlayer(owner, false); }

    void TimelinePanel::OpenPlayer(Entity owner, bool select)
    {
        SyncScene();
        if (!owner || !owner.HasComponent<TimelinePlayerComponent>())
            return;
        auto uuid = owner.GetUUID();
        auto id   = owner.GetComponent<TimelinePlayerComponent>().Timeline;
        if (uuid == m_Owner && id == m_Asset && m_Parents.empty() && (m_Loaded || !id.IsValid()))
            return;
        // A hierarchy click already changed selection. Keep the complete old selection until
        // the save question succeeds, including the primary actor used by auto key.
        std::vector<UUID> requested;
        if (!select && HasChanges() && m_Hierarchy.GetSelected() == owner)
        {
            for (auto entity : m_Hierarchy.GetSelection())
                requested.push_back(entity.GetUUID());
            Select(m_Selection);
        }
        Switch(true, [this, uuid, id, select, requested] {
            Entity target = GetScene() ? GetScene()->GetEntityByUUID(uuid) : Entity {};
            if (!target || !target.HasComponent<TimelinePlayerComponent>() ||
                target.GetComponent<TimelinePlayerComponent>().Timeline != id)
            {
                Notice("Timeline Player changed. Open it again.");
                return;
            }
            Remember();
            auto pending = m_PendingPlayers.find(uuid);
            Start(uuid, id, pending == m_PendingPlayers.end() ? std::filesystem::path {} : pending->second);
            if (!requested.empty())
                Select(requested);
            else if (select && !m_Hierarchy.IsSelected(target))
                m_Hierarchy.SetSelected(target);
            m_Selection.clear();
            for (auto entity : m_Hierarchy.GetSelection())
                m_Selection.push_back(entity.GetUUID());
        });
    }

    void TimelinePanel::Navigate(bool forward)
    {
        auto& from = forward ? m_Forward : m_Back;
        while (!from.empty())
        {
            auto& visit  = from.back();
            auto  entity = visit.Owner && GetScene() ? GetScene()->GetEntityByUUID(visit.Owner) : Entity {};
            bool  valid =
                !visit.Owner || (entity && entity.HasComponent<TimelinePlayerComponent>() &&
                                 entity.GetComponent<TimelinePlayerComponent>().Timeline == visit.Path.front().ID);
            for (auto& loc : visit.Path)
            {
                std::error_code ec;
                if (!loc.File.empty() && !std::filesystem::is_regular_file(loc.File, ec))
                    valid = false;
            }
            if (!valid)
            {
                from.pop_back();
                continue;
            }
            auto   here   = Current();
            size_t common = 0;
            while (here.Owner == visit.Owner && common < here.Path.size() && common < visit.Path.size())
            {
                auto& a = here.Path[common];
                auto& b = visit.Path[common];
                if (a.ID != b.ID || a.File != b.File ||
                    (common && here.Path[common - 1].Section != visit.Path[common - 1].Section))
                    break;
                ++common;
            }
            auto go = [this, forward, common] {
                auto& stack = forward ? m_Forward : m_Back;
                if (stack.empty())
                    return;
                auto target = std::move(stack.back());
                stack.pop_back();
                (forward ? m_Back : m_Forward).push_back(Current());
                if (!common)
                    Start(target.Owner, target.Path.front().ID, target.Path.front().File);
                else
                    while (m_Parents.size() + 1 > common)
                        Pop();
                for (size_t i = m_Parents.size(); i < target.Path.size(); ++i)
                {
                    auto& loc   = target.Path[i];
                    m_Time      = loc.Time;
                    m_Scroll    = loc.Scroll;
                    m_RowScroll = loc.Rows;
                    if (i + 1 == target.Path.size())
                        break;
                    if (loc.Section == PresetSection)
                    {
                        Push(PresetSection, target.Path[i + 1].ID);
                        continue;
                    }
                    if (loc.Section >= m_Data.Subsequences.size() ||
                        m_Data.Subsequences[loc.Section].Child != target.Path[i + 1].ID)
                    {
                        Notice("Sequence changed. Open the section again.");
                        break;
                    }
                    Push(loc.Section);
                }
                if (!m_Owner)
                    m_Pinned = true;
            };
            if (common == here.Path.size())
                go();
            else
                Switch(common == 0 || common + 1 < here.Path.size(), go);
            return;
        }
        Notice("No remaining history in this direction. The timeline or player was deleted.");
    }

    void TimelinePanel::FileMoved(const std::filesystem::path& from, const std::filesystem::path& to)
    {
        const auto follow = [&](std::filesystem::path& file) {
            if (const auto moved = Browser::FollowMove(file, from, to))
                file = *moved;
        };
        std::map<std::filesystem::path, AssetDocument> moved;
        for (auto& [key, doc] : m_ToolDocuments)
        {
            auto path = key;
            follow(path);
            moved.emplace(path, std::move(doc));
        }
        m_ToolDocuments = std::move(moved);
        auto previous = m_File;
        follow(m_File);
        if (previous != m_File)
        {
            m_Source.ReadOnly = m_Service && m_Service->IsReadOnly(m_File);
            Notice("Timeline moved to " + m_File.u8string());
        }
        for (auto& file : m_Files)
            follow(file);
        for (auto* stack : {&m_Back, &m_Forward})
            for (auto& visit : *stack)
                for (auto& loc : visit.Path)
                    follow(loc.File);
        for (auto& [owner, file] : m_PendingPlayers)
            follow(file);
        for (auto& parent : m_Parents)
            follow(parent.File);
    }

    Ref<const TimelineAsset> TimelinePanel::ChildAsset(AssetID id, std::string* reason) const
    {
        for (auto& parent : m_Parents)
            if (parent.ID == id)
                return CreateRef<TimelineAsset>(parent.Data);
        for (auto& choice : m_Choices)
            if (choice.ID == id && choice.Type == AssetType::Timeline)
            {
                try
                {
                    auto& cache    = m_ChildPreviews[id];
                    auto  modified = std::filesystem::last_write_time(choice.SourcePath);
                    const bool stale = !cache.Source || cache.File != choice.SourcePath || cache.Modified != modified;
                    if (stale || reason)
                    {
                        std::ifstream stream(choice.SourcePath, std::ios::binary);
                        if (!stream)
                            throw std::runtime_error("Cannot open the source file.");
                        if (stale)
                            cache = {choice.SourcePath,
                                     modified,
                                     CreateRef<TimelineAsset>(DecodeTimelineNode(YAML::Load(stream)))};
                    }
                    return cache.Source;
                }
                catch (const std::exception& error)
                {
                    if (reason)
                        *reason = error.what();
                    return {};
                }
            }
        return {};
    }
    AnimationValidation TimelinePanel::CheckTree() const
    {
        return ValidateTimelineTree(m_Data, m_Asset, [this](AssetID id) { return ChildAsset(id); });
    }
    std::string TimelinePanel::PlaceSections(const SectionDrop&                drop,
                                             const std::vector<AssetID>&       files,
                                             std::vector<TimelineSubsequence>& sections,
                                             bool                              commit)
    {
        if (m_PlayMode && m_PlayMode())
            return "Stop Play to edit the timeline.";
        if (IsReadOnly())
            return "This timeline is read-only.";
        auto&                                  current = m_Data.Subsequences;
        const bool                             join    = drop.Track < current.size();
        uint64_t                               row     = join ? current[drop.Track].Row : 0;
        std::vector<std::pair<double, double>> occupied;
        std::set<uint64_t>                     used;
        for (size_t i = 0; i < current.size(); ++i)
        {
            const auto& s = current[i];
            used.insert(s.Row);
            if (join && (i == drop.Track || (row && s.Row == row)))
                occupied.emplace_back(s.Start, s.End);
        }
        std::sort(occupied.begin(), occupied.end());
        if (!row)
        {
            row = 1;
            while (used.count(row))
                ++row;
        }
        double span = 0;
        for (AssetID id : files)
        {
            if (!id.IsValid())
                return "Cannot read this timeline. Check that it has been imported.";
            if (id == m_Asset)
                return "A timeline cannot contain itself.";
            std::string reason;
            auto        child = ChildAsset(id, &reason);
            if (!child)
            {
                auto file = SourcePath(id).filename().u8string();
                return file.empty() ? "Cannot find the player's timeline." : "Cannot read " + file + ": " + reason;
            }
            const auto& data = child->GetData();
            if (data.PatternPreset)
                return "A pattern preset cannot be added as a sequence.";
            if (data.Length <= 0)
                return "The child timeline has no duration.";
            const double duration = std::max(1.0, std::round(data.Length * m_Data.FrameRate)) / m_Data.FrameRate;
            auto&        s        = sections.emplace_back();
            s.Child               = id;
            s.Row                 = row;
            s.Start               = span;
            span += duration;
            s.End = span;
            if (drop.EntityID)
            {
                auto entity = GetScene()->GetEntityByUUID(drop.EntityID);
                if (!entity || !entity.HasComponent<TimelinePlayerComponent>() ||
                    entity.GetComponent<TimelinePlayerComponent>().Timeline != id)
                    return "The Timeline Player changed. Drag the entity again.";
                s.Entities = entity.GetComponent<TimelinePlayerComponent>().Bindings;
            }
        }
        // Move the whole selection to the first gap that fits it, preserving file order.
        double start = drop.Time;
        for (const auto& interval : occupied)
        {
            if (interval.first >= start + span)
                break;
            start = std::max(start, interval.second);
        }
        for (auto& section : sections)
        {
            section.Start += start;
            section.End += start;
        }
        return InsertSections(sections, drop.Track, commit);
    }

    std::string
    TimelinePanel::InsertSections(const std::vector<TimelineSubsequence>& sections, size_t track, bool commit)
    {
        auto&        current = m_Data.Subsequences;
        const auto   count   = current.size();
        const double length  = m_Data.Length;
        if (commit)
            m_History.Settle(m_Data, false);
        current.insert(current.end(), sections.begin(), sections.end());
        m_Data.Length   = std::max(length, sections.back().End);
        auto validation = CheckTree();
        if (!commit || validation.index())
        {
            current.resize(count);
            m_Data.Length = length;
            return validation.index() ? std::get<AssetError>(validation).Message : std::string();
        }
        if (track < count)
            current[track].Row = sections.front().Row;
        Single({RowKind::Subsequence, current.size() - 1, 0});
        Changed();
        return {};
    }

    bool TimelinePanel::AddSubsequence(AssetID id)
    {
        // The Sequence menu spans the rest of the parent so a short child can repeat.
        TimelineSubsequence section;
        section.Child = id;
        section.Start = m_Time;
        section.End   = m_Data.Length;
        m_Status      = InsertSections({section}, SIZE_MAX, true);
        return m_Status.empty();
    }
    bool TimelinePanel::EnterSubsequence(size_t index)
    {
        if (index >= m_Data.Subsequences.size())
            return false;
        auto check = CheckTree();
        if (auto error = std::get_if<AssetError>(&check))
        {
            m_Status = error->Message;
            return false;
        }
        Remember();
        Push(index);
        return m_Loaded;
    }

    void TimelinePanel::Push(size_t index, AssetID preset)
    {
        StopPreview();
        auto id = index == PresetSection ? preset : m_Data.Subsequences[index].Child;
        m_Parents.push_back({m_Asset,
                             index,
                             std::move(m_Data),
                             m_Time,
                             m_Dirty,
                             m_File,
                             std::move(m_History),
                             m_Scroll,
                             m_RowScroll,
                             std::move(m_Source),
                             m_Selected});
        m_RowScroll = 0;
        m_Asset = id;
        m_Time = m_Scroll = 0;
        Single({});
        m_Loaded          = false;
        Load();
    }

    void TimelinePanel::LeaveSubsequence()
    {
        if (!m_Parents.empty())
            Switch(false, [this] {
                Remember();
                Pop();
            });
    }

    void TimelinePanel::Pop()
    {
        StopPreview();
        auto& parent = m_Parents.back();
        m_Data       = std::move(parent.Data);
        m_File       = parent.File;
        m_Asset      = parent.ID;
        m_Time       = parent.Time;
        m_Dirty      = parent.Dirty;
        m_History    = std::move(parent.History);
        m_Source          = std::move(parent.Original);
        m_Source.ReadOnly = m_Service && m_Service->IsReadOnly(m_File);
        m_Scroll          = parent.Scroll;
        m_RowScroll       = parent.Rows;
        Single(parent.Selected);
        m_Parents.pop_back();
        m_AutoKey = m_KeyGesture = false;
        m_AutoBindings.clear();
        m_Status.clear();
        m_Loaded = m_PlayerDirty = m_AudioDirty = true;
    }
    void TimelinePanel::SelectAnimation(size_t track, size_t item)
    {
        if (track < m_Data.Animations.size() && item < m_Data.Animations[track].Clips.size())
            Single({RowKind::Animation, track, item});
    }
    void TimelinePanel::SelectWarp(size_t key)
    {
        if (key < m_Data.Warp.Keys.size())
            Single({RowKind::Warp, 0, key});
    }
    void TimelinePanel::Load(std::filesystem::path file)
    {
        m_File = file.empty() ? SourcePath(m_Asset) : std::move(file);
        m_CheckedChange.reset();
        m_FileNotice.clear();
        Reload(false);
    }

    void TimelinePanel::Reload(bool refresh)
    {
        Source       source;
        TimelineData data;
        std::string  error;
        if (!m_File.empty())
        {
            try
            {
                source.ReadOnly = m_Service && m_Service->IsReadOnly(m_File);
                source.Modified = std::filesystem::last_write_time(m_File);
                std::ifstream stream(m_File, std::ios::binary);
                if (!stream)
                    throw std::runtime_error("Cannot open the source file.");
                source.Text.assign(std::istreambuf_iterator<char>(stream), {});
                data = DecodeTimelineNode(YAML::Load(source.Text));
            }
            catch (const std::exception& e)
            {
                error = "Cannot read " + m_File.filename().u8string() + ": " + e.what();
                if (refresh)
                {
                    m_FileNotice = error;
                    // Retry a sharing violation even if the writer releases the lock without changing the timestamp.
                    if (!source.Text.empty())
                        m_CheckedChange = source.Modified;
                    return;
                }
            }
        }
        if (refresh)
        {
            StopPreview();
            Single({});
            Notice("Timeline changed outside the editor. Reloaded " + m_File.filename().u8string());
        }
        if (m_DropMenu)
        {
            Notice("Timeline changed. Drag the entity again.");
            m_DropMenu.reset();
        }
        m_Source  = std::move(source);
        m_Data    = std::move(data);
        m_Loaded  = !m_File.empty() && error.empty();
        m_AutoKey = m_KeyGesture = false;
        m_Watched.clear();
        m_AutoBindings.clear();
        m_Dirty = false;
        m_Status = std::move(error);
        StopPreviewAudio();
        m_AudioDirty = true;
        m_AudioError.clear();
        m_Waveforms.clear();
        m_Taps.clear();
        m_History.Reset(m_Data, m_Source.Text);
        if (!m_File.empty())
        {
            auto node = m_ToolDocuments.extract(Canonical(m_File));
            if (node && (node.mapped().Dirty() || (m_Loaded && node.mapped().Disk == m_Source.Text)))
            {
                m_Loaded = true;
                m_Status.clear();
                m_History.Document = std::move(node.mapped());
                m_Data             = DecodeTimelineNode(YAML::Load(m_History.Document.Current));
                m_Dirty            = m_History.Document.Dirty();
                if (m_History.Document.Disk != m_Source.Text)
                {
                    m_Source.Text = m_History.Document.Disk;
                    m_FileNotice  = "Timeline changed on disk. Restore the original or discard edits.";
                }
            }
        }
        if (m_Loaded)
            if (auto check = CheckTree(); check.index())
                m_Status = std::get<AssetError>(check).Message;
        m_PlayerDirty = true;
    }

    bool TimelinePanel::Write(const std::filesystem::path& path, const TimelineData& data, AssetID id, Source& source)
    {
        try
        {
            auto current = FileID(path);
            if (id.IsValid() && current.IsValid() && current != id)
                throw std::runtime_error("A different timeline now uses this path. Open it again.");
            if (m_Service && m_Service->IsReadOnly(path))
                throw std::runtime_error("Plugin content is read-only.");
            CheckBindingNames(data, source.Text);
            auto text = TimelineImporter::SerializeSource(data);
            if (m_Assets)
            {
                const auto registry = m_Assets->GetRegistry();
                const auto inputs   = TimelineImporter::Inputs(data);
                for (const auto& [asset, type] : inputs.ProductsWithDependencies)
                {
                    auto record = registry->Find(asset, m_Assets->GetTarget());
                    if (!record || record->Metadata.Type != type)
                    {
                        std::string name, track;
                        for (const auto& choice : m_Choices)
                            if (choice.ID == asset)
                                name = choice.Name;
                        auto label = [&](const std::string& key) {
                            for (const auto& binding : data.Bindings)
                                if (binding.ID == key)
                                    return binding.Name;
                            return key;
                        };
                        for (const auto& binding : data.Bindings)
                            if (binding.Prefab == asset || binding.Skeleton == asset ||
                                (binding.Particles && binding.Particles->System == asset))
                                track = binding.Name;
                        for (const auto& animation : data.Animations)
                            for (const auto& clip : animation.Clips)
                                if (clip.Clip == asset || clip.RetargetProfile == asset)
                                    track = label(animation.Binding) + " animation " + animation.Slot;
                        for (const auto& audio : data.Audio)
                            for (const auto& clip : audio.Clips)
                                if (clip.Clip == asset)
                                    track = label(audio.Binding) + " audio " + audio.Bus;
                        for (const auto& pattern : data.Patterns)
                            for (const auto& clip : pattern.Clips)
                                if (clip.Preset == asset)
                                    track = "Pattern " + pattern.Path;
                        for (size_t i = 0; i < data.Subsequences.size(); ++i)
                            if (data.Subsequences[i].Child == asset)
                                track = "Sequence " + std::to_string(i + 1);
                        if (track.empty())
                            track = path.stem().u8string();
                        throw std::runtime_error(track + " needs " + (name.empty() ? "missing asset" : name) + " (" +
                                                 asset.ToString() + "). Import it before saving.");
                    }
                    if (type == AssetType::AnimationClip)
                    {
                        auto clip = m_Assets->Load<AnimationClipAsset>(asset);
                        if (auto error = std::get_if<AssetError>(&clip))
                            throw std::runtime_error(error->Message);
                        const auto duration = std::get<Ref<const AnimationClipAsset>>(clip)->GetData().Duration;
                        if (auto error = TimelineImporter::CheckTrim(data, asset, duration))
                            throw std::runtime_error(error->Message);
                    }
                }
            }
            if (auto problem = ValidateTimelineTree(data, id, [this](AssetID child) { return ChildAsset(child); });
                problem.index())
                throw std::runtime_error(std::get<AssetError>(problem).Message);
            const bool create = source.Text.empty() && !std::filesystem::exists(path);
            if (!create)
            {
                std::ifstream input(path, std::ios::binary);
                if (!input || std::string(std::istreambuf_iterator<char>(input), {}) != source.Text)
                    throw std::runtime_error("File changed, moved or deleted outside the editor. Restore the original "
                                             "or discard your edits.");
            }
            auto* history = &m_History;
            for (auto& parent : m_Parents)
                if (parent.File == path)
                    history = &parent.History;
            history->Settle(data, false);
            history->Document.Materialize();
            if (auto error = history->Document.Save(path, text))
                throw std::runtime_error(error->Message);
            source.Text     = std::move(text);
            source.Modified = std::filesystem::last_write_time(path);
            m_Status        = BuildSavedSource(m_Service, path);
            return true;
        }
        catch (const std::exception& error)
        {
            m_Status = "Cannot save " + path.filename().u8string() + ": " + error.what();
            return false;
        }
    }

    bool TimelinePanel::SaveChanges(bool includeParents)
    {
        StopPreview();
        if (m_Dirty && !Write(m_File, m_Data, m_Asset, m_Source))
            return false;
        m_Dirty = false;
        if (includeParents)
            for (auto it = m_Parents.rbegin(); it != m_Parents.rend(); ++it)
                if (it->Dirty)
                {
                    if (!Write(it->File, it->Data, it->ID, it->Original))
                        return false;
                    it->Dirty = false;
                }
        if (includeParents)
            for (auto& [file, doc] : m_ToolDocuments)
                if (doc.Dirty())
                {
                    if (auto error = doc.Save(file, doc.Current))
                    {
                        m_Status = error->Message;
                        return false;
                    }
                    m_Status = BuildSavedSource(m_Service, file);
                }
        return true;
    }

    void TimelinePanel::Save()
    {
        // Direct editors can change Data() without a panel gesture. Compare decoded data so that an
        // untouched legacy source keeps its comments, formatting and modification time.
        if (m_Loaded && !m_Dirty)
        {
            try
            {
                m_Dirty = YAML::Dump(EncodeTimelineNode(m_Data)) !=
                          YAML::Dump(EncodeTimelineNode(DecodeTimelineNode(YAML::Load(m_Source.Text))));
            }
            catch (const std::exception& error)
            {
                m_Status = "Cannot save " + m_File.filename().u8string() + ": " + error.what();
                return;
            }
        }
        SaveChanges(false);
    }

    void TimelinePanel::DiscardChanges()
    {
        StopPreview();
        std::error_code error;
        if (m_Scene == GetScene() && !m_File.empty() && std::filesystem::is_regular_file(m_File, error))
        {
            auto file = m_Parents.empty() ? m_File : m_Parents.front().File;
            auto id   = m_Parents.empty() ? m_Asset : m_Parents.front().ID;
            Start(m_Owner, id, file);
            return;
        }
        m_Parents.clear();
        m_Owner = 0;
        m_Asset = {};
        m_Selection.clear();
        Single({});
        Load();
    }

    void TimelinePanel::CreateAsset()
    {
        Switch(true, [this] {
            auto owner = Component() && !m_Loaded && !Component()->Timeline.IsValid() ?
                             GetScene()->GetEntityByUUID(m_Owner) :
                             Entity {};
            auto name  = owner ? owner.GetComponent<TagComponent>().Tag : "Timeline";
            if (name.empty() || name.find_first_of("/\\:") != std::string::npos)
                name = "Timeline";
            try
            {
                const auto folder = KansFileSystem::GetAssetFolder();
                auto       file   = folder / std::filesystem::u8path(name + ".timeline");
                for (int i = 2; std::filesystem::exists(file); ++i)
                    file = folder / std::filesystem::u8path(name + std::to_string(i) + ".timeline");
                TimelineData data;
                data.Length = 5;
                if (auto error = WriteEditorSource(file, TimelineImporter::SerializeSource(data), false))
                    throw std::runtime_error(error->Message);
                Remember();
                Start(owner ? owner.GetUUID() : UUID(0), {}, file);
                if (owner)
                    m_PendingPlayers[m_Owner] = file;
                else
                    m_Pinned = true;
                m_Status = BuildSavedSource(m_Service, file);
                if (ShowTimeline)
                    ShowTimeline();
            }
            catch (const std::exception& error)
            {
                Notice(error.what());
            }
        });
    }

    void TimelinePanel::Changed()
    {
        m_Taps.clear();
        m_Dirty       = true;
        m_PlayerDirty = true;
        m_AudioDirty  = true;
        m_History.MarkChanged();
    }
} // namespace Kans
