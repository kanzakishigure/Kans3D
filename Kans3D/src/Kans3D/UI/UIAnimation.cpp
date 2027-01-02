#include "kspch.h"
#include "UIInstance.h"

namespace Kans
{
    namespace
    {
        constexpr auto Running = [](const auto& play) { return play.Time < play.Clip->Length; };

        template<typename Visitor>
        void VisitPlacements(const std::vector<UIRuntimeWidget>& nodes, const Visitor& visit)
        {
            for (const auto& node : nodes)
            {
                if (node.Data.Type == UIWidgetType::UIInstance)
                    visit(node.Key + ':' + UIProperty<std::string>(node.Data, "UI", "") + ':', node.Data.Visible);
                if (node.Data.Visible)
                    VisitPlacements(node.Children, visit);
            }
        }
    } // namespace

    std::string UIInstance::AnimationScope(const std::string& placement) const
    {
        if (placement.empty())
            return {};
        const auto* w = Find(placement);
        if (!w || w->Data.Type != UIWidgetType::UIInstance)
            return ":";
        return w->Key + ':' + UIProperty<std::string>(w->Data, "UI", "") + ':';
    }

    void UIInstance::RebindAnimations()
    {
        m_AnimationPaths.clear();
        if (m_Placements.empty() && m_Playbacks.empty())
            return;
        std::vector<size_t> path;
        auto                index = [&](auto&& self, auto& nodes) -> void {
            for (size_t i = 0; i < nodes.size(); ++i)
            {
                auto& w = nodes[i];
                path.push_back(i);
                m_AnimationPaths.emplace(w.Key, path);
                w.Pose.reset();
                self(self, w.Children);
                path.pop_back();
            }
        };
        index(index, m_Widgets);
        auto old = std::move(m_Playbacks);
        m_Playbacks.clear();
        for (const auto& previous : old)
        {
            if (!previous.StateOwner.empty() && !m_AnimationPaths.count(previous.StateOwner))
                continue;
            auto source = m_Placements.find(previous.Scope);
            if (source == m_Placements.end())
                continue;
            for (const auto& clip : source->second->GetData().Animations)
            {
                if (clip.Name != previous.Clip->Name)
                    continue;
                Playback play {previous.Scope,
                               previous.StateOwner,
                               source->second,
                               &clip,
                               std::min(clip.Length, previous.Time),
                               {}};
                for (const auto& binding : previous.Bindings)
                {
                    const auto& track = previous.Clip->Tracks[binding.Track];
                    auto        found = m_AnimationPaths.find(play.Scope + std::to_string(track.WidgetID));
                    if (found == m_AnimationPaths.end())
                        continue;
                    for (size_t i = 0; i < clip.Tracks.size(); ++i)
                        if (clip.Tracks[i].WidgetID == track.WidgetID && clip.Tracks[i].Property == track.Property &&
                            !clip.Tracks[i].Curve.Keys.empty())
                            play.Bindings.push_back({i, found->second, {}});
                }
                if (!play.Bindings.empty() || previous.Bindings.empty())
                {
                    play.Completed = previous.Completed;
                    Sample(play);
                    m_Playbacks.push_back(std::move(play));
                }
            }
        }
        std::partition(m_Playbacks.begin(), m_Playbacks.end(), Running);
    }

    bool UIInstance::PlayAnimation(const std::string& name, const std::string& placement)
    {
        if (!placement.empty())
        {
            const auto* wrapper = Find(placement);
            if (!wrapper || !wrapper->Data.Visible || !wrapper->Visible)
                return false;
        }
        return m_Shown && StartAnimation(name, AnimationScope(placement));
    }

