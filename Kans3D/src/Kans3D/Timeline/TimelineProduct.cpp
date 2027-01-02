#include "kspch.h"
#include "Kans3D/Core/Utilities/YamlFields.h"
#include "TimelineProduct.h"
#include <charconv>
#include <cstring>
#include <set>
#include "Kans3D/Scene/Runtime/TransformConstraints.h"
#include "Kans3D/VFX/VfxSystemAsset.h"
#include "TimelinePatternPhase.h"
#include "TimelineProperty.h"
namespace Kans
{
    namespace
    {
        double CleanBeat(double value)
        {
            return std::abs(value - std::round(value)) < 1e-10 ? std::round(value) : value;
        }
        int64_t BarsBetween(const TempoMarker& a, const TempoMarker& b)
        {
            return std::max<int64_t>(1, int64_t(std::ceil(CleanBeat((b.Time - a.Time) * a.BPM / 60) / a.BeatsPerBar)));
        }
    } // namespace
    static uint32_t PhaseHash(uint32_t x, unsigned seed)
    {
        x += seed * 0x9e3779b9u;
        x = (x ^ (x >> 16)) * 0x7feb352du;
        x = (x ^ (x >> 15)) * 0x846ca68bu;
        return x ^ (x >> 16);
    }

    const std::vector<double>& TimelinePhaseCache::Get(const TimelinePattern& p, size_t count)
    {
        if (m_Phases.size() == count && m_Group == p.GroupSize && m_Order == p.Order &&
            m_Spread == p.Spread && m_Seed == p.Seed)
            return m_Phases;
        m_Group = p.GroupSize;
        m_Order = p.Order;
        m_Spread = p.Spread;
        m_Seed = p.Seed;
        m_Phases.resize(count);
        if (p.Order == PatternOrder::Random && count && p.GroupSize)
        {
            const size_t groups = 1 + (count - 1) / p.GroupSize;
            std::vector<std::pair<uint32_t, size_t>> ranks;
            ranks.reserve(groups);
            for (size_t i = 0; i < groups; ++i)
                ranks.emplace_back(PhaseHash(uint32_t(i), p.Seed), i);
            std::sort(ranks.begin(), ranks.end());
            for (size_t i = 0; i < groups; ++i)
            {
                size_t start = ranks[i].second * p.GroupSize;
                for (size_t j = start; j < std::min(count, start + p.GroupSize); ++j)
                    m_Phases[j] = p.Spread * double(i) / double(groups);
            }
        }
        else
            for (size_t i = 0; i < count; ++i)
                m_Phases[i] = p.Phase(i, count);
        return m_Phases;
    }

    double TimelinePattern::Phase(size_t member, size_t count) const
    {
        if (!GroupSize || member >= count)
            return 0;
        size_t i = member / GroupSize, last = (count - 1) / GroupSize;
        if (!last)
            return 0;
        switch (Order)
        {
            case PatternOrder::Forward:
                break;
            case PatternOrder::Reverse:
                i = last - i;
                break;
            case PatternOrder::FromCentre:
            case PatternOrder::ToCentre:
                i = (i * 2 > last ? i * 2 - last : last - i * 2) / 2;
                last /= 2;
                if (Order == PatternOrder::ToCentre)
                    i = last - i;
                break;
            case PatternOrder::Alternating:
                i %= 2;
                last = 1;
                break;
            case PatternOrder::Random: {
                auto hash = [&](uint32_t x) { return PhaseHash(x, Seed); };
                const auto target = hash(uint32_t(i));
                i                 = 0;
                for (size_t j = 0; j <= last; ++j)
                    i += hash(uint32_t(j)) < target;
                break;
            }
        }
        return last ? Spread * double(i) / double(last + 1) : 0;
    }

    glm::vec4 TimelinePatternClip::Apply(const TimelinePattern& pattern,
                                         const TempoMap&        tempo,
                                         double                 time,
                                         double                 delay,
                                         glm::vec4              base, double length) const
    {
        if (!TimelineRange{Start, End}.Contains(time, length) || !Weight)
            return base;
        auto value = pattern.Curve.Sample(TimelinePatternPhase(*this, pattern, tempo, time, delay));
        double envelope = 1;
        if (BlendIn > 0)
            envelope = std::min(envelope, (time - Start) / BlendIn);
        if (BlendOut > 0)
            envelope = std::min(envelope, (End - time) / BlendOut);
        if (pattern.Combine == PatternCombine::Multiply)
            value *= base;
        if (pattern.Combine == PatternCombine::Add)
            value += base;
        return glm::mix(base, value, Weight * float(envelope));
    }

    std::optional<BeatPosition> TimelineBeat(const TempoMap& map, double time)
    {
        if (map.empty() || !std::isfinite(time))
            return {};
        size_t  i   = 0;
        int64_t bar = 1;
        while (i + 1 < map.size() && time >= map[i + 1].Time)
        {
            bar += BarsBetween(map[i], map[i + 1]);
            ++i;
        }
        const auto& m     = map[i];
        double      beats = CleanBeat((time - m.Time) * m.BPM / 60);
        if (!(std::abs(beats) < 9e18) || m.BeatsPerBar <= 0)
            return {};
        auto bars = int64_t(std::floor(beats / m.BeatsPerBar));
        return BeatPosition {bar + bars, 1 + int(std::floor(beats) - bars * m.BeatsPerBar), beats - std::floor(beats)};
    }
    std::optional<double> TimelineSeconds(const TempoMap& map, BeatPosition pos)
    {
        int64_t bar = 1;
        for (size_t i = 0; i < map.size(); ++i)
        {
            const auto& m = map[i];
            if (i + 1 < map.size() && pos.Bar >= bar + BarsBetween(m, map[i + 1]))
            {
                bar += BarsBetween(m, map[i + 1]);
                continue;
            }
            if (pos.Beat < 1 || pos.Beat > m.BeatsPerBar || !(pos.Fraction >= 0 && pos.Fraction < 1))
                return {};
            double time = m.Time + ((double(pos.Bar) - bar) * m.BeatsPerBar + pos.Beat - 1 + pos.Fraction) * 60 / m.BPM;
            if (i + 1 < map.size() && time >= map[i + 1].Time)
                return {};
            return time;
        }
        return {};
    }
    double SnapBeat(const TempoMap& map, double time, int divisions)
    {
        if (map.empty())
            return time;
        size_t i = 0;
        while (i + 1 < map.size() && map[i + 1].Time <= time)
            ++i;
        const auto& m    = map[i];
        double      step = 60 / m.BPM * (divisions > 0 ? 1.0 / divisions : m.BeatsPerBar);
        double      tick = m.Time + std::round((time - m.Time) / step) * step;
        if (i + 1 < map.size() && std::abs(map[i + 1].Time - time) < std::abs(tick - time))
            return map[i + 1].Time;
        return tick;
    }
    std::vector<double> TimelineGrid(const TempoMap& map, double from, double to, int divisions, double spacing)
    {
        std::vector<double> ticks;
        if (divisions < 0 || !(from <= to) || !std::isfinite(spacing))
            return ticks;
        for (size_t i = 0; i < map.size(); ++i)
        {
            const auto&  m    = map[i];
            const double beat = 60 / m.BPM;
            if (!(beat > 0) || !std::isfinite(beat) || m.BeatsPerBar < 1)
                continue;
            int parts = divisions;
            while (parts > 0 && beat / parts < spacing)
                parts /= 2;
            double step = parts ? beat / parts : beat * m.BeatsPerBar;
            while (step < spacing)
                step *= 2;
            double first = std::ceil(CleanBeat((from - m.Time) / step));
            if (i)
                first = std::max(0.0, first);
            for (double k = first; k + 1 > k; ++k)
            {
                double time = m.Time + k * step;
                if (time > to + 1e-10 || (i + 1 < map.size() && time >= map[i + 1].Time - 1e-10))
                    break;
                if (ticks.size() >= 1000000)
                    throw std::length_error("Too many grid keys");
                ticks.push_back(time);
            }
        }
        return ticks;
    }

