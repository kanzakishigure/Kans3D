#include "TimelinePanel.h"
#include "Kans3D/Renderer/View/Sorting.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "KansEditorCore/Timeline/TimelineTiming.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>
#include <misc/cpp/imgui_stdlib.h>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/AudioClipData.h"
#include "Kans3D/Asset/Runtime/MaterialParameterCollection.h"
#include "Kans3D/Asset/Runtime/ModelData.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Physics/Cloth/ClothPlayback.h"
#include "Kans3D/Physics/Motion/RigidBake.h"
#include "Kans3D/Scene/Components/Components.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Timeline/Import/TimelineImporter.h"
#include "Kans3D/Timeline/TimelineAudioPlayer.h"
#include "Kans3D/Timeline/TimelinePatternPhase.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "Kans3D/Timeline/TimelineProperty.h"
#include "KansEditorCore/Timeline/TimelineScriptFields.h"
#include "../../Debug/CaptureControls.h"
#include "../../UI/Widgets/CurveEditor.h"
#include "Components/ComponentEditors.h"
#include "KansEditorCore/Audio/AudioMixerEditing.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Workspace/EditorProgress.h"
#include "KansEditorCore/Scene/EntityNames.h"
#include "KansEditorCore/Panels/ContentBrowser/BrowserModel.h"
#include "KansEditorCore/UI/SourceBuild.h"
#include "UI/Docking/PanelFocus.h"
#include "TimelineFieldPreview.h"
#include "UI/Fields/AssetChoiceRow.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/PropertyGrid.h"
#include "UI/Widgets/TimelineKeys.h"

namespace Kans
{
    namespace
    {
        constexpr float InspectorWidth = 280.0f, RulerHeight = 24.0f;
        // A preset entered from its clip has a parent but no subsequence binding map.
        constexpr size_t PresetSection   = size_t(-1);
        constexpr float ListWidthLowest = 120.0f;

        // The rows scroll down until the last one sits above two empty rows (the drop zone for new bindings).
        float ClampRowScroll(float scroll, size_t rows, float rowHeight, float visible)
        {
            const float content = float(rows + 2) * rowHeight;
            return std::clamp(scroll, 0.0f, std::max(0.0f, content - visible));
        }

        std::filesystem::path Canonical(const std::filesystem::path& path)
        {
            std::error_code error;
            auto            result = std::filesystem::weakly_canonical(path, error);
            return error ? path : result;
        }

        std::string Seconds(double t)
        {
            char text[32];
            std::snprintf(text, sizeof(text), "%.2f s", t);
            return text;
        }

        using TimelineFields::FieldChoice;
        using TimelineFields::FieldWidth;
        using TimelineKeys::SetKey;

        const std::vector<FieldChoice>& ScriptChoices(EditorAssetImportService* service)
        {
            static std::vector<FieldChoice>        choices;
            static std::filesystem::path           file;
            static std::filesystem::file_time_type written;
            const auto      path = GeneratedScriptFieldsPath(service ? service->GetConfig().RootDirectory :
                                                                  std::filesystem::current_path());
            std::error_code error;
            auto            stamp = std::filesystem::last_write_time(path, error);
            if (file == path && written == stamp)
                return choices;
            choices.clear();
            file    = path;
            written = stamp;
            if (error)
                return choices;
            try
            {
                choices = TimelineFields::Choices(file);
            }
            catch (const std::exception& failure)
            {
                choices.clear();
                if (Log::GetCoreLogger())
                    CORE_WARN("Cannot read script fields in {}: {}", file.u8string(), failure.what());
            }
            return choices;
        }

        TimelineFields::FieldTarget
        FindField(Entity entity, const TimelinePropertyTrack& track, EditorAssetImportService* service)
        {
            return TimelineFields::FindField(entity, track, ScriptChoices(service));
        }

        std::string PreviewValue(const TimelinePropertyTrack& track, glm::vec4 value)
        {
            std::ostringstream label;
            label << "Preview ";
            if (track.FieldType == "bool")
                label << (value.x ? "True" : "False");
            else if (track.FieldType == "int")
                label << int(value.x);
            else
                for (int i = 0; i < FieldWidth(track.FieldType); ++i)
                    label << (i ? ", " : "") << value[i];
            return label.str();
        }
        void SortKeys(TimelineCurve& curve)
        {
            std::stable_sort(
                curve.Keys.begin(), curve.Keys.end(), [](const auto& a, const auto& b) { return a.Time < b.Time; });
        }

        // Key times of a transform track (its three curves keyed together or apart).
        std::vector<double> KeyTimes(const TimelineTransformTrack& track)
        {
            std::vector<double> times;
            for (const auto* curve : {&track.Position, &track.Rotation, &track.Scale})
                for (const auto& key : curve->Keys)
                    times.push_back(key.Time);
            std::sort(times.begin(), times.end());
            times.erase(std::unique(times.begin(), times.end(), [](double a, double b) { return b - a < 1e-6; }),
                        times.end());
            return times;
        }

        TimelineKey* KeyAt(TimelineCurve& curve, double time)
        {
            auto it = std::lower_bound(
                curve.Keys.begin(), curve.Keys.end(), time - 1e-6, [](auto& k, double t) { return k.Time < t; });
            return it != curve.Keys.end() && std::abs(it->Time - time) < 1e-6 ? &*it : nullptr;
        }

        ImU32 Color(const ImVec4& color, float alpha = 1.0f)
        {
            return ImGui::GetColorU32(ImVec4(color.x, color.y, color.z, color.w * alpha));
        }

        constexpr const char* ReadOnlyReason =
            "Stop Play to edit, key or preview. For read-only content, open an editable copy.";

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

        // A tooltip on the last item (also when disabled) explaining why it is locked.
        void DisabledTooltip(const char* reason)
        {
            if (reason && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", reason);
        }

        void LockedTooltip(bool locked) { DisabledTooltip(locked ? ReadOnlyReason : nullptr); }
    } // namespace

    TimelinePanel::TimelinePanel(HierarchyPanel& hierarchy) : m_Hierarchy(hierarchy) {}
    TimelinePanel::~TimelinePanel() { StopPreviewAudio(); }

    void TimelinePanel::SetAudioEngine(AudioEngine* engine)
    {
        if (engine == m_Engine)
            return;
        StopPreviewAudio();
        m_Engine = engine;
    }

    void TimelinePanel::StopPreviewAudio()
    {
        m_ChildAudio.clear();
        m_Audio.reset(); // Stops and releases its voices.
        m_AudioPlaying = false;
        m_AudioSeek    = false;
    }

    TimelineAudioStats TimelinePanel::GetPreviewAudioStats() const
    {
        auto stats = m_Audio ? m_Audio->GetStats() : TimelineAudioStats {};
        for (const auto& [path, child] : m_ChildAudio)
            if (child.Player)
                stats = TimelineAudioEditing::CombineStats(stats, child.Player->GetStats());
        return stats;
    }

    bool TimelinePanel::Undo()
    {
        if (IsReadOnly() || !m_History.Undo(m_Data))
            return false;
        SyncAutoBindings();
        m_Taps.clear();
        Single({});
        m_Drag        = DragKind::None;
        m_Dirty       = m_History.Document.Dirty();
        m_PlayerDirty = m_NeedsEvaluate = m_AudioDirty = true;
        m_AudioError.clear();
        return true;
    }

    bool TimelinePanel::Redo()
    {
        if (IsReadOnly() || !m_History.Redo(m_Data))
            return false;
        SyncAutoBindings();
        m_Taps.clear();
        Single({});
        m_Drag        = DragKind::None;
        m_Dirty       = m_History.Document.Dirty();
        m_PlayerDirty = m_NeedsEvaluate = m_AudioDirty = true;
        m_AudioError.clear();
        return true;
    }

    size_t TimelinePanel::AddAudioTrack(const std::string& binding)
    {
        const size_t track = TimelineAudioEditing::AddTrack(m_Data, binding);
        Single({RowKind::Audio, track, SIZE_MAX, 0});
        Changed();
        return track;
    }

    std::optional<std::string> TimelinePanel::AddAudioClip(size_t track, AssetID clip, double start)
    {
        auto added = TimelineAudioEditing::AddClip(m_Data, track, clip, std::max(0.0, start), AudioSourceSeconds(clip));
        if (auto* error = std::get_if<std::string>(&added))
        {
            m_AudioError = *error;
            m_Status     = "Not added: " + *error;
            return *error;
        }
        Single({RowKind::Audio, track, std::get<size_t>(added), start});
        m_AudioError.clear();
        Changed();
        return std::nullopt;
    }

    void TimelinePanel::SelectAudioClip(size_t track, size_t clip)
    {
        if (track < m_Data.Audio.size())
            Single({RowKind::Audio, track, clip < m_Data.Audio[track].Clips.size() ? clip : SIZE_MAX, 0});
    }

    void TimelinePanel::SetPlaying(bool playing)
    {
        m_Playing = playing;
        if (!playing)
            return;
        if (m_Time >= m_Data.Length)
            SetPlayhead(0);
        if (Component())
            SetPreview(true);
    }

    const AudioClipData* TimelinePanel::AudioClipInfo(AssetID clip)
    {
        if (!clip.IsValid())
            return nullptr;
        if (const auto found = AudioClips.find(clip); found != AudioClips.end() && found->second)
            return &found->second->GetData();
        if (m_Service)
            if (const auto registry = m_Service->GetRuntimeAssetRegistry())
                if (const auto* summary =
                        m_AudioSummaries.Find(registry, m_Service->GetProductDirectory(), clip.GetSourceID()))
                    return &summary->Data;
        return nullptr;
    }

    double TimelinePanel::AudioSourceSeconds(AssetID clip)
    {
        const auto* info = AudioClipInfo(clip);
        return info && info->Info.SampleRate ? double(info->Info.LengthFrames) / info->Info.SampleRate : 0.0;
    }

    const std::vector<uint8_t>&
    TimelinePanel::WaveformColumns(const TimelineAudioClip& clip, double from, double to, size_t columns)
    {
        static const std::vector<uint8_t> none;
        const auto*                       info = AudioClipInfo(clip.Clip);
        if (!info || info->Waveform.empty() || !info->Info.SampleRate)
            return none;
        const WaveformKey key {clip.Clip, from, to, columns};
        if (const auto found = m_Waveforms.find(key); found != m_Waveforms.end())
            return found->second;
        if (m_Waveforms.size() > 512)
            m_Waveforms.clear();
        const double seconds    = double(info->Info.LengthFrames) / info->Info.SampleRate;
        return m_Waveforms[key] = TimelineAudioEditing::EnvelopeColumns(info->Waveform, seconds, from, to, columns);
    }

    // A clip is laid out by its length, which a file that was never imported does not tell: choosing one
    // imports it with the menu left open, then it can be added.
    static bool MenuChoice(const EditorAssetChoice& choice)
    {
        if (choice.Imported)
            return ImGui::MenuItem(choice.Name.c_str());
        AssetChoiceRow(choice, false, ImGuiSelectableFlags_DontClosePopups);
        return false;
    }

    static bool DraggingTimeline()
    {
        auto* payload = ImGui::GetDragDropPayload();
        return payload && payload->IsDataType("asset_payload") &&
               std::filesystem::u8path(std::string(static_cast<const char*>(payload->Data), payload->DataSize))
                       .extension() == ".timeline";
    }

    AssetID TimelinePanel::AudioChoice(const ImGuiPayload& payload)
    {
        const auto file =
            Canonical(std::filesystem::u8path(std::string(static_cast<const char*>(payload.Data), payload.DataSize)));
        for (const auto& choice : m_Choices)
            if (choice.Type == AssetType::AudioClip && Canonical(choice.SourcePath) == file)
            {
                if (choice.Imported)
                    return choice.ID;
                AssetChoiceImport::Get().Use(choice);
                m_Status = "Importing " + choice.Name + "; drop it again when it is imported";
                return {};
            }
        return {};
    }

    void TimelinePanel::UpdatePreviewAudio()
    {
        TimelinePlayerComponent defaults;
        auto*                   c = Component();
        if (!c)
            c = &defaults;
        const bool wanted = (m_Previewing || (!m_Owner && m_Loaded && (m_Playing || m_Audio))) && m_Engine &&
                            m_Engine->IsInitialized() && (!m_Data.Audio.empty() || !m_Data.Subsequences.empty()) &&
                            !IsReadOnly() && !(m_PlayMode && m_PlayMode());
        if (!wanted)
        {
            StopPreviewAudio();
            return;
        }
        // An edit plays from the playhead with the edited timeline.
        if (m_AudioDirty)
        {
            m_ChildAudio.clear();
            m_Audio.reset();
            m_AudioPlaying = false;
            m_AudioDirty   = false;
        }
        if (!m_Playing)
        {
            m_ChildAudio.clear();
            // Paused: silent, and scrubbing stays silent (the player's Scrub).
            if (m_Audio && m_AudioPlaying)
                m_Audio->Pause();
            m_AudioPlaying = false;
            if (m_Audio && m_AudioSeek)
                m_Audio->Scrub(TimelineMap(m_Data.Warp, m_Time));
            m_AudioSeek = false;
            return;
        }
        // Bound tracks play as 2D here: edit mode has no listener on the scene's camera.
        auto makePlayer = [this](TimelineData heard) {
            for (auto& track : heard.Audio)
                track.Binding.clear();
            return std::make_unique<TimelineAudioPlayer>(
                *m_Engine, CreateRef<TimelineAsset>(std::move(heard)), [this](AssetID id) -> Ref<const AudioClipAsset> {
                    if (const auto found = AudioClips.find(id); found != AudioClips.end())
                        return found->second;
                    if (m_Assets)
                        if (auto clip = m_Assets->Request<AudioClipAsset>(id); clip.IsReady())
                            return clip.Asset;
                    return {};
                });
        };
        if (!m_Audio)
            m_Audio = makePlayer(m_Data);
        const auto master =
            c->ClockSource == TimelineClockSource::Audio ? std::optional<size_t>(c->AudioClockTrack) : std::nullopt;
        double slope;
        double mapped = TimelineMap(m_Data.Warp, m_Time, &slope);
        if (slope <= 0)
        {
            StopPreviewAudio();
            return;
        }
        if (m_Player && !m_Data.Subsequences.empty())
        {
            std::vector<size_t>           path;
            std::set<std::vector<size_t>> active;
            auto visit = [&](auto&& self, const TimelineData& data, double time, double speed, bool restart) -> void {
                for (size_t i = 0; i < data.Subsequences.size(); ++i)
                {
                    const auto& section = data.Subsequences[i];
                    auto        it      = m_Player->Timelines.find(section.Child);
                    if (it == m_Player->Timelines.end() || !it->second || time >= section.End || path.size() >= 8)
                        continue;
                    auto& child = it->second->GetData();
                    auto  local = section.Local(time, child.Length);
                    if (!local ||
                        (section.Loops &&
                         section.Elapsed(time) >=
                             section.Loops * ((section.TrimOut ? section.TrimOut : child.Length) - section.TrimIn)))
                        continue;
                    double factor, childSlope;
                    TimelineMap(section.Warp, time - section.Start, &factor);
                    auto cursor = TimelineMap(child.Warp, *local, &childSlope);
                    auto rate   = speed * factor * childSlope * section.Rate;
                    if (rate <= 0)
                        continue;
                    path.push_back(i);
                    active.insert(path);
                    auto& state = m_ChildAudio[path];
                    bool  seek  = restart || cursor < state.Cursor;
                    if (!child.Audio.empty())
                    {
                        if (!state.Player)
                        {
                            state.Player = makePlayer(child);
                            seek         = true;
                        }
                        if (seek)
                            state.Player->Play(cursor, rate);
                        else
                            state.Player->Update(cursor, rate);
                    }
                    state.Cursor = cursor;
                    self(self, child, cursor, rate, seek);
                    path.pop_back();
                }
            };
            visit(visit, m_Data, mapped, c->Speed * slope, !m_AudioPlaying || m_AudioSeek);
            for (auto it = m_ChildAudio.begin(); it != m_ChildAudio.end();)
                if (!active.count(it->first))
                    it = m_ChildAudio.erase(it);
                else
                    ++it;
        }
        if (!m_AudioPlaying || m_AudioSeek)
            m_Audio->Play(mapped, c->Speed * slope, c->AudioOffset, master);
        else
            m_Audio->Update(mapped, c->Speed * slope, c->AudioOffset, master);
        m_AudioPlaying = true;
        m_AudioSeek    = false;
    }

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

    void TimelinePanel::SetPlayhead(double time)
    {
        const double clamped = std::clamp(time, 0.0, m_Data.Length);
        if (clamped != m_Time)
            m_NeedsEvaluate = m_AudioSeek = true;
        m_VideoScrub = true;
        m_Time = clamped;
    }

    void TimelinePanel::SetPreview(bool preview)
    {
        if ((preview && !Component()) || preview == m_Previewing)
            return;
        if (!preview)
        {
            StopPreview();
            return;
        }
        m_Previewing    = true;
        m_PlayerDirty   = true;
        m_NeedsEvaluate = true;
        m_Bases.clear();
        if (auto* c = Component())
            for (const auto& [binding, id] : c->Bindings)
                if (Entity e = GetScene()->GetEntityByUUID(id))
                    m_Bases[id] = e.GetComponent<TransformComponent>();
        for (auto& b : m_Data.Bindings)
            if (auto e = BoundEntity(b.ID))
                m_Bases[e.GetUUID()] = e.GetComponent<TransformComponent>();
        UpdatePreview();
    }

    void TimelinePanel::StopPreview()
    {
        CaptureEdits();
        m_Watched.clear();
        StopPreviewAudio();
        m_Playing = false;
        if (m_Player)
            m_Player->RestoreBoundState();
        m_Player.reset();
        m_Bases.clear();
        m_VideoScrub = false;
        m_Previewing = false;
        if (m_ViewingCamera && m_ViewThrough)
            m_ViewThrough(false);
        m_ViewingCamera = false;
    }

    void TimelinePanel::DiscardPreview()
    {
        m_Watched.clear();
        m_AutoKey = m_KeyGesture = false;
        StopPreviewAudio();
        m_Playing = false;
        m_Player.reset();
        m_Bases.clear();
        m_VideoScrub = false;
        m_Previewing = false;
        if (m_ViewingCamera && m_ViewThrough)
            m_ViewThrough(false);
        m_ViewingCamera = false;
    }

    double TimelinePanel::DisplayTime() const
    {
        return m_Follow.GetMode() == TimelineFollow::Mode::Following ? m_Follow.Time() : m_Time;
    }

    void TimelinePanel::StopPreviewIfHidden(bool sceneActive)
    {
        if (!sceneActive && m_LastDrawnFrame < ImGui::GetFrameCount())
            StopPreviewAudio();
        else if ((m_Previewing || m_VideoScrub || m_Playing) && m_LastDrawnFrame < ImGui::GetFrameCount() - 1)
            StopPreview();
    }

