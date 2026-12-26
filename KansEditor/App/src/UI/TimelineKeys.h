#pragma once
#include <algorithm>
#include <cmath>
#include "Kans3D/Timeline/TimelineCurve.h"
namespace Kans::TimelineKeys
{
    // Inserts (or replaces) the key at `time`, keeping the keys ordered.
    inline void SetKey(TimelineCurve& curve, double time, glm::vec4 value, bool inherit = false)
    {
        for (auto& key : curve.Keys)
            if (std::abs(key.Time - time) < 1e-6)
            {
                key.Value = value;
                return;
            }
        TimelineKey key;
        key.Time  = time;
        key.Value = value;
        auto at   = std::upper_bound(
            curve.Keys.begin(), curve.Keys.end(), time, [](double t, const TimelineKey& k) { return t < k.Time; });
        if (inherit && !curve.Keys.empty())
            key.Interpolation = (at == curve.Keys.begin() ? at : std::prev(at))->Interpolation;
        curve.Keys.insert(at, key);
    }

    inline double Snap(double time, double fps) { return std::round(time * fps) / fps; }
} // namespace Kans::TimelineKeys
