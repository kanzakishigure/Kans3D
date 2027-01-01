#include "TimelinePanel.h"
#include <cstdio>
#include <optional>
#include <set>
#include <utility>
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include <imgui_internal.h>
#include <algorithm>
#include <misc/cpp/imgui_stdlib.h>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/AudioClipData.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Scene/Components/Components.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Timeline/TimelineAudioPlayer.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "Kans3D/Timeline/TimelineProperty.h"
#include "KansEditorCore/Audio/AudioMixerEditing.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Scene/EntityNames.h"
#include "TimelineFieldPreview.h"
#include "UI/Fields/AssetChoiceRow.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/PropertyGrid.h"
#include "UI/Widgets/TimelineKeys.h"
#include "TimelinePanelControls.h"

namespace Kans
{
    using namespace TimelineControls;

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