    void TimelinePanel::UpdatePreview()
    {
        if (!m_Previewing || !Component() || !m_Loaded)
            return;
        if (m_NeedsEvaluate && !m_PlayerDirty && !m_Watched.empty())
            CaptureEdits(ImGui::GetCurrentContext() && ImGui::GetCurrentContext()->WithinFrameScope && ImGui::IsAnyMouseDown());
        if (!m_Player || m_PlayerDirty)
        {
            if (m_Player)
                m_Player->RestoreBoundState();
            auto preview = CreateRef<TimelineAsset>(m_Data);
            auto source  = preview;
            if (!m_Parents.empty())
            {
                TimelineData wrapper;
                wrapper.Length = m_Data.Length;
                TimelineSubsequence section;
                section.Child = m_Asset;
                section.End   = m_Data.Length;
                section.Hold  = true;
                for (auto& b : m_Data.Bindings)
                    if (auto entity = BoundEntity(b.ID))
                        section.Entities[b.ID] = entity.GetUUID();
                wrapper.Subsequences.push_back(section);
                source = CreateRef<TimelineAsset>(std::move(wrapper));
            }
            m_Player = std::make_unique<TimelinePlayer>(*GetScene(), m_Owner, source);
            auto fields            = std::make_shared<TimelineFieldPreview>();
            fields->World          = GetScene();
            m_Player->PreviewField = [this, fields](UUID id, const TimelinePropertyTrack& track, glm::vec4 value) {
                TimelineFieldPreview::Current = fields;
                auto target                   = FindField(GetScene()->GetEntityByUUID(id), track, m_Service);
                if (target.Slot)
                    fields->Values[{id, target.Slot}][target.Name] = PreviewValue(track, value);
            };
            if (!m_Parents.empty())
                m_Player->Timelines[m_Asset] = preview;
            auto check = ValidateTimelineTree(m_Data, m_Asset, [&](AssetID id) {
                auto& child = m_Player->Timelines[id];
                if (!child)
                    child = ChildAsset(id);
                return child;
            });
            if (auto error = std::get_if<AssetError>(&check))
            {
                m_Status = m_PreviewError = error->Message;
                m_Player.reset();
                return;
            }
            for (auto& track : m_Data.Patterns)
                for (auto& clip : track.Clips)
                    if (clip.Preset.IsValid())
                        m_Player->Timelines[clip.Preset] = ChildAsset(clip.Preset);
            m_PlayerDirty   = false;
            m_NeedsEvaluate = true;
        }
        if (m_NeedsEvaluate)
        {
            if (auto preview = TimelineFieldPreview::Current.lock(); preview && preview->World == GetScene())
                preview->Values.clear();
            bool ok         = m_Player->Evaluate(m_Time);
            WatchPreview();
            m_NeedsEvaluate = m_Player->WaitingForAssets();
            if (!ok)
                m_Status = m_PreviewError = m_Player->Error() ? m_Player->Error()->Message : "Preview failed.";
            else
            {
                if (m_Status == m_PreviewError)
                    m_Status.clear();
                m_PreviewError.clear();
            }
        }
    }

    static std::optional<size_t> SpaceIndex(Entity e, UUID id)
    {
        if (e && e.HasComponent<MultiParentConstraintComponent>())
        {
            const auto& c = e.GetComponent<MultiParentConstraintComponent>();
            const auto index = c.FindSource(id);
            if (index < c.Sources.size())
                return index;
        }
        return std::nullopt;
    }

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
    void TimelinePanel::RecordSpace(size_t track, double time, uint32_t source)
    {
        if (IsReadOnly() || track >= m_Data.Spaces.size() || !(time >= 0 && time <= m_Data.Length))
            return;
        auto e = BoundEntity(m_Data.Spaces[track].Binding);
        if (!e)
            return;
        if (m_Player)
            m_Player->RestoreBoundState();
        m_Player.reset();
        m_PlayerDirty = true;
        auto  sample  = m_Data;
        auto& keys    = sample.Spaces[track].Keys;
        keys.erase(std::remove_if(keys.begin(), keys.end(), [&](auto& k) { return k.Time >= time; }), keys.end());
        TimelinePlayer player(*GetScene(), m_Owner, CreateRef<TimelineAsset>(sample));
        if (!player.Evaluate(time) || !GetScene()->SetParentOffset(e, source))
        {
            player.RestoreBoundState();
            m_Status = "Cannot resolve space at this time.";
            return;
        }
        auto v = e.GetComponent<MultiParentConstraintComponent>().Sources[source];
        player.RestoreBoundState();
        auto& dest = m_Data.Spaces[track].Keys;
        auto  it   = std::lower_bound(dest.begin(), dest.end(), time, [](auto& k, double t) { return k.Time < t; });
        if (it == dest.end() || it->Time != time)
            it = dest.insert(it, SpaceSwitchKey {time});
        *it        = {time, v.ID, v.Offset, v.Rotation, it->Transition};
        Single({RowKind::Space, track, size_t(it - dest.begin()), time});
        Changed();
    }
    static bool IsCameraPostProperty(std::string_view path)
    {
        return path == "Camera.Aperture" || path == "Camera.Exposure" ||
               (path.rfind("Camera.", 0) == 0 && path.find('.', 7) != std::string_view::npos);
    }

    void TimelinePanel::SetAutoKey(bool enabled, bool addTracks)
    {
        CaptureEdits();
        m_AutoKey   = enabled && Component();
        m_AddTracks = addTracks;
        if (m_AutoKey && !m_Previewing)
        {
            SetPreview(true);
            return;
        }
        WatchPreview();
    }

    void TimelinePanel::WatchPreview()
    {
        m_Watched.clear();
        if (!m_AutoKey || !m_Previewing || IsReadOnly() || !Component())
            return;
        auto scene = GetScene();
        auto watch = [&](Entity e) {
            auto& sample = m_Watched[e.GetUUID()];
            sample.Pose  = e.GetComponent<TransformComponent>();
            if (e.HasComponent<SpriteRendererComponent>())
                sample.Sprite = e.GetComponent<SpriteRendererComponent>().Sprite;
            if (e.HasComponent<CameraComponent>())
                sample.Output = e.GetComponent<CameraComponent>().Output;
            if (e.HasComponent<CameraComponent>())
                sample.Post = e.GetComponent<CameraComponent>().SceneCamera.GetPostProcessOverride();
            auto remember = [&](const std::string& path) {
                glm::vec4 value {};
                if (TimelineProperty(*scene, e, path, value, false) &&
                    std::none_of(sample.Properties.begin(), sample.Properties.end(), [&](const auto& property) {
                        return property.first == path;
                    }))
                    sample.Properties.emplace_back(path, value);
            };
            for (auto& track : m_Data.Properties)
                if (!track.Binding.empty() && BoundEntity(track.Binding) == e)
                    remember(track.Path);
            for (auto& path : TimelinePropertyPaths())
                remember(path);
            for (auto& path : EntityRecordPaths(e))
                remember(path);
        };
        for (auto& b : m_Data.Bindings)
            if (auto e = BoundEntity(b.ID))
                watch(e);
        for (auto e : m_Hierarchy.GetSelection())
            if (!m_Watched.count(e.GetUUID()))
                watch(e);
    }

    void TimelinePanel::SyncAutoBindings()
    {
        if (!Component())
            return;
        for (auto& [id, target] : m_AutoBindings)
        {
            bool present =
                std::any_of(m_Data.Bindings.begin(), m_Data.Bindings.end(), [id = id](const auto& b) {
                    return b.ID == id;
                });
            auto& map = m_Parents.empty() ? Component()->Bindings :
                                            m_Parents.back().Data.Subsequences.at(m_Parents.back().Section).Entities;
            if (present)
                map[id] = target;
            else
                map.erase(id);
            if (!m_Parents.empty())
                m_Parents.back().Dirty = true;
        }
    }

    void TimelinePanel::CaptureEdits(bool dragging)
    {
        if (!m_AutoKey || !m_Previewing || IsReadOnly() || GetScene() != m_Scene || !Component())
            return;
        bool changed = false;
        for (auto& [uuid, sample] : m_Watched)
        {
            Entity e = GetScene()->GetEntityByUUID(uuid);
            if (!e)
                continue;
            std::string binding;
            for (auto& b : m_Data.Bindings)
                if (BoundEntity(b.ID) == e)
                {
                    binding = b.ID;
                    break;
                }
            auto ensureBinding = [&, uuid = uuid] {
                if (!binding.empty())
                    return;
                binding = "Actor" + std::to_string(uint64_t(uuid));
                while (Component()->Bindings.count(binding) ||
                       std::any_of(m_Data.Bindings.begin(), m_Data.Bindings.end(), [&](const auto& b) {
                           return b.ID == binding || b.Name == binding;
                       }))
                    binding += "_";
                auto name = EntityLabel(e);
                if (std::any_of(m_Data.Bindings.begin(), m_Data.Bindings.end(), [&](const auto& b) {
                        return b.ID == name || b.Name == name;
                    }))
                    name = binding;
                m_Data.Bindings.push_back({binding, name});
                m_AutoBindings[binding] = uuid;
                SyncAutoBindings();
            };
            auto findTrack = [&](std::string_view path) {
                return std::find_if(m_Data.Properties.begin(), m_Data.Properties.end(), [&](const auto& t) {
                    return !binding.empty() && t.Binding == binding && t.Path == path;
                });
            };
            const auto now  = e.GetComponent<TransformComponent>();
            unsigned   mask = (now.Position != sample.Pose.Position ? 1 : 0) |
                            (now.Rotation != sample.Pose.Rotation ? 2 : 0) | (now.Scale != sample.Pose.Scale ? 4 : 0);
            unsigned keyed = 0;
            auto* camera = e.HasComponent<CameraComponent>() ? &e.GetComponent<CameraComponent>().SceneCamera : nullptr;
            bool  restorePost = false;
            for (auto& [path, original] : sample.Properties)
            {
                glm::vec4 value {};
                bool      sprite = path == "Sprite.Sprite";
                if (!TimelineProperty(*GetScene(), e, path, value, false) ||
                    (path == "Camera.Output" ? sample.Output == e.GetComponent<CameraComponent>().Output :
                     sprite                  ? sample.Sprite == e.GetComponent<SpriteRendererComponent>().Sprite :
                                               value == original))
                    continue;
                auto           track   = findTrack(path);
                const unsigned channel = path == "Transform.Position" ? 1 :
                                         path == "Transform.Rotation" ? 2 :
                                         path == "Transform.Scale"    ? 4 :
                                                                        0;
                if (channel && track == m_Data.Properties.end())
                    continue; // New transform channels belong on the pose track.
                const bool post = camera && IsCameraPostProperty(path);
                if (post)
                {
                    if (!camera->GetPostProcessOverride())
                    {
                        original = value;
                        continue;
                    }
                    // The legacy multiplier and manual EV describe the same exposure.
                    // Prefer an authored multiplier curve, otherwise use the independent fields.
                    if (path == "Camera.Exposure")
                    {
                        if (track == m_Data.Properties.end())
                            continue;
                        const auto& exposure = camera->GetPostProcessOverride()->Exposure;
                        const auto& base =
                            sample.Post ? sample.Post->Exposure : GetScene()->GetPostProcessSettings().Exposure;
                        if ((exposure.ManualEV100 != base.ManualEV100 &&
                             findTrack("Camera.Exposure.ManualEV100") != m_Data.Properties.end()) ||
                            (exposure.Compensation != base.Compensation &&
                             findTrack("Camera.Exposure.Compensation") != m_Data.Properties.end()) ||
                            exposure.Camera.Aperture != base.Camera.Aperture)
                            continue;
                    }
                    if (path.rfind("Camera.Exposure.", 0) == 0 && track == m_Data.Properties.end() &&
                        findTrack("Camera.Exposure") != m_Data.Properties.end())
                        continue;
                }
                if (track == m_Data.Properties.end() && m_AddTracks)
                {
                    ensureBinding();
                    m_Data.Properties.push_back({binding, path});
                    track = std::prev(m_Data.Properties.end());
                }
                if (track == m_Data.Properties.end())
                {
                    m_Status = "No track for " + path + ". Edit was not keyed.";
                    original = value;
                    continue;
                }
                SetKey(track->Curve, Snap(m_Time), value, true);
                if (path == "Camera.Output")
                {
                    auto& current = e.GetComponent<CameraComponent>().Output;
                    if (auto* key = KeyAt(track->Curve, Snap(m_Time)))
                    {
                        key->Sprite        = current;
                        key->Interpolation = TimelineInterpolation::Constant;
                        current            = sample.Output;
                    }
                }
                else if (sprite)
                {
                    auto& current = e.GetComponent<SpriteRendererComponent>().Sprite;
                    if (auto* key = KeyAt(track->Curve, Snap(m_Time)))
                    {
                        key->Sprite        = current;
                        key->Interpolation = TimelineInterpolation::Constant;
                        current            = sample.Sprite;
                    }
                }
                Changed();
                changed = true;
                if (post)
                    restorePost = true;
                else if (channel)
                    keyed |= channel;
                else if (!sprite && !TimelineProperty(*GetScene(), e, path, original, true))
                    m_Status = "Cannot restore " + path;
            }
            if (restorePost)
                camera->SetPostProcessOverride(sample.Post);
            mask &= ~keyed;
            if (mask)
            {
                if (m_AddTracks || std::any_of(m_Data.Transforms.begin(), m_Data.Transforms.end(), [&](const auto& t) {
                        return !binding.empty() && t.Binding == binding;
                    }))
                {
                    ensureBinding();
                    if (KeyTransform(e, mask, binding))
                    {
                        keyed |= mask;
                        changed = true;
                    }
                }
                else
                    m_Status = "No transform track. Edit was not keyed.";
            }
            if (keyed)
                e.PatchComponent<TransformComponent>([keyed, &sample = sample](auto& pose) {
                    if (keyed & 1)
                        pose.Position = sample.Pose.Position;
                    if (keyed & 2)
                        pose.Rotation = sample.Pose.Rotation;
                    if (keyed & 4)
                        pose.Scale = sample.Pose.Scale;
                });
            sample.Pose = e.GetComponent<TransformComponent>();
        }
        if (changed || m_KeyGesture)
        {
            m_KeyGesture = dragging;
            m_History.Settle(m_Data, dragging);
        }
        if (changed && !m_NeedsEvaluate)
            UpdatePreview();
        else if (!changed && !m_PlayerDirty)
            for (auto e : m_Hierarchy.GetSelection())
                if (!m_Watched.count(e.GetUUID()))
                {
                    WatchPreview();
                    break;
                }
    }

    bool TimelinePanel::KeyTransform(Entity entity, unsigned channels, std::string binding)
    {
        auto* c = Component();
        if (!c || !entity)
            return false;
        const bool automatic = !binding.empty();
        if (!automatic)
            for (const auto& b : m_Data.Bindings)
                if (BoundEntity(b.ID) == entity)
                    binding = b.ID;
        if (binding.empty())
            return false;
        auto track = std::find_if(
            m_Data.Transforms.begin(), m_Data.Transforms.end(), [&](const auto& t) { return t.Binding == binding; });
        if (track == m_Data.Transforms.end())
        {
            // Keyed from the editor: absolute values, so a key shows exactly what was posed.
            m_Data.Transforms.push_back({binding, false});
            track = std::prev(m_Data.Transforms.end());
        }
        const auto& now                        = entity.GetComponent<TransformComponent>();
        const auto& base                       = m_Bases.count(entity.GetUUID()) ? m_Bases.at(entity.GetUUID()) : now;
        const auto [position, rotation, scale] = TimelineTransformValues(now, track->Relative ? &base : nullptr);
        const double t = Snap(m_Time);
        if (channels & 1)
            SetKey(track->Position, t, glm::vec4(position, 0), automatic);
        if (channels & 2)
            SetKey(track->Rotation, t, glm::vec4(rotation, 0), automatic);
        if (channels & 4)
            SetKey(track->Scale, t, glm::vec4(scale, 0), automatic);
        if (!automatic)
            Single({RowKind::Transform, size_t(track - m_Data.Transforms.begin()), 0, t});
        Changed();
        return true;
    }

    std::vector<TimelinePanel::Row> TimelinePanel::Rows() const
    {
        std::vector<Row> rows;
        for (size_t i = 0; i < m_Data.Patterns.size(); ++i)
            rows.push_back({RowKind::Pattern, i, {}});
        for (size_t b = 0; b < m_Data.Bindings.size(); ++b)
        {
            const auto& id = m_Data.Bindings[b].ID;
            rows.push_back({RowKind::Binding, b, id});
            for (size_t i = 0; i < m_Data.Transforms.size(); ++i)
                if (m_Data.Transforms[i].Binding == id)
                    rows.push_back({RowKind::Transform, i, id});
            for (size_t i = 0; i < m_Data.Animations.size(); ++i)
                if (m_Data.Animations[i].Binding == id)
                    rows.push_back({RowKind::Animation, i, id});
            for (size_t i = 0; i < m_Data.Spaces.size(); ++i)
                if (m_Data.Spaces[i].Binding == id)
                    rows.push_back({RowKind::Space, i, id});
            for (size_t i = 0; i < m_Data.Activations.size(); ++i)
                if (m_Data.Activations[i].Binding == id)
                    rows.push_back({RowKind::Activation, i, id});
            for (size_t i = 0; i < m_Data.Particles.size(); ++i)
                if (m_Data.Particles[i].Binding == id)
                    rows.push_back({RowKind::Particle, i, id});
            for (size_t i = 0; i < m_Data.Properties.size(); ++i)
                if (m_Data.Properties[i].Binding == id)
                    rows.push_back({RowKind::Property, i, id});
            for (size_t i = 0; i < m_Data.Audio.size(); ++i)
                if (m_Data.Audio[i].Binding == id)
                    rows.push_back({RowKind::Audio, i, id});
        }
        for (size_t i = 0; i < m_Data.Properties.size(); ++i)
            if (m_Data.Properties[i].Binding.empty())
                rows.push_back({RowKind::Property, i, {}});
        // Audio tracks bound to an entity sit under it; 2D ones after the bindings.
        for (size_t i = 0; i < m_Data.Audio.size(); ++i)
            if (m_Data.Audio[i].Binding.empty() ||
                std::none_of(m_Data.Bindings.begin(), m_Data.Bindings.end(), [&](const auto& b) {
                    return b.ID == m_Data.Audio[i].Binding;
                }))
                rows.push_back({RowKind::Audio, i, {}});
        if (m_Data.Fade)
            rows.push_back({RowKind::Fade, 0, {}});
        if (!m_Data.Warp.Keys.empty())
            rows.push_back({RowKind::Warp, 0, {}});
        std::set<uint64_t> sequenceRows;
        for (size_t i = 0; i < m_Data.Subsequences.size(); ++i)
            if (auto row = m_Data.Subsequences[i].Row; !row || sequenceRows.insert(row).second)
                rows.push_back({RowKind::Subsequence, i, {}});
        rows.push_back({RowKind::Events, 0, {}});
        rows.push_back({RowKind::Cuts, 0, {}});
        return rows;
    }

    namespace
    {
        using TimelineTiming::ItemEnd;
        using TimelineTiming::ItemTime;
        using TimelineTiming::Retime;
        bool SameItem(TimelinePanel::Selection a, TimelinePanel::Selection b)
        {
            return a.Kind == b.Kind && a.Track == b.Track &&
                   (a.Kind == TimelinePanel::RowKind::Transform ? std::abs(a.Time - b.Time) < 1e-6 : a.Item == b.Item);
        }
    } // namespace

    void TimelinePanel::Single(Selection s)
    {
        m_Items.clear();
        m_Index.clear();
        m_Tracks.clear();
        m_Selected = s;
        m_PatternKey = 0;
    }
    bool TimelinePanel::Selected(Selection s) const { return SameItem(s, m_Selected) || m_Index.count(s); }
    void TimelinePanel::Toggle(Selection s, bool toggle)
    {
        if (m_Items.empty() && m_Selected.Valid() && m_Selected.Item != SIZE_MAX && m_Selected.Kind != RowKind::Warp &&
            m_Selected.Kind != RowKind::Subsequence)
        {
            m_Index.insert(m_Selected);
            m_Items.push_back(m_Selected);
        }
        if (m_Index.insert(s).second)
            m_Items.push_back(s);
        else if (toggle)
        {
            m_Index.erase(s);
            m_Items.assign(m_Index.begin(), m_Index.end());
        }
        m_Selected = m_Items.empty() ? Selection {} : m_Items.back();
        if (m_Items.size() <= 1)
            Single(m_Selected);
        m_Tracks.clear();
    }

    void TimelinePanel::SelectRange(RowKind kind, size_t track, double from, double to)
    {
        for (auto s : ItemsOn({kind, track}))
            if (s.Time <= to && s.End >= from)
                Toggle(s, false);
    }

