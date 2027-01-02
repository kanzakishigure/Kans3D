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
        const auto   before  = section;
        switch (edge)
        {
            case Edge::Move: {
                const double length = original.End - original.Start;
                section.Start       = std::clamp(time, lower, std::max(lower, upper - length));
                // Against the upper bound the end is the bound itself: Start + length may round past it.
                section.End = section.Start + length >= upper || time >= upper - length ? upper : section.Start + length;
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
        return section.Start != before.Start || section.End != before.End;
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

    std::optional<SectionHit> HitSection(const std::vector<std::pair<float, float>>& spans, float mouseX)
    {
        std::optional<SectionHit> best;
        float                     bestDistance = 0.0f;
        const auto consider = [&](size_t section, Edge part, float distance) {
            // Ties keep the earlier candidate (sections are visited in order).
            if (!best || distance < bestDistance)
            {
                best         = SectionHit {section, part};
                bestDistance = distance;
            }
        };
        for (size_t i = 0; i < spans.size(); ++i)
        {
            const auto [a, b] = spans[i];
            // The move target: the body between the trims, at least MinimumHitPixels wide around the centre.
            float bodyFrom = a + EdgeHitPixels, bodyTo = b - EdgeHitPixels;
            if (bodyTo - bodyFrom < MinimumHitPixels)
            {
                const float centre = (a + b) * 0.5f;
                bodyFrom           = centre - MinimumHitPixels * 0.5f;
                bodyTo             = centre + MinimumHitPixels * 0.5f;
            }
            const float startEdge = std::min(a, bodyFrom), endEdge = std::max(b, bodyTo);
            if (mouseX >= bodyFrom && mouseX <= bodyTo)
                consider(i, Edge::Move, -1.0f); // Inside a body: before any edge.
            else if (mouseX >= startEdge - 3.0f && mouseX < bodyFrom)
                // Inside the section counts as nearer than the same distance outside it.
                consider(i, Edge::Start, mouseX >= startEdge ? mouseX - startEdge : startEdge - mouseX + 0.5f);
            else if (mouseX > bodyTo && mouseX <= endEdge + 3.0f)
                consider(i, Edge::End, mouseX <= endEdge ? endEdge - mouseX : mouseX - endEdge + 0.5f);
        }
        return best;
    }
} // namespace Kans::TimelineParticleEditing
