#include "TimelinePanel.h"
#include <exception>
#include <iterator>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>
#include "Kans3D/Renderer/View/Sorting.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include <imgui_internal.h>
#include <algorithm>
#include <sstream>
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
#include "Kans3D/Timeline/TimelinePatternPhase.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "Kans3D/Timeline/TimelineProperty.h"
#include "KansEditorCore/Timeline/TimelineScriptFields.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Scene/EntityNames.h"
#include "TimelineFieldPreview.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Widgets/TimelineKeys.h"
#include "TimelinePanelControls.h"

namespace Kans
{
    using namespace TimelineControls;

    namespace TimelineControls
    {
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
    } // namespace TimelineControls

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
} // namespace Kans

namespace Kans::TimelineControls
{
    std::optional<size_t> SpaceIndex(Entity e, UUID id)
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
} // namespace Kans::TimelineControls

namespace Kans
{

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
} // namespace Kans