    std::vector<TimelinePanel::Selection> TimelinePanel::ItemsOn(TrackID id) const
    {
        auto [kind, index] = id;
        std::vector<Selection> result;
        auto                   collect = [&](const auto& list) {
            for (size_t i = 0; i < list.size(); ++i)
            {
                auto item = list[i];
                result.push_back({id.first, id.second, i, ItemTime(item), ItemEnd(item)});
            }
        };
        switch (kind)
        {
            case RowKind::Fade:
                collect(m_Data.Fade->Curve.Keys);
                break;
            case RowKind::Property:
                collect(m_Data.Properties[index].Curve.Keys);
                break;
            case RowKind::Transform:
                for (double t : KeyTimes(m_Data.Transforms[index]))
                    result.push_back({kind, index, 0, t, t});
                break;
            case RowKind::Pattern:
                collect(m_Data.Patterns[index].Clips);
                break;
            case RowKind::Audio:
                collect(m_Data.Audio[index].Clips);
                break;
            case RowKind::Animation:
                collect(m_Data.Animations[index].Clips);
                break;
            case RowKind::Particle:
                collect(m_Data.Particles[index].Sections);
                break;
            case RowKind::Activation:
                collect(m_Data.Activations[index].Ranges);
                break;
            case RowKind::Space:
                collect(m_Data.Spaces[index].Keys);
                break;
            case RowKind::Cuts:
                collect(m_Data.CameraCuts);
                break;
            case RowKind::Events:
                collect(m_Data.Events);
                break;
            default:
                break;
        }
        return result;
    }

    void TimelinePanel::SelectTrack(RowKind kind, size_t track, bool add, bool all)
    {
        if (!add)
            Single({});
        TrackID id {kind, track};
        if (all)
        {
            for (auto s : ItemsOn(id))
                Toggle(s, false);
        }
        else
        {
            m_Items.clear();
            m_Index.clear();
            m_Selected = {};
            if (!m_Tracks.insert(id).second)
                m_Tracks.erase(id);
            if ((kind == RowKind::Audio || kind == RowKind::Pattern) && m_Tracks.size() == 1 && m_Tracks.count(id))
                m_Selected = {kind, track};
        }
    }

    static std::string PropertyLabel(const std::string& path)
    {
        auto label = path.substr(path.find('.') + 1);
        for (size_t i = 1; i < label.size(); ++i)
            if (label[i] == '.')
                label[i] = ' ';
            else if (label[i] >= 'A' && label[i] <= 'Z' && label[i - 1] >= 'a' && label[i - 1] <= 'z')
                label.insert(i++, " ");
        return label;
    }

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

    int TimelinePanel::PropertyWidth(const TimelinePropertyTrack& track) const
    {
        if (!track.FieldType.empty())
            return FieldWidth(track.FieldType);
        if (track.UseTimelineTime)
            return 0;
        int       width = 0;
        glm::vec4 value {};
        if (auto scene = GetScene())
            TimelineProperty(*scene, BoundEntity(track.Binding), track.Path, value, false, &width);
        return width;
    }

    double TimelinePanel::MoveDelta(double first, double last, double delta) const
    {
        return std::clamp(Snap(first + delta) - first, -first, m_Data.Length - last);
    }

    bool TimelinePanel::EditSelection(Operation op, double value)
    {
        if (IsReadOnly())
            return false;
        const bool paste = op == Operation::Paste;
        auto       items = paste ? m_Clipboard.Items : m_Items;
        if (!paste && items.empty() && m_Selected.Valid() && m_Selected.Item != SIZE_MAX)
            items.push_back(m_Selected);
        std::sort(items.begin(), items.end(), ItemLess {});
        auto                 rows = Rows();
        std::vector<TrackID> sources, targets;
        for (auto& row : rows)
        {
            TrackID id {row.Kind, row.Track};
            if (m_Tracks.count(id))
                targets.push_back(id);
            if (paste)
                continue;
            auto item = std::lower_bound(items.begin(), items.end(), Selection{row.Kind, row.Track, 0}, ItemLess{});
            if (item == items.end() || item->Kind != row.Kind || item->Track != row.Track)
                continue;
            sources.push_back(id);
            auto list = ItemsOn(id);
            for (; item != items.end() && item->Kind == row.Kind && item->Track == row.Track; ++item)
            {
                auto it = std::lower_bound(list.begin(), list.end(), *item, ItemLess {});
                if (it == list.end() || !SameItem(*item, *it))
                    return false;
                *item = *it;
            }
        }
        if (paste)
            sources = m_Clipboard.Tracks;
        if (items.empty() || sources.empty())
            return false;
        if (op == Operation::Copy)
        {
            m_Clipboard = {m_Data, items, sources, {}};
            for (auto [kind, index] : sources)
                m_Clipboard.Widths.push_back(kind == RowKind::Property ? PropertyWidth(m_Data.Properties[index]) : 0);
            return true;
        }
        if (!paste)
            targets = sources;
        auto refuse = [&](std::string reason) {
            m_Status = "Refused: " + reason;
            return false;
        };
        if (paste && targets.empty())
        {
            auto identity = [](const TimelineData& data, TrackID id) -> std::pair<std::string, std::string> {
                auto [kind, i] = id;
                switch (kind)
                {
                    case RowKind::Property:
                        return {data.Properties[i].Binding,
                                data.Properties[i].Path + "\n" + std::to_string(data.Properties[i].InstanceID)};
                    case RowKind::Transform:
                        return {data.Transforms[i].Binding, {}};
                    case RowKind::Particle:
                        return {data.Particles[i].Binding, {}};
                    case RowKind::Space:
                        return {data.Spaces[i].Binding, {}};
                    case RowKind::Activation:
                        return {data.Activations[i].Binding, {}};
                    case RowKind::Animation:
                        return {data.Animations[i].Binding, data.Animations[i].Slot};
                    case RowKind::Pattern: {
                        std::string ids;
                        for (auto& id : data.Patterns[i].Members)
                            ids += std::to_string(id.size()) + "/" + id;
                        return {ids, data.Patterns[i].Path};
                    }
                    case RowKind::Audio:
                        return {data.Audio[i].Binding, data.Audio[i].Bus};
                    default:
                        return {};
                }
            };
            for (auto source : sources)
            {
                auto                   key = identity(m_Clipboard.Data, source);
                std::optional<TrackID> match;
                for (auto& row : rows)
                {
                    TrackID candidate {row.Kind, row.Track};
                    if (row.Kind != source.first || identity(m_Data, candidate) != key)
                        continue;
                    if (match)
                        return refuse("Ambiguous track. Select a destination.");
                    match = candidate;
                }
                if (!match || std::find(targets.begin(), targets.end(), *match) != targets.end())
                    return refuse("Copied track missing. Select a destination.");
                targets.push_back(*match);
            }
        }
        if (targets.size() != sources.size())
            return refuse("Select one destination per copied track");
        auto&        src   = paste ? m_Clipboard.Data : m_Data;
        TimelineData next  = m_Data;
        double       first = items.front().Time, last = first;
        for (auto s : items)
        {
            first = std::min(first, s.Time);
            last  = std::max(last, s.End);
        }
        double factor = op == Operation::Scale ? value : 1;
        if (!(factor > 0))
            return refuse("Scale must be positive");
        double duplicate = (std::floor(last * m_Data.FrameRate + 1e-9) + 1) / m_Data.FrameRate;
        if (op == Operation::Duplicate && m_SnapEnabled && m_SnapMode != SnapMode::Frame)
        {
            if (m_Data.Tempo.empty())
                return refuse("Add a tempo marker first");
            auto nextMarker    = std::upper_bound(m_Data.Tempo.begin(),
                                                  m_Data.Tempo.end(),
                                                  last + 1e-10,
                                                  [](double time, const auto& marker) { return time < marker.Time; });
            const auto& marker = nextMarker == m_Data.Tempo.begin() ? *nextMarker : *std::prev(nextMarker);
            double      step =
                60 / marker.BPM *
                (m_SnapMode == SnapMode::Bar ? double(marker.BeatsPerBar) : 1.0 / (1 << (int(m_SnapMode) - 2)));
            duplicate = marker.Time + (std::floor((last - marker.Time) / step + 1e-9) + 1) * step;
            if (nextMarker != m_Data.Tempo.end())
                duplicate = std::min(duplicate, nextMarker->Time);
        }
        std::set<Selection, ItemLess> emitted;
        double                        offset = paste                      ? m_Time - first :
                                               op == Operation::Duplicate ? duplicate - first :
                                               op == Operation::Move      ? MoveDelta(first, last, value) :
                                                                            0;
        const bool             remove = op == Operation::Delete || op == Operation::Move || op == Operation::Scale;
        std::vector<Selection> result;
        for (size_t n = 0; n < sources.size(); ++n)
        {
            auto a = sources[n].second, b = targets[n].second;
            auto kind = sources[n].first;
            if (targets[n].first != kind ||
                std::none_of(rows.begin(), rows.end(), [&](auto& r) { return r.Kind == kind && r.Track == b; }) ||
                (kind == RowKind::Property &&
                 ((next.Properties[b].Path == "Sprite.Sprite" ? src.Properties[a].Path != "Sprite.Sprite" :
                                                                !PropertyWidth(next.Properties[b])) ||
                  (paste && (m_Clipboard.Widths[n] != PropertyWidth(next.Properties[b]) ||
                             src.Properties[a].FieldType != next.Properties[b].FieldType)))))
                return refuse("Destination track has an incompatible value type");
            auto transfer = [&](auto& input, auto& output) {
                using List = std::decay_t<decltype(output)>;
                List retained, added;
                for (size_t i = 0; i < input.size(); ++i)
                {
                    auto      item = input[i];
                    Selection key {sources[n].first, sources[n].second, i, ItemTime(item)};
                    auto      probe = key;
                    if (probe.Kind == RowKind::Transform)
                        probe.Time -= 1e-6;
                    auto hit = std::lower_bound(items.begin(), items.end(), probe, ItemLess {});
                    if (hit != items.end() && SameItem(*hit, key))
                    {
                        if (op != Operation::Delete)
                        {
                            double start = first + offset + (ItemTime(item) - first) * factor;
                            Retime(item, start, factor);
                            added.push_back(item);
                        }
                    }
                    else if (remove)
                        retained.push_back(item);
                }
                if (remove)
                    output = std::move(retained);
                if constexpr (std::is_same_v<typename List::value_type, TimelineKey>)
                {
                    auto replaced = [&](const auto& old) {
                        auto it = std::lower_bound(added.begin(),
                                                   added.end(),
                                                   old.Time - 1e-6,
                                                   [](const auto& key, double time) { return key.Time < time; });
                        return it != added.end() && std::abs(it->Time - old.Time) < 1e-6;
                    };
                    output.erase(std::remove_if(output.begin(), output.end(), replaced), output.end());
                }
                output.insert(output.end(), added.begin(), added.end());
                std::vector<size_t> order(output.size());
                for (size_t i = 0; i < order.size(); ++i)
                    order[i] = i;
                std::stable_sort(order.begin(), order.end(), [&](size_t x, size_t y) {
                    return ItemTime(output[x]) < ItemTime(output[y]);
                });
                List sorted;
                for (auto i : order)
                {
                    Selection s {
                        sources[n].first, targets[n].second, sorted.size(), ItemTime(output[i]), ItemEnd(output[i])};
                    if (i >= output.size() - added.size() && (s.Kind != RowKind::Transform || emitted.insert(s).second))
                        result.push_back(s);
                    sorted.push_back(std::move(output[i]));
                }
                output = std::move(sorted);
            };
            switch (kind)
            {
                case RowKind::Fade:
                    transfer(src.Fade->Curve.Keys, next.Fade->Curve.Keys);
                    break;
                case RowKind::Property:
                    transfer(src.Properties[a].Curve.Keys, next.Properties[b].Curve.Keys);
                    break;
                case RowKind::Transform:
                    for (auto member : {&TimelineTransformTrack::Position,
                                        &TimelineTransformTrack::Rotation,
                                        &TimelineTransformTrack::Scale})
                        transfer((src.Transforms[a].*member).Keys, (next.Transforms[b].*member).Keys);
                    break;
                case RowKind::Animation:
                    transfer(src.Animations[a].Clips, next.Animations[b].Clips);
                    break;
                case RowKind::Activation:
                    transfer(src.Activations[a].Ranges, next.Activations[b].Ranges);
                    break;
                case RowKind::Particle:
                    transfer(src.Particles[a].Sections, next.Particles[b].Sections);
                    break;
                case RowKind::Space:
                    transfer(src.Spaces[a].Keys, next.Spaces[b].Keys);
                    break;
                case RowKind::Pattern:
                    transfer(src.Patterns[a].Clips, next.Patterns[b].Clips);
                    break;
                case RowKind::Audio:
                    transfer(src.Audio[a].Clips, next.Audio[b].Clips);
                    break;
                case RowKind::Events:
                    transfer(src.Events, next.Events);
                    break;
                case RowKind::Cuts:
                    transfer(src.CameraCuts, next.CameraCuts);
                    break;
                default:
                    return false;
            }
        }
        auto check = ValidateTimeline(next);
        if (check.index())
            return refuse(std::get<AssetError>(check).Message);
        m_Data = std::move(next);
        Single(result.empty() ? Selection {} : result.front());
        if (result.size() > 1)
        {
            m_Items = std::move(result);
            m_Index.insert(m_Items.begin(), m_Items.end());
        }
        m_Status.clear();
        Changed();
        m_History.Settle(m_Data, false);
        return true;
    }

    bool TimelinePanel::KeyGrid(double from, double to, int divisions)
    {
        if (IsReadOnly() || divisions < 0 || from > to || from < 0 || to > m_Data.Length)
            return false;
        auto tracks = m_Tracks;
        for (auto s : m_Items)
            tracks.emplace(s.Kind, s.Track);
        if (m_Selected.Valid())
            tracks.emplace(m_Selected.Kind, m_Selected.Track);
        if (tracks.empty() || m_Data.Tempo.empty())
        {
            m_Status = "Select curve tracks and add a tempo marker";
            return false;
        }
        for (auto id : tracks)
            if (id.first != RowKind::Transform && id.first != RowKind::Fade &&
                (id.first != RowKind::Property || id.second >= m_Data.Properties.size() ||
                 m_Data.Properties[id.second].UseTimelineTime))
            {
                m_Status = "Select transform or keyed property tracks";
                return false;
            }
        std::vector<double> ticks;
        try
        {
            ticks = TimelineGrid(m_Data.Tempo, from, to, divisions);
        }
        catch (const std::length_error& e)
        {
            m_Status = e.what();
            return false;
        }
        if (ticks.empty())
            return false;
        bool changed = false;
        auto fill    = [&](TimelineCurve& curve) {
            if (curve.Keys.empty())
                return;
            auto keys = curve.Keys;
            for (double t : ticks)
            {
                t = std::clamp(t, from, to);
                if (KeyAt(curve, t))
                    continue;
                TimelineKey key {t, curve.Sample(t)};
                auto        upper = std::upper_bound(
                    curve.Keys.begin(), curve.Keys.end(), t, [](double time, auto& k) { return time < k.Time; });
                if (curve.Keys.front().Sprite)
                {
                    if (upper == curve.Keys.begin())
                        continue;
                    key.Sprite        = std::prev(upper)->Sprite;
                    key.Interpolation = TimelineInterpolation::Constant;
                }
                else if (upper != curve.Keys.begin() && upper != curve.Keys.end())
                {
                    const auto& a     = *std::prev(upper);
                    const auto& b     = *upper;
                    key.Interpolation = a.Interpolation;
                    if (a.Interpolation == TimelineInterpolation::Bezier)
                    {
                        // Tangents are derivatives per second, unchanged at the original endpoints.
                        float dt = float(b.Time - a.Time), u = float((t - a.Time) / dt);
                        key.InTangent = key.OutTangent = (6 * u * (1 - u) / dt) * (b.Value - a.Value) +
                                                         ((1 - u) * (1 - 3 * u)) * a.OutTangent +
                                                         (u * (3 * u - 2)) * b.InTangent;
                    }
                }
                else if (upper == curve.Keys.end() &&
                         curve.Keys.back().Interpolation == TimelineInterpolation::Bezier &&
                         curve.Keys.back().OutTangent != glm::vec4(0))
                    keys[curve.Keys.size() - 1].Interpolation = TimelineInterpolation::Constant;
                keys.push_back(key);
                changed = true;
            }
            curve.Keys = std::move(keys);
            SortKeys(curve);
        };
        for (auto id : tracks)
            if (id.first == RowKind::Fade)
                fill(m_Data.Fade->Curve);
            else if (id.first == RowKind::Property)
                fill(m_Data.Properties[id.second].Curve);
            else if (id.second < m_Data.Transforms.size())
            {
                auto& track = m_Data.Transforms[id.second];
                fill(track.Position);
                fill(track.Rotation);
                fill(track.Scale);
            }
        if (!changed)
        {
            m_Status = "No new keys on populated curves";
            return false;
        }
        Single({});
        m_Tracks = tracks;
        m_Status.clear();
        Changed();
        m_History.Settle(m_Data, false);
        return true;
    }

    void TimelinePanel::SetGrid(int ruler, SnapMode mode, float zoom)
    {
        m_Ruler       = ruler;
        m_SnapEnabled = mode != SnapMode::Off;
        if (m_SnapEnabled)
            m_SnapMode = mode;
        m_Zoom = std::clamp(zoom, 10.f, 2000.f);
    }
    void TimelinePanel::TapTempo(double now)
    {
        if (IsReadOnly())
            return;
        double dt = m_Taps.empty() ? 0 : now - m_Taps.back();
        if (!m_Taps.empty() && dt < .08)
            return;
        if (dt >= 2 || (m_Taps.size() >= 2 && std::abs(dt * m_Data.Tempo.front().BPM / 60 - 1) > .25))
            m_Taps.clear();
        if (m_Taps.empty())
        {
            m_History.Settle(m_Data, false);
            m_Taps.push_back(now);
            return;
        }
        auto taps = std::move(m_Taps);
        taps.push_back(now);
        double middle = (taps.size() - 1) * .5, xy = 0, xx = 0;
        for (size_t i = 0; i < taps.size(); ++i)
        {
            double x = double(i) - middle;
            xy += x * (taps[i] - taps.front());
            xx += x * x;
        }
        double bpm = 60 * xx / xy;
        if (m_Data.Tempo.empty())
            m_Data.Tempo.emplace_back();
        m_Data.Tempo.front().BPM = taps.size() < 8 ? std::round(bpm * 10) / 10 : bpm;
        if (taps.size() == 2)
        {
            Changed();
            m_History.Settle(m_Data, false);
        }
        else
        {
            m_PlayerDirty = m_Dirty = true;
            m_History.AmendTempo(m_Data.Tempo);
        }
        m_Taps = std::move(taps);
    }

