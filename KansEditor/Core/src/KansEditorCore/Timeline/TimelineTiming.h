#pragma once
#include <type_traits>
#include "Kans3D/Timeline/Timeline.h"

namespace Kans::TimelineTiming
{
    template<class T>
    double ItemTime(const T& item)
    {
        if constexpr (std::is_same_v<T, TimelineKey> || std::is_same_v<T, SpaceSwitchKey> ||
                      std::is_same_v<T, TimelineEvent> || std::is_same_v<T, TempoMarker>)
            return item.Time;
        else
            return item.Start;
    }
    template<class T>
    double ItemEnd(const T& item)
    {
        if constexpr (std::is_same_v<T, TimelineKey> || std::is_same_v<T, SpaceSwitchKey> ||
                      std::is_same_v<T, TimelineEvent> || std::is_same_v<T, TempoMarker>)
            return item.Time;
        else
            return item.End;
    }
    template<class T>
    void Retime(T& item, double start, double factor)
    {
        if constexpr (std::is_same_v<T, TimelineKey> || std::is_same_v<T, SpaceSwitchKey> ||
                      std::is_same_v<T, TimelineEvent> || std::is_same_v<T, TempoMarker>)
        {
            item.Time = start;
            if constexpr (std::is_same_v<T, TimelineKey>)
            {
                item.InTangent /= float(factor);
                item.OutTangent /= float(factor);
            }
            if constexpr (std::is_same_v<T, SpaceSwitchKey>)
                item.Transition *= factor;
            if constexpr (std::is_same_v<T, TempoMarker>)
                item.BPM /= factor;
        }
        else
        {
            item.End   = start + (item.End - item.Start) * factor;
            item.Start = start;
            if constexpr (std::is_same_v<T, TimelineSubsequence> || std::is_same_v<T, TimelineGeometrySection>)
                item.Rate /= factor;
            if constexpr (std::is_same_v<T, TimelineAnimationSection>)
            {
                item.Speed /= factor;
                item.BlendIn *= factor;
                item.BlendOut *= factor;
            }
            if constexpr (std::is_same_v<T, TimelinePatternClip>)
            {
                item.PeriodScale *= factor;
                item.BlendIn *= factor;
                item.BlendOut *= factor;
            }
            if constexpr (std::is_same_v<T, TimelineAudioClip>)
            {
                item.FadeIn.Length *= factor;
                item.FadeOut.Length *= factor;
            }
        }
    }
} // namespace Kans::TimelineTiming