    glm::vec4 TimelinePropertyTrack::Sample(double time, glm::vec4 fallback) const
    {
        if (!IsDiscrete() || Curve.Keys.empty())
            return Curve.Sample(time, fallback);
        auto next = std::upper_bound(
            Curve.Keys.begin(), Curve.Keys.end(), time, [](double t, const TimelineKey& key) { return t < key.Time; });
        return next == Curve.Keys.begin() ? next->Value : std::prev(next)->Value;
    }

    glm::vec4 TimelineCurve::Sample(double t, glm::vec4 fallback) const
    {
        if (Keys.empty())
            return fallback;
        if (t <= Keys.front().Time)
            return Keys.front().Value;
        if (t >= Keys.back().Time)
            return Keys.back().Value;
        auto upper = std::upper_bound(Keys.begin(), Keys.end(), t, [](double v, const auto& k) { return v < k.Time; });
        const auto& a = *(upper - 1);
        const auto& b = *upper;
        if (a.Interpolation == TimelineInterpolation::Constant)
            return a.Value;
        float u = float((t - a.Time) / (b.Time - a.Time));
        if (a.Interpolation == TimelineInterpolation::Linear)
            return glm::mix(a.Value, b.Value, u);
        float dt = float(b.Time - a.Time), v = 1 - u;
        return v * v * v * a.Value + 3 * v * v * u * (a.Value + a.OutTangent * dt / 3.f) +
               3 * v * u * u * (b.Value - b.InTangent * dt / 3.f) + u * u * u * b.Value;
    }
    TimelineRange TimelineBindingRange(const TimelineData& d, const TimelineBinding& binding)
    {
        double start = binding.Lifetime.Start;
        if (start == -1)
        {
            start      = d.Length;
            bool found = false;
            auto add   = [&](double t) {
                start = std::min(start, t);
                found = true;
            };
            auto curve = [&](const TimelineCurve& c) {
                if (!c.Keys.empty())
                    add(c.Keys.front().Time);
            };
            for (const auto& t : d.Transforms)
                if (t.Binding == binding.ID)
                {
                    curve(t.Position);
                    curve(t.Rotation);
                    curve(t.Scale);
                }
            for (const auto& t : d.Properties)
                if (t.Binding == binding.ID)
                    curve(t.Curve);
            for (auto& t : d.Patterns)
                if (std::find(t.Members.begin(), t.Members.end(), binding.ID) != t.Members.end())
                    for (auto& clip : t.Clips)
                        add(clip.Start);
            for (auto& t : d.Spaces)
                if (t.Binding == binding.ID)
                    for (auto& k : t.Keys)
                        add(k.Time);
            for (const auto& t : d.Activations)
                if (t.Binding == binding.ID)
                    for (const auto& r : t.Ranges)
                        add(r.Start);
            for (const auto& t : d.Animations)
                if (t.Binding == binding.ID)
                    for (const auto& c : t.Clips)
                        add(c.Start);
            for (const auto& t : d.Audio)
                if (t.Binding == binding.ID)
                    for (const auto& c : t.Clips)
                        add(c.Start);
            for (const auto& t : d.Particles)
                if (t.Binding == binding.ID)
                    for (const auto& s : t.Sections)
                        add(s.Start);
            for (const auto& c : d.CameraCuts)
                if (c.Binding == binding.ID)
                    add(c.Start);
            if (!found)
                start = 0;
        }
        return {start, binding.Lifetime.End == 0 ? d.Length : binding.Lifetime.End};
    }
    bool ValidateTimelineCurve(const TimelineCurve& c, double length, unsigned width)
    {
        auto valid = [width](glm::vec4 v) {
            for (unsigned i = 0; i < 4; ++i)
                if (!std::isfinite(v[i]) || (i >= width && v[i] != 0))
                    return false;
            return true;
        };
        if (c.Keys.size() > 1000000)
            return false;
        double prev = -1;
        for (const auto& k : c.Keys)
        {
            if (!std::isfinite(k.Time) || k.Time < 0 || k.Time > length || k.Time <= prev || !valid(k.Value) ||
                !valid(k.InTangent) || !valid(k.OutTangent) || unsigned(k.Interpolation) > 2)
                return false;
            prev = k.Time;
        }
        return true;
    }
    AnimationValidation ValidateTimeline(const TimelineData& d)
    {
        auto error = [](std::string text) -> AnimationValidation {
            return AssetError {AssetErrorCode::InvalidData, "Timeline: " + text};
        };
        auto finite = [](glm::vec4 v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w);
        };
        auto text = [](const std::string& s) { return s.size() <= 4096 && s.find('\0') == std::string::npos; };
        if (!d.SnapshotInterval || !d.ReplayBudget)
            return error("invalid simulation snapshot interval or replay budget");
        if (!std::isfinite(d.Length) || d.Length < 0 || !std::isfinite(d.FrameRate) || d.FrameRate <= 0)
            return error("invalid length or frame rate");
        for (size_t i = 0; i < d.Tempo.size(); ++i)
        {
            const auto& m = d.Tempo[i];
            if (!(std::abs(m.Time) <= 1e10 && m.BPM > 0 && m.BPM <= 1e6 && m.BeatsPerBar > 0) ||
                (i && m.Time <= d.Tempo[i - 1].Time))
                return error("Invalid tempo marker or marker order");
        }
        if (d.Bindings.size() > 4096 || d.Geometry.size() + d.Spaces.size() + d.Transforms.size() + d.Patterns.size() +
                                                d.Properties.size() + d.Activations.size() + d.Animations.size() +
                                                d.Particles.size() + d.Events.size() + d.CameraCuts.size() +
                                                d.Audio.size() + d.Subsequences.size() + d.Fade.has_value() >
                                            65536)
            return error("too many bindings or tracks");
        std::set<std::string> ids, names;
        auto                  range = [&](double a, double b) {
            return std::isfinite(a) && std::isfinite(b) && a >= 0 && b > a && b <= d.Length;
        };
        for (const auto& b : d.Bindings)
        {
            if (b.ID.empty() || b.Name.empty() || !text(b.ID) || !text(b.Name) || !ids.insert(b.ID).second ||
                !names.insert(b.Name).second)
                return error("invalid or duplicate binding ID/name");
            if (unsigned(b.Kind) > 1 ||
                (b.Kind == TimelineBindingKind::Spawnable &&
                 (!b.Prefab.IsValid() || !range(TimelineBindingRange(d, b).Start, TimelineBindingRange(d, b).End))))
                return error("invalid spawnable " + b.ID);
            if (!finite(glm::vec4(b.SpawnTransform.Translation, 0)) || !finite(glm::vec4(b.SpawnTransform.Scale, 0)) ||
                !finite({b.SpawnTransform.Rotation.x,
                         b.SpawnTransform.Rotation.y,
                         b.SpawnTransform.Rotation.z,
                         b.SpawnTransform.Rotation.w}) ||
                glm::length(b.SpawnTransform.Rotation) < 1e-6f)
                return error("invalid spawn transform");
            for (const auto& c : b.ExpectedComponents)
                if (!text(c) || c.empty())
                    return error("invalid expected component");
            if (b.Particles && (b.Kind != TimelineBindingKind::Spawnable || !b.Particles->System.IsValid() ||
                                !std::isfinite(b.Particles->TimeScale) || b.Particles->TimeScale < 0))
                return error("invalid particle component for spawnable " + b.ID);
        }
        auto known = [&](const auto& t) { return ids.count(t.Binding) != 0; };
        auto curve = [&](const TimelineCurve& c, bool normalized = false) {
            return ValidateTimelineCurve(c, normalized ? 1.0 : d.Length);
        };
        auto warp = [&](const TimelineCurve& w) {
            if (!curve(w))
                return false;
            for (size_t i = 0; i < w.Keys.size(); ++i)
            {
                const auto& k = w.Keys[i];
                if (k.Value.x < 0 || k.Interpolation == TimelineInterpolation::Constant)
                    return false;
                if (!i)
                    continue;
                const auto& p  = w.Keys[i - 1];
                double      dt = k.Time - p.Time;
                if (k.Value.x < p.Value.x)
                    return false;
                // Ordered Bezier control points guarantee a nonnegative derivative throughout.
                if (p.Interpolation == TimelineInterpolation::Bezier &&
                    (p.OutTangent.x < 0 || k.InTangent.x < 0 ||
                     (p.OutTangent.x + k.InTangent.x) * dt > 3.0 * (k.Value.x - p.Value.x)))
                    return false;
            }
            return true;
        };
        if (d.Fade)
        {
            const auto& fade = *d.Fade;
            for (int i = 0; i < 3; ++i)
                if (!(fade.Color[i] >= 0 && fade.Color[i] <= 1))
                    return error("Fade colour must be between 0 and 1");
            if (!ValidateTimelineCurve(fade.Curve, d.Length, 1))
                return error("Invalid fade curve");
            for (const auto& key : fade.Curve.Keys)
                if (key.Value.x < 0 || key.Value.x > 1)
                    return error("Fade opacity must be between 0 and 1");
        }
        if (!warp(d.Warp))
            return error("time warp must be monotonic");
        for (const auto& s : d.Subsequences)
        {
            if (!s.Child.IsValid() || !range(s.Start, s.End) || !(s.Rate > 0) || !std::isfinite(s.Rate) ||
                !std::isfinite(s.TrimIn) || !std::isfinite(s.TrimOut) || s.TrimIn < 0 ||
                (s.TrimOut != 0 && s.TrimOut <= s.TrimIn))
                return error("invalid subsequence range or rate");
            if (!warp(s.Warp) || !std::isfinite(s.Elapsed(s.End)))
                return error("section time warp must be monotonic");
            for (const auto& [child, id] : s.Entities)
                if (!id || child.empty())
                    return error("invalid subsequence entity override");
            for (auto& [child, host] : s.Bindings)
                if (!ids.count(host) || s.Entities.count(child))
                    return error("invalid subsequence binding " + host);
        }
        for (const auto& track : d.Animations)
            for (const auto& c : track.Clips)
            {
                if (!(c.Weight >= 0 && c.Weight <= 1) || !std::isfinite(c.ReferenceTime) || c.ReferenceTime < 0)
                    return error("invalid animation weight or reference");
                for (auto& entry : c.Mask)
                    if (entry.Joint.empty() || !(entry.Weight >= 0 && entry.Weight <= 1))
                        return error("invalid joint mask");
            }
        std::set<std::string> geometry;
        for (const auto& g : d.Geometry)
            if (!known(g) || !geometry.insert(g.Binding).second || !std::isfinite(g.Start) || !std::isfinite(g.End) ||
                !std::isfinite(g.Offset) || !std::isfinite(g.Rate) || g.Start < 0 || g.End <= g.Start)
                return error("invalid geometry cache section or duplicate binding");
        std::set<std::string> transforms, activations, slots, properties;
        for (const auto& t : d.Transforms)
            if (!known(t) || !transforms.insert(t.Binding).second || !curve(t.Position) || !curve(t.Rotation) ||
                !curve(t.Scale))
                return error("unknown binding, duplicate transform or invalid/unsorted transform keys");
        for (const auto& t : d.Properties)
        {
            for (const auto& key : t.Curve.Keys)
                if ((t.Path == "Sprite.Sprite" || t.Path == "Camera.Output") != key.Sprite.has_value() ||
                    (key.Sprite && (key.Sprite->IsRuntime() || key.Interpolation != TimelineInterpolation::Constant)))
                    return error("Asset keys must hold their value until the next key");
            const bool script = t.Path.rfind("Script/", 0) == 0;
            if (script)
            {
                const auto split = t.Path.find('/', 7);
                if (split == std::string::npos || split == 7 || split + 1 == t.Path.size() ||
                    t.Path.find('/', split + 1) != std::string::npos ||
                    t.Path.find_first_of(" \r\n\t") != std::string::npos)
                    return error("Invalid script field path " + t.Path);
                const auto&    type  = t.FieldType;
                const bool     step  = type == "int" || type == "bool";
                const unsigned width = step || type == "float"                        ? 1 :
                                       type == "Kans.Vector2"                         ? 2 :
                                       type == "Kans.Vector3"                         ? 3 :
                                       type == "Kans.Vector4" || type == "Kans.Color" ? 4 :
                                                                                        0;
                if (!width || !ValidateTimelineCurve(t.Curve, d.Length, width))
                    return error("Invalid field type or curve for " + t.Path);
                if (step)
                    for (const auto& key : t.Curve.Keys)
                    {
                        float value = key.Value.x;
                        if (key.Interpolation != TimelineInterpolation::Constant ||
                            (type == "bool" ? value != 0 && value != 1 :
                                              std::trunc(value) != value || std::abs(value) > 16777216.f))
                            return error("Expected a constant integer or boolean key for " + t.Path);
                    }
            }
            else if (t.InstanceID || !t.FieldType.empty())
                return error("Unexpected script field metadata on " + t.Path);
            const bool collection       = MaterialParameterPath(t.Path).has_value();
            const bool collectionPrefix = t.Path.rfind("MaterialParameters.", 0) == 0;
            if ((collectionPrefix && !collection) || (collection ? !t.Binding.empty() : !known(t)) ||
                (t.UseTimelineTime && (!collection || !t.Curve.Keys.empty())) || t.Path.empty() || !text(t.Path) ||
                !properties
                     .insert(t.Binding + "\n" + t.Path + (t.InstanceID ? "\n" + std::to_string(t.InstanceID) : ""))
                     .second ||
                (!script && !curve(t.Curve)))
                return error(
                    "unknown binding, duplicate property, invalid property source or invalid/unsorted property keys");
        }
        auto pattern = [&](const TimelinePattern& p) {
            return p.Period > 0 && std::isfinite(p.Period) && std::isfinite(p.Spread) && p.GroupSize &&
                   unsigned(p.Order) <= 5 && unsigned(p.Combine) <= 2 && !p.Curve.Keys.empty() && curve(p.Curve, true);
        };
        if (d.PatternPreset && !pattern(*d.PatternPreset))
            return error("invalid pattern preset");
        for (auto& track : d.Patterns)
        {
            if (track.Path.empty() || !text(track.Path) || track.Path.rfind("MaterialParameters.", 0) == 0 ||
                track.Path.rfind("Script/", 0) == 0)
                return error("invalid pattern property");
            std::set<std::string> members;
            for (auto& id : track.Members)
                if (!ids.count(id) || !members.insert(id).second)
                    return error("unknown or duplicate pattern member");
            for (auto& c : track.Clips)
                if (!range(c.Start, c.End) || !(c.Weight >= 0 && c.Weight <= 1) ||
                    !(c.BlendIn >= 0 && c.BlendOut >= 0 && c.PeriodScale > 0) ||
                    !std::isfinite(c.BlendIn + c.BlendOut + c.PeriodScale) || !std::isfinite(c.PhaseOffset) ||
                    (!c.Preset.IsValid() && !pattern(c.Pattern)))
                    return error("invalid pattern clip");
        }
        std::set<std::string> spaces;
        for (auto& t : d.Spaces)
        {
            if (!known(t) || !spaces.insert(t.Binding).second)
                return error("unknown or duplicate space binding");
            double last = -1;
            for (auto& k : t.Keys)
            {
                if (!(k.Time > last && k.Time <= d.Length && k.Time >= 0) || !std::isfinite(k.Transition) ||
                    k.Transition < 0 || !uint64_t(k.SourceID) || !finite(glm::vec4(k.Offset, 0)) ||
                    !(std::abs(glm::length(k.Rotation) - 1) < .001f))
                    return error("invalid space key");
                last = k.Time;
            }
        }
        for (const auto& t : d.Activations)
        {
            if (!known(t) || !activations.insert(t.Binding).second)
                return error("unknown or duplicate activation binding");
            double prev = -1;
            for (const auto& r : t.Ranges)
            {
                if (!range(r.Start, r.End) || r.Start < prev)
                    return error("invalid/overlapping activation range");
                prev = r.End;
            }
        }
        for (const auto& t : d.Animations)
        {
            if (!known(t) || !text(t.Slot) ||
                !slots.insert(t.Binding + (t.Sprites ? "\nsprite" : "\nslot:" + t.Slot)).second)
                return error("unknown or duplicate animation binding/slot");
            for (const auto& c : t.Clips)
                if (c.Clip.IsRuntime() || !c.Clip.IsValid() || !range(c.Start, c.End) || !std::isfinite(c.Speed) ||
                    (!t.Sprites && c.Speed <= 0) || !std::isfinite(c.ClipIn) || c.ClipIn < 0 ||
                    !std::isfinite(c.ClipOut) || c.ClipOut < 0 || (c.ClipOut != 0 && c.ClipOut <= c.ClipIn) ||
                    !std::isfinite(c.BlendIn) || c.BlendIn < 0 || !std::isfinite(c.BlendOut) || c.BlendOut < 0)
                    return error("invalid animation clip/trim/speed/blend");
        }
        for (const auto& t : d.Audio)
        {
            if ((!t.Binding.empty() && !known(t)) || !text(t.Bus))
                return error("invalid audio track bus or binding");
            double previousEnd = 0;
            for (const auto& c : t.Clips)
            {
                const auto fade = [&](const TimelineAudioFade& f) {
                    return std::isfinite(f.Length) && f.Length >= 0 && f.Length <= c.End - c.Start &&
                           unsigned(f.Curve) <= unsigned(AudioFadeCurve::SCurve);
                };
                if (c.Clip.IsRuntime() || !c.Clip.IsValid() || !range(c.Start, c.End) || c.Start < previousEnd ||
                    !std::isfinite(c.ClipIn) || c.ClipIn < 0 || !IsValidAudioBusLevel(c.VolumeDb) || !fade(c.FadeIn) ||
                    !fade(c.FadeOut))
                    return error("invalid or overlapping audio clip");
                previousEnd = c.End;
            }
        }
        std::set<std::string> particles;
        for (const auto& t : d.Particles)
        {
            const std::string label = "particle track " + t.Binding;
            if (!known(t) || !particles.insert(t.Binding).second)
                return error(label + ": unknown or duplicate binding");
            if (!std::isfinite(t.FixedTick) || t.FixedTick <= 0 || !std::isfinite(t.MaxSimulationTime) ||
                t.MaxSimulationTime < 0 || t.MaxSimulationTime / t.FixedTick > 1000000)
                return error(label + ": invalid fixed tick or simulation cap");
            if (t.Sections.size() > 65536 || t.Parameters.size() > 4096)
                return error(label + ": too many sections or parameters");
            double prev = -1;
            for (const auto& s : t.Sections)
            {
                if (!range(s.Start, s.End) || s.Start < prev || unsigned(s.OnEnd) > 1)
                    return error(label + ": invalid/overlapping section or OnEnd");
                prev = s.End;
            }
            std::set<std::string> parameters;
            for (const auto& p : t.Parameters)
                if (!text(p.Name) || p.Name.rfind("User.", 0) != 0 || p.Name.size() <= 5 ||
                    !parameters.insert(p.Name).second || !curve(p.Curve) ||
                    (p.Type != Vfx::Type::Float && p.Type != Vfx::Type::Vec2 && p.Type != Vfx::Type::Vec3 &&
                     p.Type != Vfx::Type::Vec4 && p.Type != Vfx::Type::Color))
                    return error(label + " parameter " + p.Name + ": invalid name, type or curve");
        }
        double previous = -1;
        for (const auto& e : d.Events)
        {
            if ((!e.Binding.empty() && !known(e)) || (!e.Method.empty() && e.Binding.empty()) || e.Name.empty() ||
                !text(e.Name) || !text(e.Payload) || !text(e.Method) || !std::isfinite(e.Time) || e.Time < 0 ||
                e.Time > d.Length || e.Time < previous)
                return error("unknown binding or invalid/unsorted event");
            previous = e.Time;
        }
        previous = -1;
        for (const auto& c : d.CameraCuts)
        {
            if (!known(c) || !range(c.Start, c.End) || c.Start < previous)
                return error("unknown binding or invalid/overlapping camera cut");
            previous = c.End;
        }
        return std::monostate {};
    }
    AnimationValidation ValidateTimelineParticleParameters(const TimelineParticleTrack& t, const VfxSystemAsset& asset)
    {
        const auto& parameters = asset.GetData().Settings.UserParameters;
        for (const auto& p : t.Parameters)
        {
            auto at =
                std::find_if(parameters.begin(), parameters.end(), [&](const auto& v) { return v.Name == p.Name; });
            if (at == parameters.end() || at->Kind != p.Type)
                return AssetError {AssetErrorCode::InvalidData,
                                   "Timeline: particle track " + t.Binding + " parameter " + p.Name +
                                       (at == parameters.end() ? ": unknown parameter" : ": type mismatch")};
        }
        return std::monostate {};
    }
    namespace
    {
        void Valid(const TimelineData& d)
        {
            auto v = ValidateTimeline(d);
            if (auto e = std::get_if<AssetError>(&v))
                throw std::runtime_error(e->Message);
        }
        YAML::Node Vector(glm::vec4 v)
        {
            YAML::Node n(YAML::NodeType::Sequence);
            for (int i = 0; i < 4; ++i)
                n.push_back(v[i]);
            return n;
        }
        glm::vec4 Vector(const YAML::Node& n, glm::vec4 fallback = {})
        {
            if (!n)
                return fallback;
            if (n.IsScalar())
                return {n.as<float>(), 0, 0, 0};
            if (!n.IsSequence() || n.size() < 2 || n.size() > 4)
                throw std::runtime_error("Timeline: expected scalar or 2..4 vector");
            glm::vec4 v(0);
            for (size_t i = 0; i < n.size(); ++i)
                v[int(i)] = n[i].as<float>();
            return v;
        }
        YAML::Node Curve(const TimelineCurve& c, bool output = false)
        {
            YAML::Node n(YAML::NodeType::Sequence);
            for (const auto& k : c.Keys)
            {
                YAML::Node v;
                v["Time"]          = k.Time;
                if (k.Sprite)
                    v[output ? "Texture" : "Sprite"] = k.Sprite->IsValid() ? k.Sprite->ToString() : "";
                v["Value"]         = Vector(k.Value);
                v["Interpolation"] = k.Interpolation == TimelineInterpolation::Constant ? "Constant" :
                                     k.Interpolation == TimelineInterpolation::Bezier   ? "Bezier" :
                                                                                          "Linear";
                v["InTangent"]     = Vector(k.InTangent);
                v["OutTangent"]    = Vector(k.OutTangent);
                n.push_back(v);
            }
            return n;
        }
        void Sequence(const YAML::Node& n)
        {
            if (n && (!n.IsSequence() || n.size() > 1000000))
                throw std::runtime_error("Timeline: invalid sequence");
        }
        TimelineCurve Curve(const YAML::Node& n, unsigned width = 0)
        {
            TimelineCurve c;
            Sequence(n);
            if (!n)
                return c;
            for (const auto& v : n)
            {
                if (width)
                    for (const char* field : {"Value", "InTangent", "OutTangent"})
                        if (const YAML::Node lanes = v[field];
                            lanes && lanes.IsSequence() && lanes.size() != width && lanes.size() != 4)
                            throw std::runtime_error("Timeline: wrong key width");
                if (!v["Value"])
                    throw std::runtime_error("Timeline: key Value is required");
                TimelineKey k;
                k.Time       = v["Time"].as<double>();
                k.Value      = Vector(v["Value"]);
                k.InTangent  = Vector(v["InTangent"]);
                k.OutTangent = Vector(v["OutTangent"]);
                auto mode    = v["Interpolation"] ? v["Interpolation"].as<std::string>() : "Linear";
                if (mode != "Constant" && mode != "Linear" && mode != "Bezier")
                    throw std::runtime_error("Timeline: unknown interpolation");
                k.Interpolation = mode == "Constant" ? TimelineInterpolation::Constant :
                                  mode == "Bezier"   ? TimelineInterpolation::Bezier :
                                                       TimelineInterpolation::Linear;
                if (v["Sprite"] || v["Texture"])
                {
                    auto text = v[v["Texture"] ? "Texture" : "Sprite"].as<std::string>();
                    k.Sprite  = AssetID::FromString(text);
                    if (!text.empty() && !k.Sprite->IsValid())
                        throw std::runtime_error("Timeline: invalid asset ID " + text);
                }
                c.Keys.push_back(k);
            }
            return c;
        }
        template<class T>
        T Get(const YAML::Node& n, const char* k, T fallback)
        {
            return n[k] ? n[k].as<T>() : fallback;
        }
        AssetID ID(const YAML::Node& n)
        {
            if (!n)
                return {};
            auto s  = n.as<std::string>();
            auto id = AssetID::FromString(s);
            if (id.ToString() != s)
                throw std::runtime_error("Timeline: invalid asset ID");
            return id;
        }
    } // namespace
    YAML::Node    EncodeTimelineCurve(const TimelineCurve& curve) { return Curve(curve); }
    TimelineCurve DecodeTimelineCurve(const YAML::Node& node, unsigned width) { return Curve(node, width); }
    YAML::Node EncodeTimelineNode(const TimelineData& d)
    {
        Valid(d);
        YAML::Node n;
        auto       preset = [](const TimelinePattern& p) {
            YAML::Node v;
            v["Keys"]      = Curve(p.Curve);
            v["Period"]    = p.Period;
            v["Spread"]    = p.Spread;
            v["Order"]     = int(p.Order);
            v["GroupSize"] = p.GroupSize;
            v["Seed"]      = p.Seed;
            v["Combine"]   = int(p.Combine);
            return v;
        };
        if (d.PatternPreset)
            n["PatternPreset"] = preset(*d.PatternPreset);
        for (auto& track : d.Patterns)
        {
            YAML::Node v;
            v["Members"] = track.Members;
            v["Path"]    = track.Path;
            for (auto& c : track.Clips)
            {
                YAML::Node a;
                a["Start"]       = c.Start;
                a["End"]         = c.End;
                a["BlendIn"]     = c.BlendIn;
                a["BlendOut"]    = c.BlendOut;
                a["Weight"]      = c.Weight;
                a["PeriodScale"] = c.PeriodScale;
                a["PhaseOffset"] = c.PhaseOffset;
                if (c.Preset.IsValid())
                    a["Preset"] = c.Preset.ToString();
                else
                    a["Pattern"] = preset(c.Pattern);
                v["Clips"].push_back(a);
            }
            n["Patterns"].push_back(v);
        }
        if (d.Fade)
        {
            auto fade = n["Fade"];
            for (int i = 0; i < 3; ++i)
                fade["Color"].push_back(d.Fade->Color[i]);
            fade["Keys"] = Curve(d.Fade->Curve);
        }
        n["Warp"] = Curve(d.Warp);
        for (auto& s : d.Subsequences)
        {
            YAML::Node v;
            v["Child"]    = s.Child.ToString();
            if (s.Row)
                v["Row"] = s.Row;
            v["Start"]    = s.Start;
            v["End"]      = s.End;
            v["TrimIn"]   = s.TrimIn;
            v["TrimOut"]  = s.TrimOut;
            v["Rate"]     = s.Rate;
            v["Loops"]    = s.Loops;
            v["Hold"]     = s.Hold;
            v["Warp"]     = Curve(s.Warp);
            v["Bindings"] = s.Bindings;
            for (auto& [key, id] : s.Entities)
                v["Entities"][key] = uint64_t(id);
            n["Subsequences"].push_back(v);
        }
        for (const auto& g : d.Geometry)
        {
            YAML::Node v;
            v["Binding"] = g.Binding;
            v["Start"]   = g.Start;
            v["End"]     = g.End;
            v["Offset"]  = g.Offset;
            v["Rate"]    = g.Rate;
            v["Loop"]    = g.Loop;
            n["Geometry"].push_back(v);
        }
        n["Length"]    = d.Length;
        n["FrameRate"] = d.FrameRate;
        for (const auto& m : d.Tempo)
        {
            YAML::Node marker;
            marker["Time"]        = m.Time;
            marker["BPM"]         = m.BPM;
            marker["BeatsPerBar"] = m.BeatsPerBar;
            n["Tempo"].push_back(marker);
        }
        if (d.SnapshotInterval != 15)
            n["SnapshotInterval"] = d.SnapshotInterval;
        if (d.ReplayBudget != 120)
            n["ReplayBudget"] = d.ReplayBudget;
        for (auto key : {"Bindings",
                         "Transforms",
                         "Properties",
                         "Spaces",
                         "Activations",
                         "Animations",
                         "Particles",
                         "Events",
                         "CameraCuts",
                         "Audio"})
            n[key] = YAML::Node(YAML::NodeType::Sequence);
        for (const auto& b : d.Bindings)
        {
            YAML::Node v;
            v["ID"]   = b.ID;
            v["Name"] = b.Name;
            v["Kind"] = b.Kind == TimelineBindingKind::Spawnable ? "Spawnable" : "Possessable";
            if (b.Skeleton.IsValid())
                v["Skeleton"] = b.Skeleton.ToString();
            v["ExpectedComponents"] = b.ExpectedComponents;
            if (b.Particles)
                v["ParticleSystem"] = EncodeParticleSystem(*b.Particles);
            if (b.Kind == TimelineBindingKind::Spawnable)
            {
                v["Prefab"]   = b.Prefab.ToString();
                v["Start"]    = b.Lifetime.Start;
                v["End"]      = b.Lifetime.End;
                v["Position"] = Vector(glm::vec4(b.SpawnTransform.Translation, 0));
                v["Rotation"] = Vector({b.SpawnTransform.Rotation.x,
                                        b.SpawnTransform.Rotation.y,
                                        b.SpawnTransform.Rotation.z,
                                        b.SpawnTransform.Rotation.w});
                v["Scale"]    = Vector(glm::vec4(b.SpawnTransform.Scale, 0));
            }
            n["Bindings"].push_back(v);
        }
        for (const auto& t : d.Transforms)
        {
            YAML::Node v;
            v["Binding"]  = t.Binding;
            v["Relative"] = t.Relative;
            if (t.SimulationBake)
                v["SimulationBake"] = true;
            v["Position"] = Curve(t.Position);
            v["Rotation"] = Curve(t.Rotation);
            v["Scale"]    = Curve(t.Scale);
            n["Transforms"].push_back(v);
        }
        for (const auto& t : d.Properties)
        {
            YAML::Node v;
            if (!t.Binding.empty())
                v["Binding"] = t.Binding;
            v["Path"] = t.Path;
            if (!t.FieldType.empty())
                v["FieldType"] = t.FieldType;
            if (t.InstanceID)
                v["InstanceID"] = std::to_string(t.InstanceID);
            if (t.UseTimelineTime)
                v["Source"] = "TimelineTime";
            else
                v["Keys"] = Curve(t.Curve, t.Path == "Camera.Output");
            n["Properties"].push_back(v);
        }
        for (auto& t : d.Spaces)
        {
            YAML::Node v;
            v["Binding"] = t.Binding;
            v["Keys"]    = YAML::Node(YAML::NodeType::Sequence);
            for (auto& k : t.Keys)
            {
                YAML::Node a;
                a["Time"]       = k.Time;
                a["SourceID"] = uint64_t(k.SourceID);
                a["Transition"] = k.Transition;
                for (int i = 0; i < 3; i++)
                    a["Offset"].push_back(k.Offset[i]);
                for (int i = 0; i < 4; i++)
                    a["Rotation"].push_back(k.Rotation[i]);
                v["Keys"].push_back(a);
            }
            n["Spaces"].push_back(v);
        }
        for (const auto& t : d.Activations)
        {
            YAML::Node v;
            v["Binding"] = t.Binding;
            v["Ranges"]  = YAML::Node(YAML::NodeType::Sequence);
            for (const auto& r : t.Ranges)
            {
                YAML::Node a;
                a["Start"] = r.Start;
                a["End"]   = r.End;
                v["Ranges"].push_back(a);
            }
            n["Activations"].push_back(v);
        }
        for (const auto& t : d.Animations)
        {
            YAML::Node v;
            v["Binding"] = t.Binding;
            v["Slot"]    = t.Slot;
            if (t.Sprites)
                v["Sprites"] = true;
            v["Clips"]   = YAML::Node(YAML::NodeType::Sequence);
            for (const auto& c : t.Clips)
            {
                YAML::Node a;
                a["Clip"]     = c.Clip.ToString();
                if (t.Sprites)
                {
                    a["Movement"] = c.Movement;
                    a["Loop"]     = c.Loop;
                }
                if (c.RetargetProfile.IsValid())
                    a["Profile"] = c.RetargetProfile.ToString();
                a["Start"]    = c.Start;
                a["End"]      = c.End;
                a["ClipIn"]   = c.ClipIn;
                a["ClipOut"]  = c.ClipOut;
                a["Speed"]    = c.Speed;
                a["BlendIn"]  = c.BlendIn;
                a["BlendOut"] = c.BlendOut;
                a["Weight"]        = c.Weight;
                a["Additive"]      = c.Additive;
                a["ReferenceTime"] = c.ReferenceTime;
                a["Properties"]    = c.Properties;
                for (auto& entry : c.Mask)
                {
                    YAML::Node joint;
                    joint["Joint"]           = entry.Joint;
                    joint["Weight"]          = entry.Weight;
                    joint["IncludeChildren"] = entry.IncludeChildren;
                    a["Mask"].push_back(joint);
                }
                v["Clips"].push_back(a);
            }
            n["Animations"].push_back(v);
        }
        for (const auto& t : d.Particles)
        {
            YAML::Node v;
            v["Binding"]           = t.Binding;
            v["DesiredAge"]        = t.DesiredAge;
            v["FixedTick"]         = t.FixedTick;
            v["MaxSimulationTime"] = t.MaxSimulationTime;
            v["Sections"]          = YAML::Node(YAML::NodeType::Sequence);
            v["Parameters"]        = YAML::Node(YAML::NodeType::Sequence);
            for (const auto& s : t.Sections)
            {
                YAML::Node a;
                a["Start"] = s.Start;
                a["End"]   = s.End;
                a["OnEnd"] = s.OnEnd == TimelineParticleOnEnd::Finish ? "Finish" : "Kill";
                v["Sections"].push_back(a);
            }
            for (const auto& p : t.Parameters)
            {
                YAML::Node a;
                a["Name"] = p.Name;
                a["Type"] = Vfx::TypeName(p.Type);
                a["Keys"] = Curve(p.Curve);
                v["Parameters"].push_back(a);
            }
            n["Particles"].push_back(v);
        }
        for (const auto& e : d.Events)
        {
            YAML::Node v;
            v["Time"]    = e.Time;
            v["Name"]    = e.Name;
            v["Payload"] = e.Payload;
            v["Binding"] = e.Binding;
            v["Method"]  = e.Method;
            n["Events"].push_back(v);
        }
        for (const auto& t : d.Audio)
        {
            YAML::Node track;
            track["Bus"]  = t.Bus;
            track["Mute"] = t.Mute;
            if (!t.Binding.empty())
                track["Binding"] = t.Binding;
            track["Clips"] = YAML::Node(YAML::NodeType::Sequence);
            for (const auto& c : t.Clips)
            {
                YAML::Node clip;
                clip["Clip"]         = c.Clip.ToString();
                clip["Start"]        = c.Start;
                clip["End"]          = c.End;
                clip["ClipIn"]       = c.ClipIn;
                clip["VolumeDb"]     = c.VolumeDb;
                clip["PitchFollowsRate"] = c.PitchFollowsRate;
                const auto writeFade = [&](const char* key, const TimelineAudioFade& fade) {
                    if (fade.Length == 0 && fade.Curve == AudioFadeCurve::Linear)
                        return;
                    clip[key]["Length"] = fade.Length;
                    clip[key]["Curve"]  = fade.Curve == AudioFadeCurve::SCurve     ? "SCurve" :
                                          fade.Curve == AudioFadeCurve::EqualPower ? "EqualPower" :
                                                                                     "Linear";
                };
                writeFade("FadeIn", c.FadeIn);
                writeFade("FadeOut", c.FadeOut);
                track["Clips"].push_back(clip);
            }
            n["Audio"].push_back(track);
        }
        for (const auto& c : d.CameraCuts)
        {
            YAML::Node v;
            v["Start"]   = c.Start;
            v["End"]     = c.End;
            v["Binding"] = c.Binding;
            n["CameraCuts"].push_back(v);
        }
        return n;
    }
    TimelineData DecodeTimelineNode(const YAML::Node& n)
    {
        if (!n.IsMap())
            throw std::runtime_error("Timeline must be a YAML map");
        TimelineData d;
        for (const auto& entry : n)
            if (entry.first.as<std::string>() == "Fade")
            {
                const YAML::Node fade = entry.second;
                if (d.Fade || !fade.IsMap())
                    throw std::runtime_error("Timeline: expected one Fade map");
                auto& track = d.Fade.emplace();
                if (const YAML::Node color = fade["Color"])
                {
                    if (!color.IsSequence() || color.size() != 3)
                        throw std::runtime_error("Timeline: Fade needs an RGB colour");
                    track.Color = glm::vec3(Vector(color));
                }
                track.Curve = Curve(fade["Keys"], 1);
            }
        d.Warp = Curve(n["Warp"]);
        Sequence(n["Subsequences"]);
        for (auto v : n["Subsequences"])
        {
            TimelineSubsequence s;
            s.Child   = ID(v["Child"]);
            s.Row     = Get(v, "Row", uint64_t(0));
            s.Start   = v["Start"].as<double>();
            s.End     = v["End"].as<double>();
            s.TrimIn  = Get(v, "TrimIn", 0.0);
            s.TrimOut = Get(v, "TrimOut", 0.0);
            s.Rate    = Get(v, "Rate", 1.0);
            s.Loops   = Get(v, "Loops", 1u);
            s.Hold    = Get(v, "Hold", false);
            s.Warp    = Curve(v["Warp"]);
            if (v["Bindings"])
                s.Bindings = v["Bindings"].as<decltype(s.Bindings)>();
            for (auto pair : v["Entities"])
                s.Entities[pair.first.as<std::string>()] = pair.second.as<uint64_t>();
            d.Subsequences.push_back(std::move(s));
        }
        if (n["Geometry"])
        {
            Sequence(n["Geometry"]);
            for (auto v : n["Geometry"])
                d.Geometry.push_back({v["Binding"].as<std::string>(),
                                      v["Start"].as<double>(),
                                      v["End"].as<double>(),
                                      Get(v, "Offset", 0.),
                                      Get(v, "Rate", 1.),
                                      Get(v, "Loop", false)});
        }
        d.Length    = n["Length"].as<double>();
        d.FrameRate = Get(n, "FrameRate", 30.0);
        auto preset = [](const YAML::Node& v) {
            TimelinePattern p;
            p.Curve    = Curve(v["Keys"]);
            p.Period   = v["Period"].as<double>();
            p.Spread   = v["Spread"].as<double>();
            auto order = v["Order"].as<unsigned>(), combine = v["Combine"].as<unsigned>();
            if (order > 5 || combine > 2)
                throw std::runtime_error("Invalid pattern mode");
            p.Order     = PatternOrder(order);
            p.GroupSize = v["GroupSize"].as<unsigned>();
            p.Seed      = v["Seed"].as<unsigned>();
            p.Combine   = PatternCombine(combine);
            return p;
        };
        if (n["PatternPreset"])
            d.PatternPreset = preset(n["PatternPreset"]);
        Sequence(n["Patterns"]);
        for (auto v : n["Patterns"])
        {
            auto& track   = d.Patterns.emplace_back();
            track.Members = v["Members"].as<std::vector<std::string>>();
            track.Path    = v["Path"].as<std::string>();
            Sequence(v["Clips"]);
            for (auto a : v["Clips"])
            {
                auto& c       = track.Clips.emplace_back();
                c.Start       = a["Start"].as<double>();
                c.End         = a["End"].as<double>();
                c.BlendIn     = a["BlendIn"].as<double>();
                c.BlendOut    = a["BlendOut"].as<double>();
                c.Weight      = a["Weight"].as<float>();
                c.PeriodScale = a["PeriodScale"].as<double>();
                c.PhaseOffset = a["PhaseOffset"].as<double>();
                c.Preset      = ID(a["Preset"]);
                if (!c.Preset.IsValid())
                    c.Pattern = preset(a["Pattern"]);
            }
        }
        Sequence(n["Tempo"]);
        for (const auto& m : n["Tempo"])
            d.Tempo.push_back({m["Time"].as<double>(), m["BPM"].as<double>(), m["BeatsPerBar"].as<int>()});
        d.SnapshotInterval = Get(n, "SnapshotInterval", 15u);
        d.ReplayBudget     = Get(n, "ReplayBudget", 120u);
        for (auto key : {"Bindings",
                         "Transforms",
                         "Properties",
                         "Spaces",
                         "Activations",
                         "Animations",
                         "Particles",
                         "Events",
                         "CameraCuts",
                         "Audio"})
            Sequence(n[key]);
        if (n["Bindings"])
            for (const auto& v : n["Bindings"])
            {
                TimelineBinding b;
                b.ID      = v["ID"].as<std::string>();
                b.Name    = v["Name"].as<std::string>();
                auto kind = Get(v, "Kind", std::string("Possessable"));
                if (kind != "Possessable" && kind != "Spawnable")
                    throw std::runtime_error("Timeline: unknown binding kind");
                b.Kind     = kind == "Spawnable" ? TimelineBindingKind::Spawnable : TimelineBindingKind::Possessable;
                b.Prefab   = ID(v["Prefab"]);
                b.Skeleton = ID(v["Skeleton"]);
                if (v["ParticleSystem"])
                    b.Particles = DecodeParticleSystem(v["ParticleSystem"]);
                b.Lifetime = {Get(v, "Start", -1.0), Get(v, "End", 0.0)};
                b.SpawnTransform.Translation = glm::vec3(Vector(v["Position"]));
                b.SpawnTransform.Scale       = glm::vec3(Vector(v["Scale"], glm::vec4(1)));
                auto q                       = Vector(v["Rotation"], {0, 0, 0, 1});
                b.SpawnTransform.Rotation    = {q.w, q.x, q.y, q.z};
                if (v["ExpectedComponents"])
                {
                    Sequence(v["ExpectedComponents"]);
                    b.ExpectedComponents = v["ExpectedComponents"].as<std::vector<std::string>>();
                }
                d.Bindings.push_back(b);
            }
        if (n["Transforms"])
            for (const auto& v : n["Transforms"])
                d.Transforms.push_back({v["Binding"].as<std::string>(),
                                        Get(v, "Relative", true),
                                        Curve(v["Position"]),
                                        Curve(v["Rotation"]),
                                        Curve(v["Scale"]),
                                        Get(v, "SimulationBake", false)});
        if (n["Properties"])
            for (const auto& v : n["Properties"])
            {
                const auto source = Get(v, "Source", std::string {});
                if (!source.empty() && source != "TimelineTime")
                    throw std::runtime_error("Unknown Timeline property source");
                d.Properties.push_back({Get(v, "Binding", std::string {}),
                                        v["Path"].as<std::string>(),
                                        Curve(v["Keys"]),
                                        source == "TimelineTime",
                                        Get(v, "FieldType", std::string {})});
                if (const YAML::Node id = v["InstanceID"])
                {
                    const auto text   = id.as<std::string>();
                    auto&      slot   = d.Properties.back().InstanceID;
                    const auto end    = text.data() + text.size();
                    const auto parsed = std::from_chars(text.data(), end, slot);
                    if (parsed.ec != std::errc() || parsed.ptr != end || !slot)
                        throw std::runtime_error("Timeline: expected a positive decimal script instance ID");
                }
            }
        if (n["Spaces"])
            for (const auto& v : n["Spaces"])
            {
                SpaceSwitchTrack t;
                t.Binding = v["Binding"].as<std::string>();
                Sequence(v["Keys"]);
                for (const auto& a : v["Keys"])
                {
                    SpaceSwitchKey k;
                    k.Time       = a["Time"].as<double>();
                    if (a["SourceID"])
                        k.SourceID = UUID(a["SourceID"].as<uint64_t>());
                    else
                    {
                        const auto slot = a["Source"].as<uint32_t>();
                        if (slot >= 256)
                            throw std::runtime_error("Timeline: invalid legacy space index");
                        k.SourceID = LegacyParentSourceID(slot);
                    }
                    k.Transition = a["Transition"].as<double>(0);
                    for (int i = 0; i < 3; i++)
                        k.Offset[i] = a["Offset"][i].as<float>();
                    for (int i = 0; i < 4; i++)
                        k.Rotation[i] = a["Rotation"][i].as<float>();
                    t.Keys.push_back(k);
                }
                d.Spaces.push_back(t);
            }
        if (n["Activations"])
            for (const auto& v : n["Activations"])
            {
                TimelineActivationTrack t;
                t.Binding = v["Binding"].as<std::string>();
                Sequence(v["Ranges"]);
                if (v["Ranges"])
                    for (const auto& r : v["Ranges"])
                        t.Ranges.push_back({r["Start"].as<double>(), r["End"].as<double>()});
                d.Activations.push_back(t);
            }
        if (n["Animations"])
            for (const auto& v : n["Animations"])
            {
                TimelineAnimationTrack t;
                t.Binding = v["Binding"].as<std::string>();
                t.Slot    = Get(v, "Slot", std::string());
                t.Sprites = Get(v, "Sprites", false);
                Sequence(v["Clips"]);
                if (v["Clips"])
                    for (const auto& c : v["Clips"])
                    {
                        t.Clips.push_back({ID(c["Clip"]),
                                           c["Start"].as<double>(),
                                           c["End"].as<double>(),
                                           Get(c, "ClipIn", 0.0),
                                           Get(c, "ClipOut", 0.0),
                                           Get(c, "Speed", 1.0),
                                           Get(c, "BlendIn", 0.0),
                                           Get(c, "BlendOut", 0.0)});
                        auto& section         = t.Clips.back();
                        if (t.Sprites)
                        {
                            section.Movement = Get(c, "Movement", std::string());
                            section.Loop     = Get(c, "Loop", false);
                        }
                        if (c["Profile"])
                            section.RetargetProfile = ID(c["Profile"]);
                        section.Weight        = Get(c, "Weight", 1.f);
                        section.Additive      = Get(c, "Additive", false);
                        section.ReferenceTime = Get(c, "ReferenceTime", 0.0);
                        if (c["Properties"])
                            section.Properties = c["Properties"].as<std::vector<std::string>>();
                        for (auto j : c["Mask"])
                            section.Mask.push_back({j["Joint"].as<std::string>(),
                                                    Get(j, "Weight", 1.f),
                                                    Get(j, "IncludeChildren", false)});
                    }
                d.Animations.push_back(t);
            }
        if (n["Particles"])
            for (const auto& v : n["Particles"])
            {
                TimelineParticleTrack t;
                t.Binding           = v["Binding"].as<std::string>();
                t.DesiredAge        = Get(v, "DesiredAge", false);
                t.FixedTick         = Get(v, "FixedTick", 1.f / 60);
                t.MaxSimulationTime = Get(v, "MaxSimulationTime", 10.0);
                Sequence(v["Sections"]);
                Sequence(v["Parameters"]);
                if (v["Sections"])
                    for (const auto& a : v["Sections"])
                    {
                        auto end = Get(a, "OnEnd", std::string("Finish"));
                        if (end != "Finish" && end != "Kill")
                            throw std::runtime_error("Timeline: particle track " + t.Binding + " unknown OnEnd");
                        t.Sections.push_back(
                            {a["Start"].as<double>(),
                             a["End"].as<double>(),
                             end == "Finish" ? TimelineParticleOnEnd::Finish : TimelineParticleOnEnd::Kill});
                    }
                if (v["Parameters"])
                    for (const auto& a : v["Parameters"])
                    {
                        const auto               name = a["Name"].as<std::string>();
                        const auto               type = a["Type"].as<std::string>();
                        std::optional<Vfx::Type> kind;
                        for (auto k :
                             {Vfx::Type::Float, Vfx::Type::Vec2, Vfx::Type::Vec3, Vfx::Type::Vec4, Vfx::Type::Color})
                            if (type == Vfx::TypeName(k))
                                kind = k;
                        if (!kind)
                            throw std::runtime_error("Timeline: particle track " + t.Binding + " parameter " + name +
                                                     ": invalid type");
                        t.Parameters.push_back({name, *kind, Curve(a["Keys"])});
                    }
                d.Particles.push_back(std::move(t));
            }
        if (n["Events"])
            for (const auto& v : n["Events"])
                d.Events.push_back({v["Time"].as<double>(),
                                    v["Name"].as<std::string>(),
                                    Get(v, "Payload", std::string()),
                                    Get(v, "Binding", std::string()),
                                    Get(v, "Method", std::string())});
        if (n["Audio"])
            for (const auto& v : n["Audio"])
            {
                TimelineAudioTrack track;
                track.Bus     = Get(v, "Bus", track.Bus);
                track.Binding = Get(v, "Binding", track.Binding);
                track.Mute    = Get(v, "Mute", track.Mute);
                Sequence(v["Clips"]);
                if (v["Clips"])
                    for (const auto& c : v["Clips"])
                    {
                        const auto fade = [](const YAML::Node& f) -> TimelineAudioFade {
                            if (!f)
                                return {};
                            const auto curve = Get(f, "Curve", std::string("Linear"));
                            if (curve != "Linear" && curve != "EqualPower" && curve != "SCurve")
                                throw std::runtime_error("Timeline: unknown audio fade curve");
                            return {f["Length"].as<double>(),
                                    curve == "EqualPower" ? AudioFadeCurve::EqualPower :
                                    curve == "SCurve"     ? AudioFadeCurve::SCurve :
                                                            AudioFadeCurve::Linear};
                        };
                        track.Clips.push_back({ID(c["Clip"]),
                                               c["Start"].as<double>(),
                                               c["End"].as<double>(),
                                               Get(c, "ClipIn", 0.0),
                                               Get(c, "VolumeDb", 0.f),
                                               fade(c["FadeIn"]),
                                               fade(c["FadeOut"]),
                                               Get(c, "PitchFollowsRate", true)});
                    }
                d.Audio.push_back(std::move(track));
            }
        if (n["CameraCuts"])
            for (const auto& v : n["CameraCuts"])
                d.CameraCuts.push_back(
                    {v["Start"].as<double>(), v["End"].as<double>(), v["Binding"].as<std::string>()});
        Valid(d);
        return d;
    }
    std::variant<std::vector<std::byte>, AssetError> EncodeTimelineProduct(const TimelineData& d)
    {
        try
        {
            YAML::Node n;
            n["magic"]   = "KTLN";
            n["version"] = 6;
            n["data"]    = EncodeTimelineNode(d);
            YAML::Emitter out;
            out.SetDoublePrecision(17);
            out.SetFloatPrecision(9);
            out << n;
            if (!out.good() || out.size() > 16 * 1024 * 1024)
                throw std::runtime_error("Timeline product too large");
            std::vector<std::byte> bytes(out.size());
            std::memcpy(bytes.data(), out.c_str(), out.size());
            return bytes;
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
    }
    std::variant<TimelineData, AssetError> DecodeTimelineProduct(const std::byte* bytes, size_t size)
    {
        try
        {
            if (!bytes || !size || size > 16 * 1024 * 1024)
                throw std::runtime_error("Invalid Timeline product size");
            auto docs = YAML::LoadAll(std::string(reinterpret_cast<const char*>(bytes), size));
            if (docs.size() != 1)
                throw std::runtime_error("Timeline requires one document");
            auto n = docs[0];
            if (n.IsMap() && (n.size() != 3 || !n["magic"] || !n["version"]))
                YamlFields::Check(n, {"magic", "version", "data"});
            if (!n.IsMap() || n.size() != 3 || n["magic"].as<std::string>() != "KTLN")
                throw std::runtime_error("Invalid Timeline product header");
            const auto version = n["version"].as<int>();
            if (version < 1 || version > 6)
                throw std::runtime_error("Unsupported Timeline product version");
            return DecodeTimelineNode(n["data"]);
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
    }
} // namespace Kans