    void TimelinePanel::DrawTiming()
    {
        const char* modes[] = {"Seconds", "Frames", "Bars and beats"};
        const char* snaps[] = {"Frame", "Bar", "Beat", "Half beat", "Quarter beat"};
        int         snap    = int(m_SnapMode);
        if (PropertyGrid::BeginGroup("Time"))
        {
            PropertyGrid::Combo("Ruler", modes, 3, m_Ruler);
            if (PropertyGrid::Combo("Snap unit", snaps, 5, snap))
                m_SnapMode = SnapMode(snap);
            auto& map    = m_Data.Tempo;
            auto  marker = [&](double time) -> TempoMarker& {
                auto it = std::lower_bound(map.begin(), map.end(), time, [](auto& m, double t) { return m.Time < t; });
                if (it == map.end() || it->Time != time)
                {
                    TempoMarker m = it == map.begin() ? TempoMarker {} : *std::prev(it);
                    m.Time        = time;
                    it            = map.insert(it, m);
                    Changed();
                }
                return *it;
            };
            if (map.empty() && m_SnapMode != SnapMode::Frame && PropertyGrid::Row("No tempo marker") &&
                ImGui::Button("Add tempo marker"))
                marker(0);
            if (PropertyGrid::Row("Tempo"))
            {
                if (ImGui::Button("Tap tempo"))
                    TapTempo(ImGui::GetTime());
                ImGui::SameLine();
                ImGui::Text("%zu taps", m_Taps.size());
                if (!map.empty())
                {
                    ImGui::SameLine();
                    ImGui::Text("%.1f BPM", map.front().BPM);
                }
            }
            if (PropertyGrid::Row("Offset") && ImGui::Button("Set first beat at playhead"))
            {
                if (map.size() > 1 && m_Time >= map[1].Time)
                    m_Status = "First beat must precede the next marker";
                else
                {
                    if (map.empty())
                        map.emplace_back();
                    map.front().Time = m_Time;
                    Changed();
                }
            }
            if (PropertyGrid::Row("Changes") && ImGui::Button("Add at playhead"))
                marker(m_Time);
            PropertyGrid::EndGroup();
            for (size_t i = 0; i < map.size(); ++i)
            {
                ImGui::PushID(int(i));
                bool  erase = false;
                auto& m     = map[i];
                if (PropertyGrid::BeginGroup(("Marker " + std::to_string(i + 1)).c_str()))
                {
                    double time = m.Time, bpm = m.BPM;
                    if (PropertyGrid::Row("Time") && ImGui::InputDouble("##time", &time, 0, 0, "%.6f") &&
                        std::isfinite(time) && (!i || time > map[i - 1].Time) &&
                        (i + 1 == map.size() || time < map[i + 1].Time))
                        m.Time = time, Changed();
                    if (PropertyGrid::Row("BPM") && ImGui::InputDouble("##bpm", &bpm, 0, 0, "%.5f") && bpm > 0 &&
                        bpm <= 1e6)
                        m.BPM = bpm, Changed();
                    if (PropertyGrid::Row("Beats per bar") &&
                        ImGui::DragInt("##meter", &m.BeatsPerBar, 1, 1, 128, "%d", ImGuiSliderFlags_AlwaysClamp))
                        Changed();
                    erase = PropertyGrid::Row("") && ImGui::Button("Remove marker");
                    PropertyGrid::EndGroup();
                }
                ImGui::PopID();
                if (erase)
                {
                    map.erase(map.begin() + i);
                    Changed();
                    break;
                }
            }
        }
        if (PropertyGrid::BeginGroup("Key on grid"))
        {
            if (PropertyGrid::Row("From"))
                ImGui::InputDouble("##from", &m_From);
            if (PropertyGrid::Row("To"))
                ImGui::InputDouble("##to", &m_To);
            PropertyGrid::Combo("Interval", snaps + 1, 4, m_GridIndex);
            if (PropertyGrid::Row("") && ImGui::Button("Key selected tracks"))
                KeyGrid(m_From, m_To, (1 << m_GridIndex) >> 1);
            PropertyGrid::EndGroup();
        }
        if (!m_Status.empty())
            ImGui::TextWrapped("%s", m_Status.c_str());
    }
    namespace
    {
        // The property tracks whose values are radians.
        bool IsAngle(const std::string& path) { return path == "Transform.Rotation"; }
    } // namespace
    void TimelinePanel::DrawBatch()
    {
        if (!PropertyGrid::BeginGroup("Selection"))
            return;
        PropertyGrid::Text("Items", std::to_string(m_Items.size()), true);
        auto fields = [&](const char* label, const std::vector<TimelineKey*>& keys, int count, bool angles = false) {
            if (keys.empty() || !count || !PropertyGrid::Row(label))
                return;
            ImGui::PushID(label);
            const float unit     = angles ? glm::degrees(1.0f) : 1.0f;
            const float spacing  = EditorTheme::Px(4);
            const float field    = (ImGui::GetContentRegionAvail().x - (count - 1) * spacing) / count;
            const ImU32 colors[] = {
                IM_COL32(222, 82, 74, 255), IM_COL32(104, 186, 92, 255), IM_COL32(72, 132, 232, 255), IM_COL32_WHITE};
            for (int c = 0; c < count; ++c)
            {
                float v     = keys.front()->Value[c] * unit;
                bool  mixed = std::any_of(
                    keys.begin(), keys.end(), [&](auto k) { return k->Value[c] != keys.front()->Value[c]; });
                if (c)
                    ImGui::SameLine(0, spacing);
                ImGui::SetNextItemWidth(field);
                {
                    ImGui::PushID(c);
                    ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, mixed);
                    if (ImGui::DragFloat(
                            "##value", &v, angles ? .5f : .01f, 0, 0, mixed ? "---" : angles ? "%.2f°" : "%.3f"))
                    {
                        for (auto k : keys)
                            k->Value[c] = v / unit;
                        Changed();
                    }
                    if (count > 1)
                    {
                        auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
                        ImGui::GetWindowDrawList()->AddRectFilled({a.x, a.y + 3}, {a.x + 2, b.y - 3}, colors[c]);
                    }
                    if (!c && m_Layout.BatchValue.GetWidth() <= 0)
                    {
                        m_Layout.BatchValue = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                        m_Layout.MixedValue = mixed;
                    }
                    ImGui::PopItemFlag();
                    ImGui::PopID();
                }
            }
            ImGui::PopID();
        };
        std::vector<TimelineKey*> values, position, rotation, scale;
        int                       count  = 4;
        bool                      angles = true; // Every selected property key is an angle.
        std::map<size_t, int>     widths;
        for (auto s : m_Items)
            if (s.Kind == RowKind::Fade)
            {
                count  = 1;
                angles = false;
                values.push_back(&m_Data.Fade->Curve.Keys[s.Item]);
            }
            else if (s.Kind == RowKind::Property)
            {
                auto& track            = m_Data.Properties[s.Track];
                auto [entry, inserted] = widths.emplace(s.Track, 0);
                if (inserted)
                    entry->second = PropertyWidth(track);
                count  = std::min(count, entry->second);
                angles = angles && IsAngle(track.Path);
                values.push_back(&track.Curve.Keys[s.Item]);
            }
            else if (s.Kind == RowKind::Transform)
            {
                auto& track = m_Data.Transforms[s.Track];
                if (auto k = KeyAt(track.Position, s.Time))
                    position.push_back(k);
                if (auto k = KeyAt(track.Rotation, s.Time))
                    rotation.push_back(k);
                if (auto k = KeyAt(track.Scale, s.Time))
                    scale.push_back(k);
            }
        fields("Value", values, count, angles);
        for (const auto& selected : m_Items)
        {
            if (selected.Kind == RowKind::Fade)
            {
                auto& value = m_Data.Fade->Curve.Keys[selected.Item].Value.x;
                value       = std::clamp(value, 0.f, 1.f);
            }
            if (selected.Kind == RowKind::Property)
            {
                auto& track = m_Data.Properties[selected.Track];
                auto& value = track.Curve.Keys[selected.Item].Value.x;
                if (track.FieldType == "bool")
                    value = value >= .5f ? 1.f : 0.f;
                else if (track.FieldType == "int")
                    value = std::clamp(std::round(value), -16777216.f, 16777216.f);
            }
        }
        fields("Position", position, 3);
        fields("Rotation", rotation, 3, true);
        fields("Scale", scale, 3);
        PropertyGrid::Float("Scale", m_ScaleBy, .01f, .01f, 100.f, "%.3fx");
        if (PropertyGrid::Row("") && ImGui::Button("Apply scale"))
            EditSelection(Operation::Scale, m_ScaleBy);
        if (PropertyGrid::Row("Clipboard"))
        {
            if (ImGui::Button("Copy"))
                EditSelection(Operation::Copy);
            ImGui::SameLine();
            if (ImGui::Button("Duplicate"))
                EditSelection(Operation::Duplicate);
        }
        PropertyGrid::EndGroup();
    }

    double TimelinePanel::Snap(double time, bool invert) const
    {
        if (m_SnapEnabled == (invert || (m_Drag != DragKind::None && ImGui::GetIO().KeyAlt)))
            return time;
        const double fps = m_Data.FrameRate > 0 ? m_Data.FrameRate : 30;
        if (m_SnapMode == SnapMode::Frame)
            return TimelineKeys::Snap(time, fps);
        if (m_SnapMode == SnapMode::Off)
            return time;
        return SnapBeat(m_Data.Tempo, time, (1 << (int(m_SnapMode) - 1)) >> 1);
    }
    float  TimelinePanel::ToX(double time) const { return m_CanvasX + float((time - m_Scroll) * m_Zoom); }
    double TimelinePanel::ToTime(float x) const { return m_Scroll + (x - m_CanvasX) / m_Zoom; }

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

    namespace
    {
        int FreeTakeNumber(const std::string& name, int number, std::string& problem)
        {
            const auto      folder = KansFileSystem::GetAssetFolder() / "Takes";
            std::error_code error;
            while (std::filesystem::exists(TimelineTake::File(folder, name, number), error))
                ++number;
            if (error)
                problem = error.message();
            return number;
        }
    } // namespace

    std::string TimelinePanel::TakeName() const
    {
        if (!Recorder.Name.empty())
            return Recorder.Name;
        if (m_Loaded && m_Scene == GetScene())
            return m_File.stem().u8string();
        return GetScene() ? GetScene()->GetName() : "";
    }

    std::string TimelinePanel::SourceNames() const
    {
        std::string names;
        auto        append = [&](const std::string& name) {
            if (!names.empty())
                names += ", ";
            names += name;
        };
        if (auto scene = GetScene())
        {
            for (const auto& source : Recorder.Sources)
            {
                if (!source.Enabled)
                    continue;
                auto entity = scene->GetEntityByUUID(source.Target);
                if (!entity)
                    continue;
                auto readable = [&](const std::string& path) {
                    glm::vec4 value {};
                    return TimelineProperty(*scene, entity, path, value, false);
                };
                if (source.Transform || source.Active ||
                    std::any_of(source.Properties.begin(), source.Properties.end(), readable))
                    append(EntityLabel(entity));
            }
            if (Recorder.RuntimeSpawns && Recorder.Options.IncludeSpawned &&
                (Recorder.Options.SpawnTransform || Recorder.Options.SpawnActive) &&
                (Recorder.StartPlay || (m_PlayMode && m_PlayMode())))
                append("Runtime spawns");
        }
        return names;
    }

    void TimelinePanel::StartTake(bool selection)
    {
        if (TakeBusy() || !GetScene() || (!selection && SourceNames().empty()))
            return;
        m_Take.Sources           = Recorder.Sources;
        m_Take.Options           = Recorder.Options;
        m_Take.Options.Countdown = 0;
        if (selection)
        {
            m_Take.Sources.clear();
            for (auto entity : m_Hierarchy.GetSelection())
                m_Take.Sources.push_back({entity.GetUUID()});
        }
        m_TakeScene = GetScene();
        m_TakeName  = TakeName();
        if (m_NumberName != m_TakeName)
        {
            m_Number     = 1;
            m_NumberName = m_TakeName;
        }
        std::string problem;
        m_Number = FreeTakeNumber(m_TakeName, m_Number, problem);
        if (!problem.empty())
        {
            m_TakeMessage = problem;
            return;
        }
        m_GameTake      = m_PlayMode && m_PlayMode();
        m_StopAfterTake = !m_GameTake && Recorder.StartPlay;
        m_Take.Options.IncludeSpawned &= Recorder.RuntimeSpawns && (m_GameTake || m_StopAfterTake);
        m_Remaining = Recorder.Options.Countdown;
        m_StartTime = TakeClock::now();
        m_Counting  = m_Remaining > 0;
        if (!m_Counting)
            BeginTake();
    }

    bool TimelinePanel::RememberEditScene(Scene& scene)
    {
        m_Take.RememberScene(scene);
        if (!HasChanges() || !m_Loaded || &scene != GetScene())
            return true;

        // Only the runtime Player is transient in a scene snapshot. Keep the component's
        // source, bindings and the open documents unchanged across Play and Stop.
        std::map<AssetID, Ref<const TimelineAsset>> open;
        for (const auto& parent : m_Parents)
            open[parent.ID] = CreateRef<TimelineAsset>(parent.Data);
        open[m_Asset]    = CreateRef<TimelineAsset>(m_Data);
        const auto root  = m_Parents.empty() ? m_Asset : m_Parents.front().ID;
        auto       valid = ValidateTimelineTree(open.at(root)->GetData(), root, [&](AssetID id) {
            auto found = open.find(id);
            return found == open.end() ? ChildAsset(id) : found->second;
        });
        if (auto error = std::get_if<AssetError>(&valid))
        {
            m_Status = "Cannot play the open timeline. " + error->Message;
            return false;
        }
        for (auto entity : Players())
        {
            auto& c     = entity.GetComponent<TimelinePlayerComponent>();
            auto  found = open.find(c.Timeline);
            if (found == open.end() || (!c.Timeline.IsValid() && entity.GetUUID() != m_Owner))
                continue;
            auto player       = CreateRef<TimelinePlayer>(scene, entity.GetUUID(), found->second);
            player->Timelines = open;
            m_PreviousPlayers.emplace_back(entity.GetUUID(), c.Player);
            c.Player = std::move(player);
        }
        return true;
    }

    void TimelinePanel::PlayFailed()
    {
        for (auto& [id, player] : m_PreviousPlayers)
            if (auto entity = GetScene()->GetEntityByUUID(id); entity && entity.HasComponent<TimelinePlayerComponent>())
                entity.GetComponent<TimelinePlayerComponent>().Player = std::move(player);
        m_PreviousPlayers.clear();
    }

    void TimelinePanel::PlayStarted()
    {
        m_PreviousPlayers.clear();
        if (m_Waiting)
        {
            m_Waiting  = false;
            m_GameTake = true;
            BeginTake();
        }
        else if (TakeBusy() && !m_GameTake)
            EndTake("Play started.");
    }

    void TimelinePanel::BeginTake()
    {
        m_Counting = false;
        if (m_StopAfterTake && !m_GameTake)
        {
            // StartPlay may wait for imports, compilation or a save prompt.
            m_Waiting = true;
            if (!m_TakeTransport)
                return EndTake("Play unavailable.");
            m_TakeTransport(true);
            if (m_Waiting && m_PlayMode && m_PlayMode())
                PlayStarted();
            return;
        }
        if (!m_GameTake)
            m_Take.RememberScene(*m_TakeScene);
        m_Take.Begin(*m_TakeScene, std::clamp(Recorder.Rate, 1, 240));
        m_Recording = true;
        m_StartTime = TakeClock::now();
    }

    void TimelinePanel::TickTake(bool playing, bool switched, bool waiting)
    {
        if (switched && playing && GetScene())
            m_Take.RememberScene(*GetScene());
        if (!TakeBusy())
            return;
        if (switched || GetScene() != m_TakeScene)
            return StopTake(GetScene() ? "Scene changed." : "Scene deleted.");
        if (m_Waiting)
        {
            if (playing)
                PlayStarted();
            else if (!waiting)
                EndTake("Play did not start.");
            return;
        }
        if (playing != m_GameTake)
            return EndTake(playing ? "Play started." : "Play stopped.");
        double elapsed = std::chrono::duration<double>(TakeClock::now() - m_StartTime).count();
        if (m_Counting)
        {
            m_Remaining = Recorder.Options.Countdown - elapsed;
            if (m_Remaining <= 0)
                BeginTake();
        }
        else if (playing)
            m_Take.Advance(*m_TakeScene);
        else
            m_Take.Sample(*m_TakeScene, elapsed);
    }

    std::string TimelinePanel::TakeTime() const { return m_Recording ? Seconds(m_Take.Elapsed) : ""; }

    void TimelinePanel::EndTake(const char* reason)
    {
        m_StopAfterTake = false;
        if (TakeBusy())
            StopTake(reason);
    }

    void TimelinePanel::StopTake(const char* reason)
    {
        m_Counting = m_Waiting = false;
        m_TakeMessage          = reason;
        m_TakeBuild.clear();
        if (!m_Recording)
        {
            m_TakeMessage += " Recording cancelled.";
            return;
        }
        m_Recording = false;
        if (m_StopAfterTake && m_PlayMode && m_PlayMode())
            m_TakeTransport(false);
        try
        {
            m_Take.Finish();
            m_TakeMessage += m_Take.Warning;
            if (!m_Take.Data.Length || m_Take.Data.Bindings.empty())
            {
                m_TakeMessage += " No samples recorded.";
                return;
            }
            auto path = TimelineTake::Save(
                KansFileSystem::GetAssetFolder() / "Takes", m_TakeName, m_Take.Data, std::fwrite, m_Number);
            m_Number = 1;
            m_NumberName.clear();
            m_TakesFolder.clear();
            m_LastTakeFile = path;
            m_TakeMessage  = "Saved " + path.stem().u8string() + (m_TakeMessage.empty() ? "" : "  " + m_TakeMessage);
            m_TakeBuild = BuildSavedSource(m_Service, path);
        }
        catch (const std::exception& error)
        {
            m_TakeMessage += error.what();
        }
    }

    void TimelinePanel::RefreshTakes()
    {
        auto folder = KansFileSystem::GetAssetFolder() / "Takes";
        try
        {
            auto stamp = std::filesystem::exists(folder) ? std::filesystem::last_write_time(folder) :
                                                           std::filesystem::file_time_type {};
            if (m_TakesFolder == folder && stamp == m_TakesStamp)
                return;
            m_Recent.clear();
            m_ListError.clear();
            std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> files;
            if (std::filesystem::exists(folder))
                for (auto& item : std::filesystem::directory_iterator(folder))
                    if (item.path().extension() == ".timeline")
                        files.emplace_back(item.last_write_time(), item.path());
            std::sort(files.rbegin(), files.rend());
            for (auto& [time, path] : files)
            {
                if (m_Recent.size() == 10)
                    break;
                auto& take = m_Recent.emplace_back();
                take.File  = Canonical(path);
                auto date  = std::chrono::system_clock::to_time_t(
                    std::chrono::system_clock::now() + std::chrono::duration_cast<std::chrono::system_clock::duration>(
                                                           time - decltype(stamp)::clock::now()));
                char buffer[32];
                if (auto local = std::localtime(&date))
                    if (std::strftime(buffer, sizeof buffer, "%Y-%m-%d %H:%M", local))
                        take.Date = buffer;
                try
                {
                    std::ifstream input(path);
                    if (!input)
                        throw std::runtime_error("Cannot read " + path.u8string());
                    auto data   = DecodeTimelineNode(YAML::Load(input));
                    take.Length = data.Length;
                    // TimelineTake encodes existing actor UUIDs in its binding IDs.
                    for (auto& binding : data.Bindings)
                        if (binding.Kind != TimelineBindingKind::Spawnable && binding.ID.compare(0, 5, "Actor") == 0)
                            take.Bindings.emplace(binding.ID, std::stoull(binding.ID.substr(5)));
                }
                catch (const std::exception& error)
                {
                    take.Error = error.what();
                }
            }
            m_TakesFolder = folder;
            m_TakesStamp  = stamp;
        }
        catch (const std::exception& error)
        {
            m_ListError = error.what();
        }
    }

    AssetID TimelinePanel::PublishedTake(const SavedTake& take) const
    {
        for (auto& choice : m_Choices)
            if (choice.Imported && choice.Type == AssetType::Timeline && Canonical(choice.SourcePath) == take.File)
                return choice.ID;
        return {};
    }

    bool TimelinePanel::InsertTake(const SavedTake& take)
    {
        auto id = PublishedTake(take);
        if (!m_Loaded || IsReadOnly() || (m_PlayMode && m_PlayMode()) || !id.IsValid())
            return false;
        TimelineSubsequence section;
        section.Child    = id;
        section.Start    = m_Time;
        section.End      = m_Time + take.Length;
        section.Entities = take.Bindings;
        m_Status         = InsertSections({section}, SIZE_MAX, true);
        return m_Status.empty();
    }

    bool TimelinePanel::ApplyPendingPlayers()
    {
        if (!GetScene() || GetScene() != m_Scene || (m_PlayMode && m_PlayMode()))
            return false;
        bool assigned = false;
        for (auto it = m_PendingPlayers.begin(); it != m_PendingPlayers.end();)
        {
            auto            entity = GetScene()->GetEntityByUUID(it->first);
            auto            id     = FileID(it->second);
            std::error_code error;
            if (!entity || !entity.HasComponent<TimelinePlayerComponent>() ||
                entity.GetComponent<TimelinePlayerComponent>().Timeline.IsValid() ||
                !std::filesystem::is_regular_file(it->second, error))
                Notice("Player or file changed. Could not assign " + it->second.filename().u8string());
            else if (!id.IsValid())
            {
                ++it;
                continue;
            }
            else
            {
                entity.PatchComponent<TimelinePlayerComponent>([&](auto& component) { component.Timeline = id; });
                for (auto* stack : {&m_Back, &m_Forward})
                    for (auto& visit : *stack)
                        if (visit.Owner == it->first && visit.Path.front().File == it->second)
                            visit.Path.front().ID = id;
                if (m_Owner == it->first)
                {
                    if (m_Parents.empty())
                        m_Asset = id;
                    else
                        m_Parents.front().ID = id;
                }
                assigned = true;
            }
            it = m_PendingPlayers.erase(it);
        }
        return assigned;
    }

