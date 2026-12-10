#pragma once
#include <cstddef>
#include <optional>
#include "Kans3D/Timeline/Timeline.h"

// Editing the sections (clips) of a timeline's particle tracks in the Timeline window. No UI.
// A track's sections stay sorted, inside the timeline and apart from each other, as ValidateTimeline requires.
namespace Kans::TimelineParticleEditing
{
    // Shortest section a trim leaves (seconds).
    inline constexpr double MinimumSectionSeconds = 1.0 / 240.0;

    // Adds a section to particle track `track` at `time` with the active-range default length: one second, cut at
    // the timeline's end and at the next section. Refused (nullopt, data unchanged) inside another section, outside
    // the timeline or where less than the minimum length fits. Returns the new section's index.
    std::optional<size_t> AddSection(TimelineData& data, size_t track, double time);

    // What a drag on a section changes.
    enum class Edge
    {
        Move,  // Start and End together; `time` is the new start.
        Start, // Trims the start.
        End,   // Trims the end.
    };
    // Applies a drag of `edge` to `time` on section `index`, starting from `original` (the section when the drag
    // began). The section stays within the timeline, between its neighbours and at least the minimum length long.
    // False when there is no such section.
    bool DragSection(TimelineData&                  data,
                     size_t                         track,
                     size_t                         index,
                     const TimelineParticleSection& original,
                     Edge                           edge,
                     double                         time);

    // Removes section `index`; false when there is no such section.
    bool DeleteSection(TimelineData& data, size_t track, size_t index);

    // What the particles do when section `index` ends; false when there is no such section.
    bool SetOnEnd(TimelineData& data, size_t track, size_t index, TimelineParticleOnEnd onEnd);
} // namespace Kans::TimelineParticleEditing