    bool UIInstance::StartAnimation(const std::string& name, const std::string& scope, const std::string& owner)
    {
        auto source = m_Placements.find(scope);
        if (source == m_Placements.end())
            return false;
        const auto& clips = source->second->GetData().Animations;
        auto        clip  = std::find_if(clips.begin(), clips.end(), [&](const auto& c) { return c.Name == name; });
        if (clip == clips.end())
            return false;
        Playback                                   play {scope, owner, source->second, &*clip, 0, {}};
        std::set<std::pair<uint64_t, std::string>> claimed;
        for (size_t i = 0; i < clip->Tracks.size(); ++i)
        {
            const auto& track = clip->Tracks[i];
            if (track.Curve.Keys.empty())
                continue;
            auto found = m_AnimationPaths.find(scope + std::to_string(track.WidgetID));
            if (found == m_AnimationPaths.end())
                continue;
            claimed.emplace(track.WidgetID, track.Property);
            play.Bindings.push_back({i, found->second, {}});
        }
        auto overlaps = [&](const Playback& other, const AnimationBinding& binding) {
            const auto& track = other.Clip->Tracks[binding.Track];
            return claimed.count({track.WidgetID, track.Property}) != 0;
        };
        auto displaced = [&](const Playback& other) {
            return other.Scope == scope &&
                   (other.Clip == play.Clip ||
                    (!other.Bindings.empty() && std::all_of(other.Bindings.begin(),
                                                            other.Bindings.end(),
                                                            [&](const auto& b) { return overlaps(other, b); })));
        };
        if (m_Playbacks.size() >= 64 &&
            std::count_if(m_Playbacks.begin(), m_Playbacks.end(), [&](const Playback& other) {
                return Running(other) && !displaced(other);
            }) >= 64)
        {
            if (Log::GetCoreLogger())
                CORE_WARN("Cannot play {}. This UI already has 64 animations.", name);
            return false;
        }
        m_Playbacks.erase(std::remove_if(m_Playbacks.begin(), m_Playbacks.end(), displaced), m_Playbacks.end());
        for (auto& other : m_Playbacks)
            if (other.Scope == scope)
                other.Bindings.erase(std::remove_if(other.Bindings.begin(),
                                                    other.Bindings.end(),
                                                    [&](const auto& b) { return overlaps(other, b); }),
                                     other.Bindings.end());
        Sample(play);
        m_Playbacks.insert(m_Playbacks.begin(), std::move(play));
        return true;
    }

    bool UIInstance::StopAnimation(const std::string& name, const std::string& placement)
    {
        const auto scope = AnimationScope(placement);
        for (auto it = m_Playbacks.begin(); it != m_Playbacks.end(); ++it)
            if (it->Scope == scope && it->Clip->Name == name)
            {
                Sample(*it, true);
                m_Playbacks.erase(it);
                return true;
            }
        return false;
    }

    bool UIInstance::IsAnimationPlaying(const std::string& name, const std::string& placement) const
    {
        const auto scope = AnimationScope(placement);
        for (const auto& play : m_Playbacks)
            if (play.Scope == scope && play.Clip->Name == name)
                return play.Time < play.Clip->Length;
        return false;
    }

    std::shared_ptr<bool> UIInstance::WatchAnimation(const std::string& name, const std::string& placement)
    {
        const auto scope = AnimationScope(placement);
        for (auto& play : m_Playbacks)
            if (play.Scope == scope && play.Clip->Name == name)
            {
                if (!play.Completed)
                    play.Completed = std::make_shared<bool>(play.Time >= play.Clip->Length);
                return play.Completed;
            }
        return {};
    }

    void UIInstance::AdvanceAnimations(double seconds)
    {
        if (!(seconds > 0))
            return;
        // Running playbacks precede held poses. A finished surface needs no key or widget visits.
        bool finished = false, closedPlacement = false;
        auto end = m_Playbacks.begin();
        for (; end != m_Playbacks.end() && Running(*end); ++end)
        {
            auto& play = *end;
            play.Time  = std::min(play.Clip->Length, play.Time + seconds);
            // Accumulated fractional steps can land a few ULPs below the endpoint.
            if (play.Clip->Length - play.Time <= play.Clip->Length * 1e-12)
                play.Time = play.Clip->Length;
            Sample(play);
            finished |= !Running(play);
            closedPlacement |=
                !Running(play) && !play.Scope.empty() && play.Clip->Name == play.Source->GetData().OnClose;
        }
        if (finished)
            std::partition(m_Playbacks.begin(), end, Running);
        if (closedPlacement)
            VisitPlacements(m_Widgets, [&](const std::string& scope, bool visible) {
                if (visible || std::any_of(m_Playbacks.begin(), m_Playbacks.end(), [&](const Playback& play) {
                        return play.Scope == scope && Running(play) &&
                               play.Clip->Name == play.Source->GetData().OnClose;
                    }))
                    return;
                for (auto it = m_Playbacks.begin(); it != m_Playbacks.end();)
                    if (it->Scope == scope)
                    {
                        Sample(*it, true);
                        it = m_Playbacks.erase(it);
                    }
                    else
                        ++it;
            });
        if (m_Closing && !IsAnimationPlaying(Data()->OnClose))
        {
            for (auto& play : m_Playbacks)
                Sample(play, true);
            m_Playbacks.clear();
            m_Closing = false;
        }
    }