    void TimelinePanel::SyncScene()
    {
        auto scene = GetScene();
        if (scene != m_Scene)
        {
            m_DropMenu.reset();
            if (m_Scene || m_Loaded)
            {
                DiscardPreview();
                m_Back.clear();
                m_Forward.clear();
                m_Files.clear();
                m_Pinned = false;
                if (!HasChanges())
                    DiscardChanges();
                else
                {
                    m_Owner  = 0;
                    m_Pinned = true;
                }
                Notice(
                    m_PendingPlayers.empty() ?
                        "Scene changed. Previous timeline bindings cleared." :
                        "Scene changed. New timeline files were kept, but pending player assignments were cancelled.");
                m_PendingPlayers.clear();
            }
            m_Scene = scene;
            m_Selection.clear();
        }
    }

    void TimelinePanel::Notice(std::string message)
    {
        m_Notice      = std::move(message);
        m_NoticeUntil = (ImGui::GetCurrentContext() ? ImGui::GetTime() : 0) + 8;
    }

    void TimelinePanel::Refresh()
    {
        SyncScene();
        bool play = m_PlayMode && m_PlayMode();
        if (play != m_WasPlayMode)
        {
            m_WasPlayMode = play;
            m_Drag        = DragKind::None;
            if (play)
            {
                DiscardPreview();
                m_Follow.Follow(m_Owner);
            }
        }
        auto* player = Component();
        auto  root   = m_Parents.empty() ? m_Asset : m_Parents.front().ID;
        if (m_Owner && (!player || player->Timeline != root))
        {
            m_AutoKey = false;
            StopPreview();
            m_Owner          = 0;
            m_Pinned         = m_Loaded;
            const auto& file = m_Parents.empty() ? m_File : m_Parents.front().File;
            if (!file.empty() && std::find(m_Files.begin(), m_Files.end(), file) == m_Files.end())
                m_Files.push_back(file);
            Notice(player ? "The player's timeline was replaced. The original file is still open." :
                            "Timeline Player deleted. Scene bindings cleared.");
        }
        if (!m_Loaded)
        {
            m_CheckedChange.reset();
            m_FileNotice.clear();
        }
        if (m_Loaded)
        {
            if (!m_Asset.IsValid() && !m_Owner)
                m_Asset = FileID(m_File);
            std::error_code error;
            auto            time = std::filesystem::last_write_time(m_File, error);
            if (error || time == m_Source.Modified || m_CheckedChange != time)
            {
                m_CheckedChange.reset();
                m_FileNotice.clear();
            }
            if (error)
            {
                auto path = SourcePath(m_Asset);
                if (!path.empty() && path != m_File && std::filesystem::is_regular_file(path, error))
                    FileMoved(std::filesystem::path(m_File), path);
                else
                    m_FileNotice =
                        "Timeline moved or deleted. Restore " + m_File.filename().u8string() + " before saving.";
            }
            else if (time != m_Source.Modified && !m_CheckedChange)
            {
                if (m_Dirty)
                {
                    std::ifstream input(m_File, std::ios::binary);
                    if (input && std::string(std::istreambuf_iterator<char>(input), {}) == m_Source.Text)
                        m_Source.Modified = time;
                    else
                    {
                        if (input)
                            m_CheckedChange = time;
                        m_FileNotice =
                            "Timeline changed outside the editor. Restore the original or discard your edits.";
                    }
                }
                else
                {
                    Reload(true);
                }
            }
        }
        else if (m_Asset.IsValid() && m_File.empty() && !SourcePath(m_Asset).empty())
            Load();

        std::vector<UUID> selection;
        for (auto entity : m_Hierarchy.GetSelection())
            selection.push_back(entity.GetUUID());
        auto selected = m_Hierarchy.GetSelected();
        if (!m_Pinned && selection != m_Selection && selected && selected.HasComponent<TimelinePlayerComponent>() &&
            selected.GetUUID() != m_Owner)
        {
            Open(selected);
            return;
        }
        m_Selection = std::move(selection);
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

    void TimelinePanel::DrawTakes()
    {
        SyncScene();
        if (!PropertyGrid::BeginGroup("Takes"))
            return;
        PropertyGrid::BeginFree();
        RefreshTakes();
        UpdateSavedStatus(m_Service, m_LastTakeFile, m_TakeBuild);
        if (!m_TakeMessage.empty())
            ImGui::TextWrapped("%s", m_TakeMessage.c_str());
        if (!m_TakeBuild.empty() && m_TakeBuild != "Saved." && m_TakeBuild != "Saved; building...")
            ImGui::TextWrapped("%s", m_TakeBuild.c_str());
        if (!m_Loaded)
        {
            ImGui::TextWrapped("Open a timeline to add takes to it");
            if (ImGui::Button("Open timeline"))
                ImGui::OpenPopup("##takeTimeline");
            if (ImGui::BeginPopup("##takeTimeline"))
            {
                DrawChoices(true);
                ImGui::EndPopup();
            }
        }
        if (!m_ListError.empty())
            ImGui::TextWrapped("%s", m_ListError.c_str());
        if (m_Recent.empty())
            ImGui::TextDisabled("No takes in this project yet.");
        for (auto& take : m_Recent)
        {
            auto name = take.File.stem().u8string();
            ImGui::PushID(name.c_str());
            ImGui::TextWrapped("%s", name.c_str());
            ImGui::TextDisabled("%s   %s", Seconds(take.Length).c_str(), take.Date.c_str());
            if (!take.Error.empty())
                ImGui::TextWrapped("%s", take.Error.c_str());
            auto id = PublishedTake(take);
            if (ImGui::Button("Open"))
                OpenFile(take.File);
            ImGui::SameLine();
            const char* reason = !m_Loaded                            ? "Open a timeline first." :
                                 m_PlayMode && m_PlayMode()           ? "Stop Play before adding a take." :
                                 IsReadOnly() || m_Data.PatternPreset ? "Open an editable timeline to add takes." :
                                 !take.Error.empty()                  ? "Fix the take error above and rebuild it." :
                                 !id.IsValid() ? "Wait for the take to build or import it in the Content Browser." :
                                                 nullptr;
            ImGui::BeginDisabled(reason);
            if (ImGui::Button("Add to timeline") && !InsertTake(take))
                m_TakeMessage = GetStatus();
            ImGui::EndDisabled();
            DisabledTooltip(reason);
            ImGui::PopID();
        }
        PropertyGrid::EndFree();
        PropertyGrid::EndGroup();
    }

    void TimelinePanel::DrawRecord()
    {
        ImGui::SameLine();
        TakeButton(true);
    }

    void TimelinePanel::TakeButton(bool transport)
    {
        using EditorTheme::Px;
        const bool busy      = TakeBusy();
        auto       names     = busy ? std::string {} : SourceNames();
        bool       selection = transport && !busy && names.empty();
        if (selection)
            for (auto entity : m_Hierarchy.GetSelection())
            {
                if (!names.empty())
                    names += ", ";
                names += EntityLabel(entity);
            }
        const float  size = transport ? ImGui::GetFrameHeight() : Px(54);
        const auto   pos  = ImGui::GetCursorScreenPos();
        const ImVec2 center {pos.x + size / 2, pos.y + size / 2};
        ImGui::BeginDisabled(!transport && !busy && names.empty());
        const bool pressed = ImGui::InvisibleButton("###RecordTake", {size, size});
        CaptureControls::Record("Record take", ImGui::GetItemID());
        auto draw = ImGui::GetWindowDrawList();
        auto red  = ImGui::GetColorU32(ImVec4(1, ImGui::IsItemHovered() ? .38f : .18f, .21f, 1));
        if (!transport)
            draw->AddCircle(center, size * .46f, red, 0, Px(2));
        if (busy)
        {
            float r = size * .24f;
            draw->AddRectFilled({center.x - r, center.y - r}, {center.x + r, center.y + r}, red, Px(2));
        }
        else
            draw->AddCircleFilled(center, size * .34f, red);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s",
                              busy          ? (m_Recording ? "Stop recording" : "Cancel recording") :
                              names.empty() ? (transport ? "Open Take Recorder" :
                                                           "Enable a source and choose a property to record.") :
                                              ("Record " + names).c_str());
        if (transport && busy)
        {
            ImGui::SameLine();
            ImGui::TextColored({1, .3f, .3f, 1},
                               "%s",
                               m_Waiting ? "Waiting" : Seconds(m_Counting ? m_Remaining : m_Take.Elapsed).c_str());
        }
        if (!pressed)
            return;
        if (busy)
            StopTake();
        else if (names.empty())
        {
            if (ShowRecorder)
                ShowRecorder();
        }
        else
            StartTake(selection);
    }

    void TimelinePanel::DrawTakeRecorder()
    {
        using EditorTheme::Px;
        const auto  start = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        if (!GetScene())
        {
            ImGui::TextDisabled("Open a scene to record.");
            DrawTakes();
            return;
        }
        std::string problem;
        auto        freeNumber = [&](int number) { return FreeTakeNumber(TakeName(), number, problem); };
        if (!TakeBusy() && m_NumberName != TakeName())
        {
            m_NumberName = TakeName();
            m_Number     = freeNumber(1);
        }
        int next = freeNumber(m_Number);
        if (ImGui::BeginTable("##header", 2, ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Button", ImGuiTableColumnFlags_WidthFixed, Px(58));
            ImGui::TableSetupColumn("Take", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(!TakeBusy() && (next != m_Number || !problem.empty()));
            TakeButton(false);
            ImGui::EndDisabled();
            if (!TakeBusy() && (next != m_Number || !problem.empty()) &&
                ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip(
                    "%s", problem.empty() ? "Take number in use. Choose the next free number." : problem.c_str());
            ImGui::TableNextColumn();
            if (TakeBusy())
            {
                ImGui::Text("%s  #%03d", m_TakeName.c_str(), m_Number);
                ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * (m_Counting ? 2.2f : 1.45f));
                ImGui::TextColored({1, .29f, .29f, 1},
                                   "%s",
                                   m_Counting ? std::to_string(int(std::ceil(m_Remaining))).c_str() :
                                   m_Waiting  ? "Waiting for Play" :
                                                TakeTime().c_str());
                ImGui::PopFont();
            }
            else
            {
                PropertyGrid::Begin("Take", 70);
                if (PropertyGrid::Row("Name"))
                    ImGui::InputTextWithHint("##name", TakeName().c_str(), &Recorder.Name);
                if (PropertyGrid::Row("Number"))
                {
                    if (ImGui::InputInt("##number", &m_Number))
                    {
                        m_Number = std::clamp(m_Number, 1, 99999999);
                        next     = freeNumber(m_Number);
                    }
                }
                PropertyGrid::End();
            }
            ImGui::EndTable();
        }
        if (m_Recording)
            ImGui::GetWindowDrawList()->AddRect(
                start, {start.x + width, ImGui::GetCursorScreenPos().y}, IM_COL32(245, 55, 65, 255), Px(4), 0, Px(2));
        if (!problem.empty())
            ImGui::TextWrapped("%s", problem.c_str());
        if (!TakeBusy() && next != m_Number)
        {
            ImGui::Text("Take %d is taken.", m_Number);
            ImGui::SameLine();
            if (ImGui::Button(("Use " + std::to_string(next) + "###NextFree").c_str()))
                m_Number = next;
        }
        if (!TakeBusy() && SourceNames().empty())
            ImGui::TextWrapped("Add or enable a source and choose at least one property. Runtime spawns require Play.");
        ImGui::BeginDisabled(TakeBusy());
        const bool wide = width >= Px(720);
        if (ImGui::BeginTable("##settings", wide ? 3 : 1))
        {
            ImGui::TableNextColumn();
            PropertyGrid::Begin("Rate", 90);
            PropertyGrid::Int("Frame rate", Recorder.Rate, 1, 240);
            PropertyGrid::End();
            ImGui::TableNextColumn();
            PropertyGrid::Begin("Delay", 90);
            PropertyGrid::Float("Countdown", Recorder.Options.Countdown, .1f, 0, 60, "%.1f s");
            PropertyGrid::End();
            ImGui::TableNextColumn();
            PropertyGrid::Begin("Play", 196);
            PropertyGrid::Checkbox("Start Play when recording", Recorder.StartPlay);
            PropertyGrid::End();
            ImGui::EndTable();
        }
        DrawSources();
        DrawDetails();
        if (PropertyGrid::BeginGroup("Advanced", nullptr, nullptr, false))
        {
            auto& options = Recorder.Options;
            PropertyGrid::Float("Teleport distance", options.TeleportDistance, .1f, 0, 10000, "%.2f m");
            PropertyGrid::Float("Position", options.Position, .0001f, 0, 100, "%.4f m");
            PropertyGrid::Float("Rotation", options.Degrees, .01f, 0, 180, "%.2f deg");
            PropertyGrid::Float("Other values", options.Percent, .01f, 0, 100, "%.2f %%");
            PropertyGrid::EndGroup();
        }
        ImGui::EndDisabled();
        if (TakeBusy() && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && GImGui->HoveredIdIsDisabled &&
            ImGui::GetIO().MousePos.y >= start.y + Px(58))
            ImGui::SetTooltip("Stop or cancel recording before editing sources and settings.");
        DrawTakes();
    }

    void TimelinePanel::DrawSources()
    {
        const auto top = ImGui::GetCursorScreenPos();
        if (!PropertyGrid::BeginGroup("Sources"))
            return;
        PropertyGrid::BeginFree();
        auto& sources = Recorder.Sources;
        if (!sources.empty() && !m_SelectedSource && !Recorder.RuntimeSpawns)
            m_SelectedSource = sources.front().Target;
        auto add = [&](UUID id) {
            if (!id)
                return;
            if (std::none_of(sources.begin(), sources.end(), [&](const auto& src) { return src.Target == id; }))
                sources.push_back({id});
            m_SelectedSource = id;
        };
        if (ImGui::Button("+ Source"))
            ImGui::OpenPopup("##sources");
        ImGui::SameLine();
        ImGui::TextDisabled("Drop entities here");
        if (ImGui::BeginPopup("##sources"))
        {
            if (ImGui::MenuItem("Selection", nullptr, false, !m_Hierarchy.GetSelection().empty()))
                for (auto entity : m_Hierarchy.GetSelection())
                    add(entity.GetUUID());
            uint64_t picked = 0;
            ImGui::SetNextItemWidth(EditorTheme::Px(230));
            if (ComponentEditors::EntityCombo("Source", picked, GetScene(), {}, "Pick an entity") && picked)
            {
                add(picked);
                ImGui::CloseCurrentPopup();
            }
            if (ImGui::MenuItem("Runtime spawns", nullptr, false, !Recorder.RuntimeSpawns))
            {
                Recorder.RuntimeSpawns = Recorder.Options.IncludeSpawned = true;
                m_SelectedSource                                         = 0;
            }
            ImGui::EndPopup();
        }
        auto row = [&](bool& enabled, const std::string& name, size_t count, UUID id) {
            ImGui::PushID(std::to_string(uint64_t(id)).c_str());
            ImGui::Checkbox("##enabled", &enabled);
            ImGui::SameLine();
            auto space = ImGui::GetContentRegionAvail().x - EditorTheme::Px(78);
            ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0, .5f));
            if (ImGui::Selectable((name + "###source").c_str(),
                                  m_SelectedSource == id,
                                  0,
                                  {space > 0 ? space : EditorTheme::Px(20), ImGui::GetFrameHeight()}))
                m_SelectedSource = id;
            ImGui::PopStyleVar();
            ImGui::SameLine();
            ImGui::TextDisabled("%zu", count);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Recorded properties");
            ImGui::SameLine();
            bool remove = ImGui::Button(ICON_FA_TRASH);
            ImGui::PopID();
            return remove;
        };
        for (auto it = sources.begin(); it != sources.end();)
        {
            auto entity = GetScene()->GetEntityByUUID(it->Target);
            auto name   = std::string(ICON_FA_CUBE "  ") + (entity ? EntityLabel(entity) : "Missing entity");
            if (row(it->Enabled, name, it->Transform + it->Active + it->Properties.size(), it->Target))
                it = sources.erase(it);
            else
                ++it;
        }
        if (Recorder.RuntimeSpawns && row(Recorder.Options.IncludeSpawned,
                                          ICON_FA_CUBES "  Runtime spawns",
                                          Recorder.Options.SpawnTransform + Recorder.Options.SpawnActive,
                                          0))
            Recorder.RuntimeSpawns = Recorder.Options.IncludeSpawned = false;
        PropertyGrid::EndFree();
        PropertyGrid::EndGroup();
        const auto end = ImGui::GetCursorScreenPos();
        if (!TakeBusy() && ImGui::BeginDragDropTargetCustom({top, {end.x + ImGui::GetContentRegionAvail().x, end.y}},
                                                            ImGui::GetID("##dropSource")))
        {
            if (auto payload = Kans::AcceptPanelDrop("entity_payload");
                payload && payload->DataSize == sizeof(uint64_t))
            {
                UUID dropped = *static_cast<const uint64_t*>(payload->Data);
                auto entity  = GetScene()->GetEntityByUUID(dropped);
                if (entity && m_Hierarchy.IsSelected(entity))
                    for (auto selected : m_Hierarchy.GetSelection())
                        add(selected.GetUUID());
                else if (entity)
                    add(dropped);
            }
            ImGui::EndDragDropTarget();
        }
    }

