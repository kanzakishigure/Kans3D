#include "TimelineParticleEditing.h"
#include <algorithm>
#include <cmath>

namespace Kans::TimelineParticleEditing
{
    namespace
    {
        std::vector<TimelineParticleSection>* SectionsOf(TimelineData& data, size_t track)
        {
            return track < data.Particles.size() ? &data.Particles[track].Sections : nullptr;
        }
    } // namespace

    std::optional<size_t> AddSection(TimelineData& data, size_t track, double time)
    {
        auto* sections = SectionsOf(data, track);
        if (!sections || !std::isfinite(time) || time < 0 || time >= data.Length)
            return std::nullopt;
        size_t index = 0;
        while (index < sections->size() && (*sections)[index].Start <= time)
        {
            if (time < (*sections)[index].End)
                return std::nullopt; // Inside a section.
            ++index;
        }
        double end = std::min(data.Length, time + 1.0);
        if (index < sections->size())
            end = std::min(end, (*sections)[index].Start);
        if (end - time < MinimumSectionSeconds)
            return std::nullopt;
        TimelineParticleSection section;
        section.Start = time;
        section.End   = end;
        sections->insert(sections->begin() + long(index), section);
        return index;
    }

    bool DragSection(TimelineData&                  data,
                     size_t                         track,
                     size_t                         index,
                     const TimelineParticleSection& original,
                     Edge                           edge,
                     double                         time)
    {
        auto* sections = SectionsOf(data, track);
        if (!sections || index >= sections->size() || !std::isfinite(time))
            return false;
        // The room between the neighbours, inside the timeline.
        const double lower   = index > 0 ? (*sections)[index - 1].End : 0.0;
        const double upper   = index + 1 < sections->size() ? (*sections)[index + 1].Start : data.Length;
        auto&        section = (*sections)[index];
        switch (edge)
        {
            case Edge::Move: {
                const double length = original.End - original.Start;
                section.Start       = std::clamp(time, lower, std::max(lower, upper - length));
                section.End         = section.Start + length;
                break;
            }
            case Edge::Start:
                section.Start = std::clamp(time, lower, std::max(lower, original.End - MinimumSectionSeconds));
                section.End   = original.End;
                break;
            case Edge::End:
                section.Start = original.Start;
                section.End   = std::clamp(time, std::min(upper, original.Start + MinimumSectionSeconds), upper);
                break;
        }
        return true;
    }

    bool DeleteSection(TimelineData& data, size_t track, size_t index)
    {
        auto* sections = SectionsOf(data, track);
        if (!sections || index >= sections->size())
            return false;
        sections->erase(sections->begin() + long(index));
        return true;
    }

    bool SetOnEnd(TimelineData& data, size_t track, size_t index, TimelineParticleOnEnd onEnd)
    {
        auto* sections = SectionsOf(data, track);
        if (!sections || index >= sections->size())
            return false;
        (*sections)[index].OnEnd = onEnd;
        return true;
    }
} // namespace Kans::TimelineParticleEditing
