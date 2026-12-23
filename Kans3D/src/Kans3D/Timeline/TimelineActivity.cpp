#include "kspch.h"
#include <cmath>
#include "Timeline.h"

namespace Kans
{
    double TimelineMap(const TimelineCurve& curve, double time, double* rate)
    {
        const auto& keys = curve.Keys;
        if (rate)
            *rate = 1;
        if (keys.empty())
            return time;
        if (rate)
            *rate = 0;
        if (time < keys.front().Time)
            return keys.front().Value.x;
        if (time >= keys.back().Time)
            return keys.back().Value.x;
        auto it = std::upper_bound(keys.begin(), keys.end(), time, [](double t, const auto& k) { return t < k.Time; });
        const auto& a  = it[-1];
        const auto& b  = *it;
        double      dt = b.Time - a.Time, u = (time - a.Time) / dt, v = 1 - u, x = a.Value.x, y = b.Value.x;
        if (a.Interpolation == TimelineInterpolation::Linear)
        {
            if (rate)
                *rate = (y - x) / dt;
            return x + (y - x) * u;
        }
        double p = x + a.OutTangent.x * dt / 3, q = y - b.InTangent.x * dt / 3;
        if (rate)
            *rate = 3 * (v * v * (p - x) + 2 * u * v * (q - p) + u * u * (y - q)) / dt;
        return x * v * v * v + 3 * p * v * v * u + 3 * q * v * u * u + y * u * u * u;
    }
    double TimelineSubsequence::Elapsed(double time) const
    {
        return TimelineMap(Warp, std::clamp(time - Start, 0.0, End - Start)) * Rate;
    }
    std::optional<double> TimelineSubsequence::Local(double time, double length, double parentLength) const
    {
        double out = TrimOut ? TrimOut : length, span = out - TrimIn;
        const bool endpoint = time == End && End == parentLength;
        if (time < Start || span <= 0 || (time >= End && !Hold && !endpoint))
            return {};
        double elapsed = Elapsed(time);
        if (Loops && elapsed >= span * Loops)
            return Hold || (endpoint && elapsed == span * Loops) ? std::optional<double>(out) : std::nullopt;
        double phase = std::fmod(elapsed, span);
        if (time >= End && elapsed > 0 && phase == 0)
            return out;
        return TrimIn + phase;
    }
    AnimationValidation ValidateTimelineTree(const TimelineData& data, AssetID root, const TimelineResolver& resolve)
    {
        std::set<AssetID> path {root};
        size_t            count = 0;
        auto              error = [](std::string message) -> AnimationValidation {
            return AssetError {AssetErrorCode::InvalidData, "Timeline: " + message};
        };
        auto visit = [&](auto&& self, const TimelineData& d) -> AnimationValidation {
            auto valid = ValidateTimeline(d);
            if (valid.index())
                return valid;
            for (auto& s : d.Subsequences)
            {
                if (!path.insert(s.Child).second)
                    return error("subsequence cycle at " + s.Child.ToString());
                if (path.size() > 9 || ++count > 4096)
                    return error("subsequence depth or instance limit exceeded");
                auto asset = resolve(s.Child);
                if (!asset)
                    return error("missing subsequence " + s.Child.ToString());
                auto& child = asset->GetData();
                if (s.TrimIn >= child.Length || s.TrimOut > child.Length)
                    return error("subsequence trim exceeds duration");
                auto result = self(self, child);
                if (result.index())
                    return result;
                path.erase(s.Child);
            }
            return {};
        };
        return visit(visit, data);
    }
    TimelineActiveSections TimelineSectionsAt(const TimelineData& data, double time, bool loop)
    {
        TimelineActiveSections result;
        if (!std::isfinite(time) || !std::isfinite(data.Length) || data.Length < 0)
            return result;
        time               = std::max(0.0, time);
        result.Time        = loop && data.Length > 0 ? std::fmod(time, data.Length) : std::min(time, data.Length);
        result.Time        = std::clamp(TimelineMap(data.Warp, result.Time), 0.0, data.Length);
        const auto collect = [&](const auto& sections, bool hold = true) {
            std::vector<size_t> active;
            for (size_t i = 0; i < sections.size(); ++i)
                if (TimelineRange {sections[i].Start, sections[i].End}.Contains(result.Time, hold ? data.Length : -1))
                    active.push_back(i);
            return active;
        };
        for (const auto& track : data.Activations)
            result.Activations.push_back(collect(track.Ranges));
        for (const auto& track : data.Animations)
            result.Animations.push_back(collect(track.Clips));
        for (const auto& track : data.Particles)
            result.Particles.push_back(collect(track.Sections, false));
        for (const auto& track : data.Audio)
            result.Audio.push_back(collect(track.Clips, false));
        result.CameraCuts = collect(data.CameraCuts);
        return result;
    }
} // namespace Kans