    void TimelinePanel::DrawDetails()
    {
        auto& sources = Recorder.Sources;
        if (Recorder.RuntimeSpawns && (!m_SelectedSource || sources.empty()))
        {
            if (PropertyGrid::BeginGroup("Source details"))
            {
                PropertyGrid::Checkbox("Transform", Recorder.Options.SpawnTransform);
                PropertyGrid::Checkbox("Active", Recorder.Options.SpawnActive);
                PropertyGrid::Text("Source", "Prefab instances created during Play");
                PropertyGrid::EndGroup();
            }
            return;
        }
        if (sources.empty())
            return;
        auto it = std::find_if(
            sources.begin(), sources.end(), [&](const auto& source) { return source.Target == m_SelectedSource; });
        if (it == sources.end())
            it = sources.begin();
        auto& src        = *it;
        m_SelectedSource = src.Target;
        if (!PropertyGrid::BeginGroup("Source details"))
            return;
        ImGui::PushID(std::to_string(uint64_t(src.Target)).c_str());
        PropertyGrid::Checkbox("Transform", src.Transform);
        PropertyGrid::Checkbox("Active", src.Active);
        PropertyGrid::InputText("Search", m_Search);
        auto entity = GetScene()->GetEntityByUUID(src.Target);
        if (PropertyGrid::Row("Custom path"))
        {
            auto& path = src.CustomPath;
            if (ImGui::InputTextWithHint("##custom", "Enter to add", &path, ImGuiInputTextFlags_EnterReturnsTrue))
            {
                glm::vec4 value {};
                if (!entity || !TimelineProperty(*GetScene(), entity, path, value, false))
                    m_TakeMessage = "Cannot read " + path;
                else if (std::find(src.Properties.begin(), src.Properties.end(), path) == src.Properties.end())
                    src.Properties.push_back(path);
            }
        }
        std::set<std::string> paths(src.Properties.begin(), src.Properties.end());
        if (entity)
        {
            auto  available = EntityRecordPaths(entity);
            auto& builtins  = TimelinePropertyPaths();
            available.insert(available.end(), builtins.begin(), builtins.end());
            for (auto& path : available)
            {
                glm::vec4 value {};
                if (src.Transform &&
                    (path == "Transform.Position" || path == "Transform.Rotation" || path == "Transform.Scale"))
                    continue;
                if (TimelineProperty(*GetScene(), entity, path, value, false))
                    paths.insert(path);
            }
        }
        std::map<std::string, std::vector<std::string>> groups;
        for (auto& path : paths)
            if (m_Search.empty() || ImStristr(path.c_str(), nullptr, m_Search.c_str(), nullptr))
                groups[path.find('.') == std::string::npos ? "Custom" : path.substr(0, path.find('.'))].push_back(path);
        for (auto& [group, items] : groups)
            if (PropertyGrid::BeginGroup(group.c_str(), nullptr, nullptr, true))
            {
                for (const auto& path : items)
                {
                    auto at = std::find(src.Properties.begin(), src.Properties.end(), path);
                    bool on = at != src.Properties.end();
                    if (PropertyGrid::Checkbox(path.substr(path.find('.') + 1).c_str(), on))
                    {
                        if (on)
                            src.Properties.push_back(path);
                        else
                            src.Properties.erase(at);
                    }
                }
                PropertyGrid::EndGroup();
            }
        ImGui::PopID();
        PropertyGrid::EndGroup();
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
            const ImVec2 min {origin.x, origin.y + ruler + r * rowHeight - m_RowScroll};
            m_Layout.ListRows.push_back(min.y);
            if (min.y + rowHeight < origin.y + ruler || min.y > origin.y + height)
                continue;
            ImGui::PushID(int(r));
            const bool header = row.Kind == RowKind::Subsequence || row.Kind == RowKind::Warp ||
                                row.Kind == RowKind::Binding || row.Kind == RowKind::Events ||
                                row.Kind == RowKind::Cuts;
            if (header)
                draw->AddRectFilled(min, {min.x + w, min.y + rowHeight - 1}, Color(p.Hover), EditorTheme::Px(3.0f));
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
                {min.x + EditorTheme::Px(6.0f), min.y + (rowHeight - ImGui::GetFrameHeight()) * 0.5f});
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
            ImGui::SetCursorScreenPos(min);
            ImGui::InvisibleButton("##row", {w, rowHeight}, ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonLeft);
            const bool editable =
                row.Kind != RowKind::Binding && row.Kind != RowKind::Warp && row.Kind != RowKind::Subsequence;
            if (m_Tracks.count({row.Kind, row.Track}))
                draw->AddRectFilled(min, {min.x + w, min.y + rowHeight}, Color(p.Accent, .25f));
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
            const ImVec2 min {origin.x, origin.y + rulerHeight + r * rowHeight - m_RowScroll},
                max {origin.x + width, min.y + rowHeight};
            m_Layout.TimeRows.push_back(min.y);
            if (max.y < origin.y + rulerHeight || min.y > origin.y + height)
                continue;
            if (r % 2)
                draw->AddRectFilled(min, max, Color(p.Raised, 0.35f));
            ImGui::PushID(int(r));
            DrawRow(rows[r], min, max);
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

    void TimelinePanel::DrawRow(const Row& row, ImVec2 min, ImVec2 max)
    {
        const auto& p    = EditorTheme::Colors();
        auto*       draw = ImGui::GetWindowDrawList();
        const float mid = (min.y + max.y) * 0.5f, half = (max.y - min.y) * 0.3f;
        const bool  locked    = IsReadOnly();
        const bool  following = m_Follow.GetMode() == TimelineFollow::Mode::Following;
        const bool  hovered   = !locked && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(min, max);
        const auto& io        = ImGui::GetIO();
        // Whether section `item` of a track list is active at the followed time.
        const auto active = [&](const std::vector<std::vector<size_t>>& tracks, size_t track, size_t item) {
            return track < tracks.size() &&
                   std::find(tracks[track].begin(), tracks[track].end(), item) != tracks[track].end();
        };
        draw->PushClipRect(min, max, true);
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
                        draw->AddLine({x, min.y + 2}, {x, max.y - 2}, Color(p.Warning), 2.0f);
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
                        draw->AddLine({x, min.y + 2}, {x, max.y - 2}, Color(p.Warning, fired ? 0.9f : 0.35f), 1.0f);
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
                    const float left = std::max(a, min.x), right = std::min(b, max.x);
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
        ImGui::SetCursorScreenPos(min);
        ImGui::InvisibleButton("##rowcanvas", {max.x - min.x, max.y - min.y}, ImGuiButtonFlags_MouseButtonRight);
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

    bool TimelinePanel::AssetCombo(const char* label, AssetType type, AssetID& id)
    {
        if (!PropertyGrid::Row(label))
            return false;
        std::string current = id.IsValid() ? id.ToString() : "(none)";
        for (const auto& choice : m_Choices)
            if (choice.ID == id)
                current = AssetChoiceImport::Get().Label(choice);
        bool changed = false;
        ImGui::PushID(label);
        if (ImGui::BeginCombo("##asset", current.c_str(), ImGuiComboFlags_HeightLarge))
        {
            Picker::Filter();
            for (const auto& choice : m_Choices)
                if (choice.Type == type && Picker::Matches(choice.Name) && AssetChoiceRow(choice, choice.ID == id))
                    id = choice.ID, changed = true;
            AssetFileRows(type, Picker::Matches);
            ImGui::EndCombo();
        }
        ImGui::PopID();
        return changed;
    }

    static bool DrawJointMask(TimelineAnimationSection& clip, const SkeletonAsset* skeleton)
    {
        using EditorTheme::Px;
        bool changed = false;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Px(1), ImGui::GetStyle().FramePadding.y));
        const float buttons = ImGui::CalcTextSize("Select all").x + ImGui::CalcTextSize("None").x +
                              4 * ImGui::GetStyle().FramePadding.x + Px(4);
        PropertyGrid::SetNextGroupTrailer(buttons);
        bool   open = PropertyGrid::BeginGroup("Joint mask");
        ImVec2 a, b;
        if (PropertyGrid::LastGroupHeading(a, b))
        {
            auto  restore = ImGui::GetCursorScreenPos();
            float y       = a.y + (b.y - a.y - ImGui::GetTextLineHeight()) * .5f;
            ImGui::SetCursorScreenPos({b.x - buttons, y});
            ImGui::BeginDisabled(!skeleton);
            if (ImGui::SmallButton("Select all"))
            {
                clip.Mask.clear();
                for (auto& joint : skeleton->GetData().Joints)
                    clip.Mask.push_back({joint.Path.empty() ? joint.Name : joint.Path});
                changed = true;
            }
            ImGui::EndDisabled();
            DisabledTooltip(!skeleton ? "Bind an actor with a skeleton to select its joints." : nullptr);
            ImGui::SameLine(0, Px(4));
            if (ImGui::SmallButton("None"))
            {
                clip.Mask.clear();
                changed = true;
            }
            if (!clip.Mask.empty())
            {
                auto  badge = std::to_string(clip.Mask.size()) + " modified";
                float x     = b.x - buttons - Px(6) - ImGui::CalcTextSize(badge.c_str()).x;
                if (x < a.x + Px(92))
                {
                    badge = std::to_string(clip.Mask.size());
                    x     = b.x - buttons - Px(8) - ImGui::CalcTextSize(badge.c_str()).x;
                }
                ImGui::GetWindowDrawList()->AddText({x, y}, Color(EditorTheme::Colors().AccentHover), badge.c_str());
            }
            ImGui::SetCursorScreenPos(restore);
        }
        ImGui::PopStyleVar();
        if (!open)
            return changed;
        PropertyGrid::BeginFree();
        if (!skeleton)
            ImGui::TextColored(EditorTheme::Colors().Warning, "Missing mask skeleton");
        else
        {
            auto& rig = skeleton->GetData();
            if (ImGui::BeginTable("##mask", 2, ImGuiTableFlags_BordersInnerH))
            {
                ImGui::TableSetupColumn("Include", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn(
                    "With children", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("With children").x + Px(8));
                ImGui::TableHeadersRow();
                std::vector<std::vector<int>> children(rig.Joints.size() + 1);
                for (int j = 0; j < int(rig.Joints.size()); ++j)
                    children[rig.Joints[j].Parent + 1].push_back(j);
                ImGui::PushStyleVar(ImGuiStyleVar_IndentSpacing, Px(12));
                auto branch = [&](auto&& self, int parent) -> void {
                    for (int j : children[parent + 1])
                    {
                        auto& joint = rig.Joints[j];
                        ImGui::PushID(j);
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        bool leaf = children[j + 1].empty();
                        if (CaptureControls::Items && !leaf)
                            CaptureControls::Record(joint.Name.c_str(), ImGui::GetID("##joint"));
                        bool expanded =
                            ImGui::TreeNodeEx("##joint",
                                              ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_OpenOnArrow |
                                                  (leaf ? ImGuiTreeNodeFlags_Leaf : 0));
                        ImGui::SameLine(0, 0);
                        auto it = std::find_if(clip.Mask.begin(), clip.Mask.end(), [&](auto& entry) {
                            return rig.FindJoint(entry.Joint) == j;
                        });
                        bool on = it != clip.Mask.end();
                        if (ImGui::Checkbox(joint.Name.c_str(), &on))
                        {
                            if (on)
                            {
                                clip.Mask.push_back({joint.Path.empty() ? joint.Name : joint.Path});
                                it = clip.Mask.end() - 1;
                            }
                            else
                                clip.Mask.erase(it);
                            changed = true;
                        }
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("%s", joint.Name.c_str());
                        ImGui::TableSetColumnIndex(1);
                        ImGui::SetCursorPosX(
                            ImGui::GetCursorPosX() +
                            std::max(0.f, (ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight()) * .5f));
                        bool descendants = on && it->IncludeChildren;
                        ImGui::BeginDisabled(!on || leaf);
                        if (ImGui::Checkbox("##children", &descendants))
                        {
                            it->IncludeChildren = descendants;
                            changed             = true;
                        }
                        ImGui::EndDisabled();
                        DisabledTooltip(leaf ? "Choose a joint with children." :
                                        !on  ? "Select the joint first." :
                                               nullptr);
                        if (expanded)
                        {
                            ImGui::TableSetColumnIndex(0);
                            self(self, j);
                            ImGui::TreePop();
                        }
                        ImGui::PopID();
                    }
                };
                branch(branch, -1);
                ImGui::PopStyleVar();
                ImGui::EndTable();
            }
            for (auto& property : rig.ShapeKeys)
            {
                auto it = std::find(clip.Properties.begin(), clip.Properties.end(), property.Name);
                bool on = it != clip.Properties.end();
                ImGui::PushID(&property);
                if (ImGui::Checkbox(property.Name.c_str(), &on))
                {
                    if (on)
                        clip.Properties.push_back(property.Name);
                    else
                        clip.Properties.erase(it);
                    changed = true;
                }
                ImGui::PopID();
            }
        }
        PropertyGrid::EndFree();
        PropertyGrid::EndGroup();
        return changed;
    }

    void TimelinePanel::AddPatternClip(size_t track)
    {
        auto&               clips = m_Data.Patterns.at(track).Clips;
        TimelinePatternClip clip;
        clip.Start = m_Time < m_Data.Length ? std::max(0.0, Snap(m_Time)) : 0;
        if (clip.Start >= m_Data.Length)
            clip.Start = 0;
        clip.End                = m_Data.Length;
        clip.Pattern.Curve.Keys = {{0, glm::vec4(0)}, {.5, glm::vec4(1)}, {1, glm::vec4(0)}};
        clips.push_back(clip);
        Single({RowKind::Pattern, track, clips.size() - 1, clip.Start, clip.End});
        Changed();
    }

    bool TimelinePanel::BakePattern(size_t index, size_t item)
    {
        if (IsReadOnly() || index >= m_Data.Patterns.size())
            return false;
        auto& track = m_Data.Patterns[index];
        if (track.Members.empty() || item >= track.Clips.size() || ValidateTimeline(m_Data).index())
            return false;
        auto& clip  = track.Clips[item];
        for (size_t row = index; row < m_Data.Patterns.size(); ++row)
        {
            const auto& lower = m_Data.Patterns[row];
            if (lower.Path != track.Path || std::none_of(lower.Members.begin(), lower.Members.end(),
                [&](const auto& id) { return std::find(track.Members.begin(), track.Members.end(), id) != track.Members.end(); }))
                continue;
            for (size_t j = 0; j < (row == index ? item : lower.Clips.size()); ++j)
            {
                const auto& other = lower.Clips[j];
                if (other.Start < clip.End && clip.Start < other.End)
                {
                    m_Status = "Bake pattern track " + std::to_string(row + 1) + ", clip " +
                               std::to_string(j + 1) + " (" + lower.Path + ") first";
                    return false;
                }
            }
        }
        auto  asset = clip.Preset.IsValid() ? ChildAsset(clip.Preset) : nullptr;
        if (clip.Preset.IsValid() && (!asset || !asset->GetData().PatternPreset))
            return false;
        auto& pattern = asset ? *asset->GetData().PatternPreset : clip.Pattern;
        StopPreview();
        auto properties = m_Data.Properties;
        TimelinePhaseCache cache;
        const auto& phases = cache.Get(pattern, track.Members.size());
        for (size_t i = 0; i < track.Members.size(); ++i)
        {
            auto&     id = track.Members[i];
            auto      e  = BoundEntity(id);
            glm::vec4 base {};
            if (!e || !TimelineProperty(*GetScene(), e, track.Path, base, false))
                return false;
            auto found = std::find_if(properties.begin(), properties.end(), [&](auto& tr) {
                return tr.Binding == id && tr.Path == track.Path;
            });
            if (found == properties.end())
            {
                properties.push_back({id, track.Path});
                found = std::prev(properties.end());
            }
            const TimelineCurve* underlying = &found->Curve;
            if (underlying->Keys.empty())
                for (auto& tr : m_Data.Transforms)
                    if (tr.Binding == id && !tr.Relative)
                    {
                        if (track.Path == "Transform.Rotation")
                            underlying = &tr.Rotation;
                        if (track.Path == "Transform.Position")
                            underlying = &tr.Position;
                        if (track.Path == "Transform.Scale")
                            underlying = &tr.Scale;
                    }
            double delay  = phases[i];
            auto   sample = [&](double t) {
                auto lower = underlying->Sample(t, base);
                return clip.Apply(pattern, m_Data.Tempo, t, delay, lower, m_Data.Length);
            };
            // Split at tempo and envelope boundaries, then refine curved and discontinuous segments.
            std::set<double> times {0, clip.Start, clip.End, m_Data.Length};
            for (auto& key : underlying->Keys)
                times.insert(key.Time);
            for (auto& marker : m_Data.Tempo)
                if (marker.Time > clip.Start && marker.Time < clip.End)
                    times.insert(marker.Time);
            if (clip.BlendIn < clip.End - clip.Start)
                times.insert(clip.Start + clip.BlendIn);
            if (clip.BlendOut < clip.End - clip.Start)
                times.insert(clip.End - clip.BlendOut);
            double rate = 1;
            for (auto& marker : m_Data.Tempo)
                rate = std::max(rate, marker.BPM / 60);
            double step = std::min(1 / m_Data.FrameRate, pattern.Period * clip.PeriodScale / (32 * rate));
            if ((clip.End - clip.Start) / step > 500000)
                return false;
            for (size_t j = 1; clip.Start + j * step < clip.End; ++j)
                times.insert(clip.Start + j * step);
            // Include each authored phase even when the pulse is narrower than one frame.
            double cursor = clip.Start, phase = clip.PhaseOffset - delay;
            double bpm = m_Data.Tempo.empty() ? 60 : m_Data.Tempo.front().BPM;
            auto segment = [&](double end) {
                double duration = pattern.Period * clip.PeriodScale * 60 / bpm;
                double cycles = (end - cursor) / duration;
                phase -= std::floor(phase);
                for (int cycle = 0; cycle <= cycles + 1; ++cycle)
                    for (auto& key : pattern.Curve.Keys)
                    {
                        double t = cursor + (cycle + key.Time - phase) * duration;
                        if (t > cursor && t < end)
                            times.insert(t);
                        if (times.size() >= 1000000)
                            return false;
                    }
                phase += cycles;
                cursor = end;
                return true;
            };
            for (auto& marker : m_Data.Tempo)
            {
                if (marker.Time >= clip.End)
                    break;
                if (marker.Time > cursor && !segment(marker.Time))
                    return false;
                bpm = marker.BPM;
            }
            if (!segment(clip.End))
                return false;
            TimelineCurve result;
            result.Keys.push_back({0, sample(0)});
            auto append = [&](auto&& self, double t, glm::vec4 value, int depth) -> void {
                if (result.Keys.size() > 1000000)
                    return;
                auto   a   = result.Keys.back();
                double mid = (a.Time + t) * .5;
                if (depth && mid > a.Time && mid < t && glm::length(sample(mid) - (a.Value + value) * .5f) > .0001f)
                {
                    self(self, mid, sample(mid), depth - 1);
                    self(self, t, value, depth - 1);
                }
                else
                    result.Keys.push_back({t, value});
            };
            for (double t : times)
                if (t > 0)
                    append(append, t, sample(t), 32);
            if (result.Keys.size() > 1000000)
                return false;
            found->Curve = std::move(result);
        }
        m_History.Settle(m_Data, false);
        m_Data.Properties = std::move(properties);
        track.Clips.erase(track.Clips.begin() + item);
        Single({});
        Changed();
        m_History.Settle(m_Data, false);
        return true;
    }