    void UIInstance::SuspendSurface()
    {
        m_OpenWait.reset();
        m_Shown = m_Closing = false;
        for (auto& play : m_Playbacks)
            Sample(play, true);
        m_Playbacks.clear();
    }

    std::shared_ptr<bool> UIInstance::WatchOpen()
    {
        if (!m_Shown || !m_Unavailable.IsValid() || Data())
            return {};
        if (!m_OpenWait)
            m_OpenWait = std::make_shared<bool>(false);
        return m_OpenWait;
    }

    bool UIInstance::SetSurfaceVisible(bool visible)
    {
        if (visible != m_Shown)
        {
            m_OpenWait.reset();
            m_Shown   = visible;
            m_Closing = false;
            if (!visible && Data() && !Data()->OnClose.empty())
                m_Closing = StartAnimation(Data()->OnClose, {});
            if (!m_Closing)
            {
                for (auto& play : m_Playbacks)
                    Sample(play, true);
                m_Playbacks.clear();
                if (visible && !m_Placements.empty())
                {
                    auto open = [&](const std::string& scope, bool shown) {
                        auto source = m_Placements.find(scope);
                        if (shown && source != m_Placements.end() && !source->second->GetData().OnOpen.empty())
                            StartAnimation(source->second->GetData().OnOpen, scope);
                    };
                    open({}, true);
                    if (!m_Sources.empty())
                        VisitPlacements(m_Widgets, open);
                }
            }
        }
        return m_Shown || m_Closing;
    }

    void UIInstance::StateAnimation(const UIRuntimeWidget& w)
    {
        for (auto it = m_Playbacks.begin(); it != m_Playbacks.end();)
            if (it->StateOwner == w.Key)
            {
                Sample(*it, true);
                it = m_Playbacks.erase(it);
            }
            else
                ++it;
        if (!w.Visible)
            return;
        const YAML::Node states = w.Data.Properties["States"];
        if (states && states[w.VisualState] && states[w.VisualState]["Animation"])
        {
            const auto prefix = w.Key.find_last_of(':');
            StartAnimation(states[w.VisualState]["Animation"].as<std::string>(), w.Key.substr(0, prefix + 1), w.Key);
        }
    }

    void UIInstance::Sample(Playback& play, bool release)
    {
        if (!release && play.Completed && play.Time >= play.Clip->Length)
            *play.Completed = true;
        for (auto& binding : play.Bindings)
        {
            const auto&              track = play.Clip->Tracks[binding.Track];
            std::optional<glm::vec4> value;
            if (!release)
                value = track.Curve.Sample(play.Time);
            if (value != binding.Last)
                ApplySample(binding, track, value);
        }
    }

    void UIInstance::ReleaseHeld(const UIRuntimeWidget& w, const std::string& property)
    {
        if (!w.Pose)
            return;
        for (auto it = m_Playbacks.begin(); it != m_Playbacks.end();)
        {
            if (it->Time < it->Clip->Length || it->Bindings.empty())
            {
                ++it;
                continue;
            }
            auto& bindings = it->Bindings;
            bindings.erase(
                std::remove_if(bindings.begin(),
                               bindings.end(),
                               [&](auto& b) {
                                   const auto& track = it->Clip->Tracks[b.Track];
                                   if (it->Scope + std::to_string(track.WidgetID) != w.Key ||
                                       !(track.Property == property ||
                                         (property == "Rect" && track.Property.compare(0, 5, "Rect.") == 0) ||
                                         (property == "BackgroundColor" && track.Property == "Color")))
                                       return false;
                                   ApplySample(b, track, {});
                                   return true;
                               }),
                bindings.end());
            if (bindings.empty())
                it = m_Playbacks.erase(it);
            else
                ++it;
        }
    }

