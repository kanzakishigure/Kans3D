#pragma once
#include "Timeline.h"

namespace Kans
{
    inline double TimelinePatternPhase(const TimelinePatternClip& clip, const TimelinePattern& pattern,
                                       const TempoMap& tempo, double time, double delay)
    {
        double elapsed = time - clip.Start;
        if (!tempo.empty())
        {
            double bpm = tempo.front().BPM, cursor = clip.Start;
            elapsed = 0;
            for (auto& marker : tempo)
            {
                if (marker.Time >= time)
                    break;
                if (marker.Time > cursor)
                {
                    elapsed += (marker.Time - cursor) * bpm / 60;
                    cursor = marker.Time;
                }
                bpm = marker.BPM;
            }
            elapsed += (time - cursor) * bpm / 60;
        }
        double phase = elapsed / (pattern.Period * clip.PeriodScale) + clip.PhaseOffset - delay;
        return phase - std::floor(phase);
    }
} // namespace Kans