    void TimelinePanel::DrawInspector()
    {
        bool       changed = false;
        if (!m_Items.empty())
        {
            DrawBatch();
            return;
        }
        auto&      s       = m_Selected;
        const auto time    = [&](const char* label, double& value) {
            float v = float(value);
            if (PropertyGrid::Float(label, v, 0.01f, 0.0f, float(m_Data.Length), "%.3f s"))
                value = std::clamp(double(v), 0.0, m_Data.Length), changed = true;
        };
        auto drawCurve = [&](TimelineCurve& curve, int width, const std::string& type) {
            if (m_Data.Length <= 0)
                return;
            // CurveEditor uses normalized time. Slopes are derivatives with respect to that time.
            auto normalized = curve;
            for (auto& key : normalized.Keys)
            {
                key.Time /= m_Data.Length;
                key.InTangent *= float(m_Data.Length);
                key.OutTangent *= float(m_Data.Length);
            }
            PropertyGrid::BeginFree();
            const bool edited = CurveEditor::Draw(
                "##curve", normalized, width, {}, .01f, "Start", "End", &s.Item, m_Time / m_Data.Length);
            PropertyGrid::EndFree();
            if (edited)
            {
                for (auto& key : normalized.Keys)
                {
                    key.Time *= m_Data.Length;
                    key.InTangent /= float(m_Data.Length);
                    key.OutTangent /= float(m_Data.Length);
                    if (type == "bool" || type == "int")
                    {
                        key.Interpolation = TimelineInterpolation::Constant;
                        key.Value.x       = type == "bool" ? float(key.Value.x >= .5f) :
                                                             std::clamp(std::round(key.Value.x), -16777216.f, 16777216.f);
                    }
                    else if (s.Kind == RowKind::Fade)
                        key.Value.x = std::clamp(key.Value.x, 0.f, 1.f);
                }
                curve   = std::move(normalized);
                changed = true;
            }
            s.Time = curve.Keys[s.Item].Time;
        };
        const auto curveKey = [&](TimelineKey& key, int channels, bool angles = false) {
            // Angles are stored in radians and shown in degrees.
            const float unit = angles ? glm::degrees(1.0f) : 1.0f, step = angles ? 0.5f : 0.01f;
            const auto  row  = [&](const char* label, const char* id, glm::vec4& value, const char* format) {
                glm::vec4 shown = value * unit;
                if (!PropertyGrid::Row(label))
                    return;
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::DragScalarN(id, ImGuiDataType_Float, &shown.x, channels, step, nullptr, nullptr, format))
                    value = shown / unit, changed = true;
            };
            row("Value", "##value", key.Value, angles ? "%.2f°" : nullptr);
            const char* modes[] {"Constant", "Linear", "Bezier"};
            int         mode = int(key.Interpolation);
            if (PropertyGrid::Combo("Interpolation", modes, 3, mode))
                key.Interpolation = TimelineInterpolation(mode), changed = true;
            if (key.Interpolation == TimelineInterpolation::Bezier)
            {
                // Slopes (value per second) leaving this key and arriving at it.
                row("Out slope", "##out", key.OutTangent, angles ? "%.2f°/s" : nullptr);
                row("In slope", "##in", key.InTangent, angles ? "%.2f°/s" : nullptr);
            }
        };
        auto  number = [&](const char* label, double& value, float low, float high) {
            float v = float(value);
            if (PropertyGrid::Float(label, v, .01f, low, high, "%.4f"))
                value = std::clamp(v, low, high), changed = true;
        };
        auto patternEditor = [&](TimelinePattern* pattern, int width, double phase, bool angles = false) {
            if (PropertyGrid::BeginGroup("Distribution"))
            {
                number(m_Data.PatternPreset ? "Period" : m_Data.Tempo.empty() ? "Seconds" : "Beats", pattern->Period, .001f, 10000);
                number("Spread", pattern->Spread, -1000, 1000);
                const char* orders[] = {
                    "Forward", "Reverse", "From centre", "To centre", "Alternating", "Random"};
                int order = int(pattern->Order);
                if (PropertyGrid::Combo("Order", orders, 6, order))
                    pattern->Order = PatternOrder(order), changed = true;
                if (PropertyGrid::Row("Group size") &&
                    ImGui::InputScalar("##group", ImGuiDataType_U32, &pattern->GroupSize))
                    pattern->GroupSize = std::max(1u, pattern->GroupSize), changed = true;
                if (pattern->Order == PatternOrder::Random && PropertyGrid::Row("Seed"))
                    changed |= ImGui::InputScalar("##seed", ImGuiDataType_U32, &pattern->Seed);
                const char* modes[] = {"Replace", "Multiply", "Add"};
                int         mode    = int(pattern->Combine);
                if (PropertyGrid::Combo("Combine", modes, 3, mode))
                    pattern->Combine = PatternCombine(mode), changed = true;
                PropertyGrid::EndGroup();
            }
            if (PropertyGrid::BeginGroup("Period curve"))
            {
                auto& keys = pattern->Curve.Keys;
                width = width ? width : 4;
                PropertyGrid::BeginFree();
                changed |= CurveEditor::Draw("##period", pattern->Curve, width, {}, .01f, "0", "1", &m_PatternKey, phase);
                m_Layout.PatternCurve = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
                PropertyGrid::EndFree();
                PropertyGrid::EndGroup();
                if (!keys.empty() && PropertyGrid::BeginGroup("Selected key"))
                {
                    m_PatternKey = std::min(m_PatternKey, keys.size() - 1);
                    auto& key = keys[m_PatternKey];
                    float pos = float(key.Time);
                    if (PropertyGrid::Float("Phase", pos, .001f, 0, 1, "%.4f") && pos >= 0 && pos <= 1 &&
                        (!m_PatternKey || keys[m_PatternKey - 1].Time < pos) &&
                        (m_PatternKey + 1 == keys.size() || pos < keys[m_PatternKey + 1].Time))
                        key.Time = pos, changed = true;
                    curveKey(key, width, angles);
                    if (keys.size() > 1 && PropertyGrid::Row("") && ImGui::Button(ICON_FA_TRASH " Remove key"))
                        keys.erase(keys.begin() + m_PatternKey), changed = true;
                    PropertyGrid::EndGroup();
                }
            }
        };
        if (m_Data.PatternPreset)
        {
            patternEditor(&*m_Data.PatternPreset, 4, -1);
            if (changed)
                Changed();
            return;
        }
        if (!s.Valid())
        {
            ImGui::TextDisabled("Select a key, clip, range, event or cut.");
            ImGui::Spacing();
            if (PropertyGrid::BeginGroup("Bindings"))
            {
                for (auto& b : m_Data.Bindings)
                {
                    ImGui::PushID(b.ID.c_str());
                    if (PropertyGrid::Row(b.ID.c_str()))
                    {
                        ImGui::SetNextItemWidth(-FLT_MIN);
                        changed |= ImGui::InputText("##name", &b.Name);
                    }
                    ImGui::PopID();
                }
                PropertyGrid::EndGroup();
            }
        }
        else
            switch (s.Kind)
            {
                case RowKind::Pattern: {
                    auto& track   = m_Data.Patterns[s.Track];
                    auto& members = track.Members;
                    if (PropertyGrid::BeginGroup("Pattern track"))
                    {
                        if (PropertyGrid::Row("Property"))
                        {
                            ImGui::SetNextItemWidth(-FLT_MIN);
                            bool open = ImGui::BeginCombo("##path", PropertyLabel(track.Path).c_str());
                            m_Layout.PatternProperty = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
                            if (open)
                            {
                                for (auto& path : CommonProperties(members))
                                    if (ImGui::Selectable((PropertyLabel(path) + "##" + path).c_str(), path == track.Path))
                                        track.Path = path, changed = true;
                                ImGui::EndCombo();
                            }
                        }
                        if (PropertyGrid::Row("Clips") && ImGui::Button("Add at playhead"))
                            AddPatternClip(s.Track);
                        PropertyGrid::EndGroup();
                    }
                    TimelinePattern*         pattern = nullptr;
                    Ref<const TimelineAsset> asset;
                    if (s.Item < track.Clips.size())
                    {
                        auto& c      = track.Clips[s.Item];
                        if (PropertyGrid::BeginGroup("Pattern clip"))
                        {
                            time("Start", c.Start);
                            time("End", c.End);
                            time("Blend in", c.BlendIn);
                            time("Blend out", c.BlendOut);
                            changed |= PropertyGrid::Float("Weight", c.Weight, .01f, 0, 1, "%.3f");
                            number("Period scale", c.PeriodScale, .001f, 1000);
                            number("Phase offset", c.PhaseOffset, -1000, 1000);
                            if (PropertyGrid::Row("Preset"))
                            {
                                std::string label = c.Preset.IsValid() ? "Unavailable" : "Inline";
                                for (auto& choice : m_Choices)
                                    if (choice.ID == c.Preset)
                                        label = AssetChoiceImport::Get().Label(choice);
                                ImGui::SetNextItemWidth(-FLT_MIN);
                                if (ImGui::BeginCombo("##preset", label.c_str()))
                                {
                                    if (ImGui::Selectable("Inline", !c.Preset.IsValid()))
                                    {
                                        if (auto source = ChildAsset(c.Preset);
                                            source && source->GetData().PatternPreset)
                                            c.Pattern = *source->GetData().PatternPreset;
                                        c.Preset = {};
                                        changed  = true;
                                    }
                                    for (auto& choice : m_Choices)
                                        if (choice.Type == AssetType::Timeline && choice.ID != m_Asset)
                                            if (auto source = ChildAsset(choice.ID);
                                                source && source->GetData().PatternPreset &&
                                                AssetChoiceRow(choice, choice.ID == c.Preset))
                                                c.Preset = choice.ID, changed = true;
                                    ImGui::EndCombo();
                                }
                            }
                            if (!c.Preset.IsValid() && PropertyGrid::Row("Library"))
                            {
                                if (ImGui::Button("Save preset"))
                                {
                                    m_PresetName = PropertyLabel(track.Path) + " pattern";
                                    ImGui::OpenPopup("Save pattern");
                                }
                                if (ImGui::BeginPopup("Save pattern"))
                                {
                                    ImGui::InputText("Name", &m_PresetName);
                                    auto path = m_File.parent_path() / (m_PresetName + ".timeline");
                                    bool valid = !m_PresetName.empty() && m_PresetName.find_first_of("/\\:*?\"<>|") == std::string::npos;
                                    if (valid && std::filesystem::exists(path))
                                        ImGui::TextDisabled("Name already in use"), valid = false;
                                    ImGui::BeginDisabled(!valid);
                                    if (ImGui::Button("Save"))
                                    {
                                        TimelineData data;
                                        data.Length = 1;
                                        data.PatternPreset = c.Pattern;
                                        try
                                        {
                                            if (m_File.empty())
                                                throw std::runtime_error("Save the timeline first.");
                                            if (auto error = WriteEditorSource(
                                                    path, TimelineImporter::SerializeSource(data), false))
                                                throw std::runtime_error(error->Message);
                                            m_Status = BuildSavedSource(m_Service, path);
                                        }
                                        catch (const std::exception& error)
                                        {
                                            m_Status = "Cannot save pattern. " + std::string(error.what());
                                        }
                                        ImGui::CloseCurrentPopup();
                                    }
                                    ImGui::EndDisabled();
                                    DisabledTooltip(!valid ? "Enter an unused file name without path separators." :
                                                             nullptr);
                                    ImGui::EndPopup();
                                }
                            }
                            bool bake = PropertyGrid::Row("Convert") && ImGui::Button("Bake to keys");
                            PropertyGrid::EndGroup();
                            if (bake)
                            {
                                m_Status.clear();
                                if (!BakePattern(s.Track, s.Item) && m_Status.empty())
                                    m_Status = "Check members, property and clip settings before baking";
                                return;
                            }
                        }
                        if (c.Preset.IsValid())
                            asset = ChildAsset(c.Preset);
                        else
                            pattern = &c.Pattern;
                        TimelinePattern copy;
                        if (asset && asset->GetData().PatternPreset)
                        {
                            copy = *asset->GetData().PatternPreset;
                            pattern = &copy;
                            if (ImGui::Button("Edit preset"))
                                m_EditPreset = c.Preset;
                            m_Layout.EditPreset = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
                            ImGui::SameLine();
                            if (ImGui::Button("Make inline"))
                            {
                                c.Pattern = copy;
                                c.Preset = {};
                                changed = true;
                            }
                        }
                        if (pattern)
                        {
                            double t = TimelineMap(m_Data.Warp, m_Follow.GetMode() == TimelineFollow::Mode::Following ?
                                                              m_Follow.Time() : m_Time);
                            double phase = TimelineRange{c.Start, c.End}.Contains(t, m_Data.Length) ?
                                TimelinePatternPhase(c, *pattern, m_Data.Tempo, t, pattern->Phase(0, members.size())) : -1;
                            ImGui::BeginDisabled(c.Preset.IsValid());
                            patternEditor(pattern, members.empty() ? 4 : PropertyWidth({members.front(), track.Path}), phase, IsAngle(track.Path));
                            ImGui::EndDisabled();
                            if (asset)
                                pattern = nullptr;
                        }
                    }
                    if (PropertyGrid::BeginGroup("Members"))
                    {
                        auto add = [&](const std::string& id) {
                            if (std::find(members.begin(), members.end(), id) == members.end())
                            {
                                members.push_back(id);
                                auto paths = CommonProperties(members);
                                if (!paths.empty() && (members.size() == 1 || std::find(paths.begin(), paths.end(), track.Path) == paths.end()))
                                    track.Path = paths.front();
                                changed = true;
                            }
                        };
                        if (PropertyGrid::Row("Binding") && ImGui::BeginCombo("##add", "Add member"))
                        {
                            for (auto& b : m_Data.Bindings)
                                if (ImGui::Selectable(b.Name.c_str()))
                                    add(b.ID);
                            ImGui::EndCombo();
                        }
                        if (PropertyGrid::Row("") && ImGui::Button("Add selected entities"))
                        {
                            bool empty = members.empty();
                            AddMembers(members);
                            auto paths = CommonProperties(members);
                            if (!paths.empty() && (empty || std::find(paths.begin(), paths.end(), track.Path) == paths.end()))
                                track.Path = paths.front();
                            changed = true;
                        }
                        const auto* preview =
                            asset && asset->GetData().PatternPreset ? &*asset->GetData().PatternPreset : pattern;
                        for (size_t i = 0; i < members.size(); ++i)
                        {
                            ImGui::PushID(int(i));
                            bool remove = false;
                            auto entry = std::find_if(m_Data.Bindings.begin(), m_Data.Bindings.end(),
                                                      [&](auto& b) { return b.ID == members[i]; });
                            if (PropertyGrid::Row(entry == m_Data.Bindings.end() ? members[i].c_str() : entry->Name.c_str()))
                            {
                                if (preview)
                                {
                                    double phase = m_GhostPhases.Get(*preview, members.size())[i];
                                    float  ghost[64];
                                    for (int j = 0; j < 64; ++j)
                                    {
                                        double x = j / 64.0 - phase + track.Clips[s.Item].PhaseOffset;
                                        ghost[j] = preview->Curve.Sample(x - std::floor(x)).x;
                                    }
                                    ImGui::PlotLines("##phase",
                                                     ghost,
                                                     64,
                                                     0,
                                                     nullptr,
                                                     FLT_MAX,
                                                     FLT_MAX,
                                                     {std::max(12.f, ImGui::GetContentRegionAvail().x - 3 * (ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x)), ImGui::GetFrameHeight()});
                                    if (ImGui::IsItemHovered())
                                        ImGui::SetTooltip("Delay %.4f periods", phase);
                                    ImGui::SameLine();
                                }
                                if (ImGui::ArrowButton("up", ImGuiDir_Up) && i)
                                    std::swap(members[i], members[i - 1]), changed = true;
                                ImGui::SameLine();
                                if (ImGui::ArrowButton("down", ImGuiDir_Down) && i + 1 < members.size())
                                    std::swap(members[i], members[i + 1]), changed = true;
                                ImGui::SameLine();
                                remove = ImGui::Button(ICON_FA_XMARK, {ImGui::GetFrameHeight(), ImGui::GetFrameHeight()});
                            }
                            ImGui::PopID();
                            if (remove)
                            {
                                members.erase(members.begin() + i);
                                changed = true;
                                break;
                            }
                        }
                        PropertyGrid::EndGroup();
                    }
                    break;
                }
                case RowKind::Fade:
                    if (PropertyGrid::BeginGroup("Fade"))
                    {
                        auto& fade = *m_Data.Fade;
                        changed |= PropertyGrid::Color3("Color", fade.Color);
                        drawCurve(fade.Curve, 1, {});
                        auto& key = fade.Curve.Keys[s.Item];
                        time("Time", key.Time);
                        curveKey(key, 1);
                        key.Value.x = std::clamp(key.Value.x, 0.f, 1.f);
                        PropertyGrid::EndGroup();
                    }
                    break;
                case RowKind::Warp:
                    if (PropertyGrid::BeginGroup("Time warp"))
                    {
                        auto& key = m_Data.Warp.Keys[s.Item];
                        time("Time", key.Time);
                        curveKey(key, 1);
                        PropertyGrid::EndGroup();
                    }
                    break;
                case RowKind::Subsequence: {
                    auto& section = m_Data.Subsequences[s.Track];
                    if (PropertyGrid::BeginGroup("Timing##sequence"))
                    {
                        time("Start", section.Start);
                        time("End", section.End);
                        auto scalar = [&](const char* name, double& value) {
                            float v = float(value);
                            if (PropertyGrid::Float(name, v, .01f, 0, 36000, "%.3f"))
                                value = v, changed = true;
                        };
                        scalar("Trim in", section.TrimIn);
                        scalar("Trim out", section.TrimOut);
                        scalar("Rate", section.Rate);
                        if (PropertyGrid::Row("Loops (0 = fill)"))
                        {
                            int loops = int(section.Loops);
                            if (ImGui::InputInt("##loops", &loops))
                                section.Loops = unsigned(std::max(0, loops)), changed = true;
                        }
                        changed |= PropertyGrid::Checkbox("Hold", section.Hold);
                        PropertyGrid::EndGroup();
                    }
                    if (PropertyGrid::BeginGroup("Bindings##sequence"))
                    {
                        if (auto asset = ChildAsset(section.Child))
                        {
                            ImGui::PushID(int(s.Track));
                            for (auto& binding : asset->GetData().Bindings)
                            {
                                ImGui::PushID(binding.ID.c_str());
                                auto&       key     = binding.ID;
                                auto        host    = section.Bindings.find(key);
                                auto        entity  = section.Entities.find(key);
                                auto        pending = ImGui::GetID("pendingEntity");
                                auto*       storage = ImGui::GetStateStorage();
                                bool        direct  = entity != section.Entities.end() ||
                                                      (host == section.Bindings.end() && storage->GetBool(pending));
                                std::string current = direct                         ? "Entity" :
                                                      host == section.Bindings.end() ? "Inherit" :
                                                                                       host->second;
                                for (auto& b : m_Data.Bindings)
                                    if (host != section.Bindings.end() && host->second == b.ID)
                                        current = b.Name;
                                if (PropertyGrid::Row((binding.Name + " override").c_str()) &&
                                    ImGui::BeginCombo("##binding", current.c_str()))
                                {
                                    if (ImGui::Selectable("Inherit", !direct && host == section.Bindings.end()))
                                    {
                                        section.Bindings.erase(key);
                                        section.Entities.erase(key);
                                        storage->SetBool(pending, false);
                                        direct  = false;
                                        changed = true;
                                    }
                                    if (ImGui::Selectable("Entity", direct))
                                    {
                                        section.Bindings.erase(key);
                                        storage->SetBool(pending, true);
                                        direct  = true;
                                        changed = true;
                                    }
                                    for (auto& b : m_Data.Bindings)
                                        if (ImGui::Selectable(b.Name.c_str()))
                                        {
                                            section.Bindings[key] = b.ID;
                                            section.Entities.erase(key);
                                            storage->SetBool(pending, false);
                                            direct  = false;
                                            changed = true;
                                        }
                                    ImGui::EndCombo();
                                }
                                if (direct)
                                {
                                    uint64_t id = section.Entities.count(key) ? uint64_t(section.Entities.at(key)) : 0;
                                    if (ComponentEditors::EntityField(
                                            "Entity", id, GetScene(), {}, "(none)"))
                                    {
                                        if (id)
                                            section.Entities[key] = id;
                                        else
                                            section.Entities.erase(key);
                                        storage->SetBool(pending, !id);
                                        changed = true;
                                    }
                                }
                                ImGui::PopID();
                            }
                            ImGui::PopID();
                        }
                        PropertyGrid::EndGroup();
                    }
                    if (PropertyGrid::BeginGroup("Time warp##sequence"))
                    {
                        if (PropertyGrid::Row("Keys") && ImGui::Button("Add key"))
                        {
                            auto length = std::max(0., section.End - section.Start);
                            if (section.Warp.Keys.empty())
                            {
                                SetKey(section.Warp, 0, glm::vec4(0));
                                SetKey(section.Warp, length, glm::vec4(float(length)));
                            }
                            auto t = std::clamp(TimelineMap(m_Data.Warp, m_Time) - section.Start, 0., length);
                            SetKey(section.Warp, t, glm::vec4(float(TimelineMap(section.Warp, t))));
                            changed = true;
                        }
                        for (size_t i = 0; i < section.Warp.Keys.size(); ++i)
                        {
                            ImGui::PushID(int(i));
                            auto& key = section.Warp.Keys[i];
                            time("Time", key.Time);
                            curveKey(key, 1);
                            bool remove = PropertyGrid::Row("Key") && ImGui::Button("Remove");
                            ImGui::PopID();
                            if (remove)
                            {
                                section.Warp.Keys.erase(section.Warp.Keys.begin() + i);
                                changed = true;
                                break;
                            }
                        }
                        PropertyGrid::EndGroup();
                    }
                    break;
                }
                case RowKind::Transform: {
                    auto& track = m_Data.Transforms[s.Track];
                    if (PropertyGrid::BeginGroup("Transform key"))
                    {
                        double t = s.Time;
                        time("Time", t);
                        if (t != s.Time)
                        {
                            for (auto* curve : {&track.Position, &track.Rotation, &track.Scale})
                                if (auto* key = KeyAt(*curve, s.Time))
                                    key->Time = t, SortKeys(*curve);
                            s.Time = t;
                        }
                        changed |= PropertyGrid::Checkbox("Relative", track.Relative);
                        const char*    names[] {"Position", "Rotation", "Scale"};
                        TimelineCurve* curves[] {&track.Position, &track.Rotation, &track.Scale};
                        for (int i = 0; i < 3; ++i)
                            if (auto* key = KeyAt(*curves[i], s.Time))
                            {
                                ImGui::PushID(i);
                                PropertyGrid::Text(names[i], "", true);
                                curveKey(*key, 3, i == 1);
                                ImGui::PopID();
                            }
                        PropertyGrid::EndGroup();
                    }
                    break;
                }
                case RowKind::Property:
                    if (PropertyGrid::BeginGroup(m_Data.Properties[s.Track].Path.c_str()))
                    {
                        auto& track = m_Data.Properties[s.Track];
                        if (!track.FieldType.empty())
                            drawCurve(track.Curve, FieldWidth(track.FieldType), track.FieldType);
                        auto& key   = track.Curve.Keys[s.Item];
                        time("Time", key.Time);
                        int components = 4;
                        if (const auto names = MaterialParameterPath(track.Path); names && GetScene())
                            if (const auto* p = GetScene()->FindMaterialParameter(names->first, names->second);
                                p && p->Type == MaterialParameterType::Scalar)
                                components = 1;
                        if (track.Path == "Transform.SortingLayer" || track.Path == "Line.SortingLayer" ||
                            track.Path == "Trail.SortingLayer")
                        {
                            const auto& sorting = KansFileSystem::Sorting();
                            const auto  id      = uint32_t(key.Value.x) | (uint32_t(key.Value.y) << 16);
                            if (PropertyGrid::Row("Layer") &&
                                ImGui::BeginCombo("##SortingLayer", sorting.Layers[sorting.Rank(id)].Name.c_str()))
                            {
                                for (const auto& layer : sorting.Layers)
                                    if (ImGui::Selectable(layer.Name.c_str(), layer.ID == id))
                                    {
                                        key.Value.x = float(layer.ID & 65535u);
                                        key.Value.y = float(layer.ID >> 16);
                                        changed     = true;
                                    }
                                ImGui::EndCombo();
                            }
                        }
                        else if (track.Path == "Transform.MaskInteraction" || track.Path == "Line.MaskInteraction" ||
                                 track.Path == "Trail.MaskInteraction")
                        {
                            const char* choices[] = {"None", "Visible inside", "Visible outside"};
                            int         choice    = int(key.Value.x);
                            if (PropertyGrid::Combo("Mask", choices, 3, choice))
                                key.Value.x = float(choice), changed = true;
                        }
                        else if (track.Path == "Transform.SortingOrder" || track.Path == "Line.SortingOrder" ||
                                 track.Path == "Trail.SortingOrder")
                        {
                            int order = int(std::clamp(double(key.Value.x), double(INT32_MIN), double(INT32_MAX)));
                            if (PropertyGrid::Row("Order") && ImGui::InputInt("##Order", &order))
                                key.Value.x = float(order), changed = true;
                        }
                        else if (key.Sprite && track.Path == "Camera.Output")
                            changed |= AssetCombo("Texture", AssetType::Texture, *key.Sprite);
                        else if (key.Sprite)
                            changed |= AssetCombo("Sprite", AssetType::Sprite, *key.Sprite);
                        else if (track.FieldType == "bool")
                        {
                            bool value = key.Value.x != 0;
                            if (PropertyGrid::Checkbox("Value", value))
                                key.Value.x = value ? 1.f : 0.f, changed = true;
                        }
                        else if (track.FieldType == "int")
                        {
                            int value = int(key.Value.x);
                            if (PropertyGrid::Int("Value", value, -16777216, 16777216))
                                key.Value.x = float(value), changed = true;
                        }
                        else
                            curveKey(key,
                                     track.FieldType.empty() ? components : FieldWidth(track.FieldType),
                                     IsAngle(track.Path));
                        PropertyGrid::EndGroup();
                    }
                    break;
                case RowKind::Animation: {
                    auto& clip    = m_Data.Animations[s.Track].Clips[s.Item];
                    auto  seconds = [&](const char* name, double& value) {
                        float v = float(value);
                        if (PropertyGrid::Float(name, v, .01f, 0, 100, "%.3f s"))
                            value = v, changed = true;
                    };
                    if (m_Data.Animations[s.Track].Sprites)
                    {
                        if (PropertyGrid::BeginGroup("Sprite Animation"))
                        {
                            changed |= AssetCombo("Asset", AssetType::SpriteAnimation, clip.Clip);
                            changed |= PropertyGrid::InputText("Animation", clip.Movement);
                            time("Start", clip.Start);
                            time("End", clip.End);
                            seconds("Offset", clip.ClipIn);
                            float speed = float(clip.Speed);
                            if (PropertyGrid::Float("Speed", speed, .01f, .01f, 100, "%.2fx"))
                            {
                                clip.Speed = speed;
                                changed    = true;
                            }
                            changed |= PropertyGrid::Checkbox("Loop", clip.Loop);
                            PropertyGrid::EndGroup();
                        }
                        break;
                    }
                    if (PropertyGrid::BeginGroup("Timing##clip"))
                    {
                        changed |= AssetCombo("Clip", AssetType::AnimationClip, clip.Clip);
                        changed |= AssetCombo("Retarget profile", AssetType::RetargetProfile, clip.RetargetProfile);
                        time("Start", clip.Start);
                        time("End", clip.End);
                        seconds("Clip in", clip.ClipIn);
                        seconds("Clip out", clip.ClipOut);
                        float speed = float(clip.Speed);
                        if (PropertyGrid::Float("Speed", speed, .01f, .01f, 100, "%.2fx"))
                            clip.Speed = std::max(.01f, speed), changed = true;
                        if (PropertyGrid::Row("Slot"))
                        {
                            ImGui::SetNextItemWidth(-FLT_MIN);
                            changed |= ImGui::InputTextWithHint("##slot", "Timeline", &m_Data.Animations[s.Track].Slot);
                        }
                        PropertyGrid::EndGroup();
                    }
                    if (PropertyGrid::BeginGroup("Blending"))
                    {
                        changed |= PropertyGrid::Float("Weight", clip.Weight, .01f, 0, 1, "%.2f");
                        changed |= PropertyGrid::Checkbox("Additive", clip.Additive);
                        if (clip.Additive)
                            time("Reference", clip.ReferenceTime);
                        seconds("Blend in", clip.BlendIn);
                        seconds("Blend out", clip.BlendOut);
                        PropertyGrid::EndGroup();
                    }
                    auto&                    binding = m_Data.Animations[s.Track].Binding;
                    auto                     entity  = BoundEntity(binding);
                    Ref<const SkeletonAsset> skeleton;
                    if (entity && entity.HasComponent<AnimatorComponent>())
                        skeleton = entity.GetComponent<AnimatorComponent>().SkeletonSource;
                    if (!skeleton && entity && entity.HasComponent<ModelPoseComponent>())
                        skeleton = entity.GetComponent<ModelPoseComponent>().SkeletonSource;
                    if (!skeleton && m_Assets)
                        for (auto& b : m_Data.Bindings)
                            if (b.ID == binding)
                            {
                                auto id = b.Skeleton;
                                if (entity && entity.HasComponent<AnimatorComponent>())
                                    id = entity.GetComponent<AnimatorComponent>().Skeleton;
                                if (id.IsValid())
                                    if (auto loaded = m_Assets->Request<SkeletonAsset>(id); loaded.IsReady())
                                        skeleton = loaded.Asset;
                            }
                    changed |= DrawJointMask(clip, skeleton ? skeleton.get() : nullptr);
                    break;
                }
                case RowKind::Space:
                    if (PropertyGrid::BeginGroup("Space switch"))
                    {
                        auto& key = m_Data.Spaces[s.Track].Keys[s.Item];
                        time("Transition", key.Transition);
                        PropertyGrid::BeginFree();
                        auto index = SpaceIndex(BoundEntity(m_Data.Spaces[s.Track].Binding), key.SourceID);
                        if (!index)
                            ImGui::TextColored(EditorTheme::Colors().Warning, "Missing source");
                        else if (ImGui::Button("Recompute compensation"))
                            RecordSpace(s.Track, key.Time, uint32_t(*index));
                        PropertyGrid::EndFree();
                        PropertyGrid::EndGroup();
                    }
                    break;
                case RowKind::Activation:
                    if (PropertyGrid::BeginGroup("Active range"))
                    {
                        auto& range = m_Data.Activations[s.Track].Ranges[s.Item];
                        time("Start", range.Start);
                        time("End", range.End);
                        PropertyGrid::EndGroup();
                    }
                    break;
                case RowKind::Particle:
                    if (PropertyGrid::BeginGroup("Particle section"))
                    {
                        // Start and End stay between the neighbouring sections, as a drag does; an edit the
                        // neighbours block changes nothing (no undo step).
                        using Edge          = TimelineParticleEditing::Edge;
                        const auto original = m_Data.Particles[s.Track].Sections[s.Item];
                        float      start = float(original.Start), end = float(original.End);
                        if (PropertyGrid::Float("Start", start, 0.01f, 0.0f, float(m_Data.Length), "%.3f s"))
                            changed |= TimelineParticleEditing::DragSection(
                                m_Data, s.Track, s.Item, original, Edge::Start, double(start));
                        if (PropertyGrid::Float("End", end, 0.01f, 0.0f, float(m_Data.Length), "%.3f s"))
                            changed |= TimelineParticleEditing::DragSection(m_Data,
                                                                            s.Track,
                                                                            s.Item,
                                                                            m_Data.Particles[s.Track].Sections[s.Item],
                                                                            Edge::End,
                                                                            double(end));
                        const char* onEnd[] {"Finish", "Kill"};
                        int         index = int(original.OnEnd);
                        if (PropertyGrid::Combo("On end", onEnd, 2, index))
                            changed |= TimelineParticleEditing::SetOnEnd(
                                m_Data, s.Track, s.Item, TimelineParticleOnEnd(index));
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip(
                                "Finish: stop emitting and let live particles end.\nKill: remove them at the end.");
                        PropertyGrid::EndGroup();
                    }
                    break;
                case RowKind::Events:
                    if (PropertyGrid::BeginGroup("Event"))
                    {
                        auto& e = m_Data.Events[s.Item];
                        time("Time", e.Time);
                        const auto text = [&](const char* label, std::string& value, const char* hint) {
                            if (PropertyGrid::Row(label))
                            {
                                ImGui::SetNextItemWidth(-FLT_MIN);
                                changed |= ImGui::InputTextWithHint((std::string("##") + label).c_str(), hint, &value);
                            }
                        };
                        text("Name", e.Name, "");
                        text("Payload", e.Payload, "string passed along");
                        text("Binding", e.Binding, "binding ID (optional)");
                        text("Method", e.Method, "void Method(string) on its script");
                        PropertyGrid::EndGroup();
                    }
                    break;
                case RowKind::Audio:
                    DrawAudioInspector();
                    break;
                case RowKind::Cuts:
                    if (PropertyGrid::BeginGroup("Camera cut"))
                    {
                        auto& cut = m_Data.CameraCuts[s.Item];
                        time("Start", cut.Start);
                        time("End", cut.End);
                        if (PropertyGrid::Row("Camera"))
                        {
                            ImGui::SetNextItemWidth(-FLT_MIN);
                            if (ImGui::BeginCombo("##camera", cut.Binding.c_str()))
                            {
                                for (const auto& b : m_Data.Bindings)
                                    if (ImGui::Selectable(b.Name.c_str(), b.ID == cut.Binding))
                                        cut.Binding = b.ID, changed = true;
                                ImGui::EndCombo();
                            }
                        }
                        PropertyGrid::EndGroup();
                    }
                    break;
                default:
                    break;
            }
        if (s.Valid())
        {
            ImGui::Spacing();
            if (ImGui::Button(ICON_FA_TRASH "  Delete", {-FLT_MIN, 0}))
                DeleteSelection();
        }
        if (changed)
        {
            Changed();
            if (s.Kind == RowKind::Warp || s.Kind == RowKind::Subsequence)
            {
                auto valid = ValidateTimeline(m_Data);
                m_Status   = valid.index() ? std::get<AssetError>(valid).Message : "";
            }
        }
    }

    void TimelinePanel::DeleteSelection()
    {
        if (!m_Items.empty())
        {
            EditSelection(Operation::Delete);
            return;
        }
        auto& s = m_Selected;
        if (!s.Valid())
            return;
        switch (s.Kind)
        {
            case RowKind::Transform: {
                auto& track = m_Data.Transforms[s.Track];
                for (auto* curve : {&track.Position, &track.Rotation, &track.Scale})
                    curve->Keys.erase(std::remove_if(curve->Keys.begin(),
                                                     curve->Keys.end(),
                                                     [&](const auto& k) { return std::abs(k.Time - s.Time) < 1e-6; }),
                                      curve->Keys.end());
                break;
            }
            case RowKind::Warp:
                m_Data.Warp.Keys.erase(m_Data.Warp.Keys.begin() + s.Item);
                break;
            case RowKind::Subsequence:
                m_Data.Subsequences.erase(m_Data.Subsequences.begin() + s.Track);
                break;
            case RowKind::Pattern: {
                auto& clips = m_Data.Patterns[s.Track].Clips;
                if (s.Item < clips.size())
                    clips.erase(clips.begin() + s.Item);
                break;
            }
            case RowKind::Fade:
                m_Data.Fade->Curve.Keys.erase(m_Data.Fade->Curve.Keys.begin() + s.Item);
                break;
            case RowKind::Property:
                m_Data.Properties[s.Track].Curve.Keys.erase(m_Data.Properties[s.Track].Curve.Keys.begin() +
                                                            long(s.Item));
                break;
            case RowKind::Animation:
                m_Data.Animations[s.Track].Clips.erase(m_Data.Animations[s.Track].Clips.begin() + long(s.Item));
                break;
            case RowKind::Space:
                m_Data.Spaces[s.Track].Keys.erase(m_Data.Spaces[s.Track].Keys.begin() + long(s.Item));
                break;
            case RowKind::Activation:
                m_Data.Activations[s.Track].Ranges.erase(m_Data.Activations[s.Track].Ranges.begin() + long(s.Item));
                break;
            case RowKind::Particle:
                TimelineParticleEditing::DeleteSection(m_Data, s.Track, s.Item);
                break;
            case RowKind::Events:
                m_Data.Events.erase(m_Data.Events.begin() + long(s.Item));
                break;
            case RowKind::Cuts:
                m_Data.CameraCuts.erase(m_Data.CameraCuts.begin() + long(s.Item));
                break;
            case RowKind::Audio:
                if (s.Track >= m_Data.Audio.size())
                    break;
                if (s.Item < m_Data.Audio[s.Track].Clips.size())
                    m_Data.Audio[s.Track].Clips.erase(m_Data.Audio[s.Track].Clips.begin() + long(s.Item));
                else
                    m_Data.Audio.erase(m_Data.Audio.begin() + long(s.Track));
                break;
            default:
                break;
        }
        s = {};
        m_AudioError.clear();
        Changed();
    }

    bool TimelinePanel::BusCombo(std::string& bus)
    {
        // The active layout's buses (as the Audio Source card lists them); a name the layout does not
        // have is kept, in the warning colour.
        static const AudioBusLayout fallback = AudioBusLayout::Default();
        const auto& buses = m_Engine && !m_Engine->GetBuses().empty() ? m_Engine->GetBuses() : fallback.Buses;
        const bool  known = std::any_of(buses.begin(), buses.end(), [&](const auto& b) { return b.Name == bus; });
        if (!known)
            ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().Warning);
        char preview[160];
        std::snprintf(preview,
                      sizeof(preview),
                      known ? "%s" : ICON_FA_TRIANGLE_EXCLAMATION " %s (missing)",
                      bus.empty() ? MasterAudioBus : bus.c_str());
        ImGui::SetNextItemWidth(-FLT_MIN);
        const bool open = ImGui::BeginCombo("##bus", preview);
        if (!known)
            ImGui::PopStyleColor();
        bool changed = false;
        if (open)
        {
            for (const auto& entry : AudioMixerEditing::TreeOrder(AudioBusLayout {buses}))
            {
                const auto& name = buses[entry.Index].Name;
                ImGui::Indent(EditorTheme::Px(10.0f) * float(entry.Depth) + 1.0f);
                if (ImGui::Selectable(name.c_str(), name == bus) && name != bus)
                    bus = name, changed = true;
                ImGui::Unindent(EditorTheme::Px(10.0f) * float(entry.Depth) + 1.0f);
            }
            ImGui::EndCombo();
        }
        return changed;
    }

    void TimelinePanel::DrawAudioInspector()
    {
        auto& s = m_Selected;
        if (s.Track >= m_Data.Audio.size())
        {
            s = {};
            return;
        }
        const char* curves[] {"Linear", "Equal power", "S-curve"};
        // Edits apply to a copy; one that does not validate (an overlap, a range outside the
        // timeline) is not applied and its reason shows below.
        if (s.Item < m_Data.Audio[s.Track].Clips.size() && PropertyGrid::BeginGroup("Audio clip"))
        {
            auto       clip    = m_Data.Audio[s.Track].Clips[s.Item];
            bool       edit    = false;
            const auto seconds = [&](const char* label, double& value, const char* format = "%.3f s") {
                float v = float(value);
                if (PropertyGrid::Float(label, v, 0.01f, 0.0f, 36000.0f, format))
                    value = double(v), edit = true;
            };
            edit |= AssetCombo("Clip", AssetType::AudioClip, clip.Clip);
            seconds("Start", clip.Start);
            seconds("End", clip.End);
            seconds("Clip in", clip.ClipIn);
            edit |= PropertyGrid::Checkbox("Pitch follows rate", clip.PitchFollowsRate);
            float volume = clip.VolumeDb;
            if (PropertyGrid::Float("Volume", volume, 0.1f, -80.0f, 24.0f, "%.1f dB"))
                clip.VolumeDb = volume, edit = true;
            seconds("Fade in", clip.FadeIn.Length);
            int in = int(clip.FadeIn.Curve), out = int(clip.FadeOut.Curve);
            if (PropertyGrid::Combo("Fade in curve", curves, 3, in))
                clip.FadeIn.Curve = AudioFadeCurve(in), edit = true;
            seconds("Fade out", clip.FadeOut.Length);
            if (PropertyGrid::Combo("Fade out curve", curves, 3, out))
                clip.FadeOut.Curve = AudioFadeCurve(out), edit = true;
            if (edit)
            {
                size_t index = s.Item;
                if (auto error = TimelineAudioEditing::SetClip(m_Data, s.Track, index, clip))
                    m_AudioError = *error;
                else
                {
                    s.Item = index;
                    m_AudioError.clear();
                    Changed();
                }
            }
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Audio track"))
        {
            auto settings = m_Data.Audio[s.Track];
            bool edit     = false;
            if (PropertyGrid::Row("Bus", "The mixer bus the track plays through"))
                edit |= BusCombo(settings.Bus);
            edit |= PropertyGrid::Checkbox("Mute", settings.Mute);
            if (PropertyGrid::Row("Binding", "2D, or the bound entity the track plays from"))
            {
                std::string current = "(2D)";
                for (const auto& b : m_Data.Bindings)
                    if (b.ID == settings.Binding)
                        current = b.Name;
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::BeginCombo("##binding", current.c_str()))
                {
                    if (ImGui::Selectable("(2D)", settings.Binding.empty()) && !settings.Binding.empty())
                        settings.Binding.clear(), edit = true;
                    for (const auto& b : m_Data.Bindings)
                        if (ImGui::Selectable(b.Name.c_str(), b.ID == settings.Binding) && b.ID != settings.Binding)
                            settings.Binding = b.ID, edit = true;
                    ImGui::EndCombo();
                }
            }
            PropertyGrid::Text("Clips", std::to_string(settings.Clips.size()), true);
            if (edit)
            {
                if (auto error = TimelineAudioEditing::SetTrack(m_Data, s.Track, settings))
                    m_AudioError = *error;
                else
                {
                    m_AudioError.clear();
                    Changed();
                }
            }
            PropertyGrid::EndGroup();
        }
        if (!m_AudioError.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().Danger);
            ImGui::TextWrapped(ICON_FA_TRIANGLE_EXCLAMATION "  %s", m_AudioError.c_str());
            ImGui::PopStyleColor();
        }
    }
} // namespace Kans