    void
    UIInstance::ApplySample(AnimationBinding& binding, const UIAnimationTrack& track, std::optional<glm::vec4> value)
    {
        binding.Last              = value;
        const auto&      property = track.Property;
        const bool       measure  = property == "Rect.Position" || property == "Rect.Size";
        auto*            nodes    = &m_Widgets;
        UIRuntimeWidget* target   = nullptr;
        for (size_t index : binding.Path)
        {
            target = &(*nodes)[index];
            nodes  = &target->Children;
            if (measure)
            {
                target->MeasureDirty = true;
                if (UIProperty<bool>(target->Data, "FitWidth", false) ||
                    UIProperty<bool>(target->Data, "FitHeight", false) ||
                    UIProperty<std::string>(target->Data, "Layout", "None") != "None")
                    target->RectDirty = target->GroupDirty = true;
            }
        }
        auto& w = *target;
        if (!w.Pose)
        {
            w.Pose       = CreateRef<UIAnimationPose>();
            w.Pose->Rect = w.Data.Rect;
        }
        auto& pose = *w.Pose;
        w.GeometryToken = 0;
        ++m_RenderRevision;
        if (property == "Opacity")
            pose.Opacity = value ? std::optional<float>(std::clamp(value->x, 0.f, 1.f)) : std::nullopt;
        else if (property == "Color")
            pose.Color = value;
        else if (property == "TextColor")
            pose.TextColor = value;
        else if (property.compare(0, 9, "Material.") == 0)
        {
            if (!pose.Parameters)
            {
                pose.Parameters = CreateRef<InstanceMaterialParameters>();
                if (w.Parameters)
                    *pose.Parameters = *w.Parameters;
            }
            auto& entries = *pose.Parameters;
            auto  slot    = std::find_if(entries.begin(), entries.end(), [&](const auto& entry) {
                return !entry.Width && property.compare(9, std::string::npos, entry.Parameter) == 0;
            });
            if (value)
            {
                if (slot == entries.end())
                {
                    entries.push_back({property.substr(9), {}, false, true, 0});
                    slot = std::prev(entries.end());
                }
                slot->Value = {value->x, value->y, value->z, value->w};
            }
            else if (slot != entries.end())
            {
                entries.erase(slot);
                if (std::none_of(entries.begin(), entries.end(), [](const auto& entry) { return !entry.Width; }))
                    pose.Parameters.reset();
            }
        }
        else
        {
            if (property == "Rect.Scale")
                pose.Scale = value ? std::optional<glm::vec2>(glm::vec2(*value)) : std::nullopt;
            else if (property == "Rect.Rotation")
                pose.Rotation = value ? std::optional<float>(value->x) : std::nullopt;
            else if (property == "Rect.Position")
                pose.Position = value ? std::optional<glm::vec2>(glm::vec2(*value)) : std::nullopt;
            else if (property == "Rect.Size")
                pose.Size = value ? std::optional<glm::vec2>(glm::max(glm::vec2(*value), glm::vec2(0))) : std::nullopt;
            w.ResolveAnimatedRect();
            w.RectDirty = true;
        }
    }

    void UIRuntimeWidget::ResolveAnimatedRect()
    {
        if (!Pose)
            return;
        auto& r    = Pose->Rect;
        r          = Data.Rect;
        r.Scale    = Pose->Scale.value_or(r.Scale);
        r.Rotation = Pose->Rotation.value_or(r.Rotation);
        for (int axis = 0; axis < 2; ++axis)
            if (!Driven && r.AnchorsMin[axis] == r.AnchorsMax[axis])
            {
                if (Pose->Position)
                    r.Position[axis] = (*Pose->Position)[axis];
                if (Pose->Size && !UIProperty<bool>(Data, axis ? "FitHeight" : "FitWidth", false))
                    r.Size[axis] = (*Pose->Size)[axis];
            }
    }
} // namespace Kans
