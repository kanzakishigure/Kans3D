#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>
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
    KANS_EDITOR_API std::optional<size_t> AddSection(TimelineData& data, size_t track, double time);

    // What a drag on a section changes.
    enum class Edge
    {
        Move,  // Start and End together; `time` is the new start.
        Start, // Trims the start.
        End,   // Trims the end.
    };
    // Applies a drag of `edge` to `time` on section `index`, starting from `original` (the section when the drag
    // began). The section stays within the timeline, between its neighbours and at least the minimum length long;
    // an end that reaches a bound takes the bound's exact value. True only when Start or End changed.
    KANS_EDITOR_API bool DragSection(TimelineData&                  data,
                                     size_t                         track,
                                     size_t                         index,
                                     const TimelineParticleSection& original,
                                     Edge                           edge,
                                     double                         time);

    // Removes section `index`; false when there is no such section.
    KANS_EDITOR_API bool DeleteSection(TimelineData& data, size_t track, size_t index);

    // What the particles do when section `index` ends; false when there is no such section.
    KANS_EDITOR_API bool SetOnEnd(TimelineData& data, size_t track, size_t index, TimelineParticleOnEnd onEnd);

    // Which section a press at `mouseX` picks in a lane, from the sections' screen spans [Start, End) (pixels, in
    // order): at most one section and one part. A section narrower than MinimumHitPixels keeps a move target of
    // that width around its centre, with its trims only outside it. Inside a body beats an edge; between edges the
    // nearest wins, preferring the section the cursor is inside, then the earlier one.
    inline constexpr float EdgeHitPixels = 5.0f, MinimumHitPixels = 12.0f;
    struct SectionHit
    {
        size_t Section = 0;
        Edge   Part    = Edge::Move;
    };
    KANS_EDITOR_API std::optional<SectionHit> HitSection(const std::vector<std::pair<float, float>>& spans,
                                                         float                                       mouseX);
} // namespace Kans::TimelineParticleEditing
