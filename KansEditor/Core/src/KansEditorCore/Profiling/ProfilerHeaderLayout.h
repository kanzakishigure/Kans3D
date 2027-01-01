#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <vector>

// Where the Profiler's header items go at a given width: items flow left to right and wrap onto the next row when
// they do not fit; only when an item does not fit even alone on a row do low-priority items shrink or hide, one
// level at a time. No UI.
namespace Kans::FrameProfiling
{
    struct HeaderItem
    {
        float Width   = 0.0f; // Full width.
        float Reduced = 0.0f; // Width from level ReduceAt on (0: hidden).
        int   ReduceAt = 0;    // Hiding level that reduces it (1 first, 2 next...; 0: never).
        float Gap      = 0.0f; // Space before it when it follows another item on its row.
        bool  NewRow   = false; // Starts a row of its own.
        bool  AlignRight = false; // Last on its row: pushed to the row's right end.
    };
    struct HeaderPlacement
    {
        bool  Visible = true;
        bool  Reduced = false; // Shown at its reduced width (or hidden).
        int   Row     = 0;
        float X = 0.0f, Width = 0.0f;
    };
    struct HeaderLayout
    {
        std::vector<HeaderPlacement> Items; // One per input item, in order.
        int                          Rows  = 0;
        int                          Level = 0; // Hiding levels applied.
    };
    KANS_EDITOR_API HeaderLayout LayoutHeader(const std::vector<HeaderItem>& items, float available);

    // The Profiler's hiding levels, lowest priority first (FrameDetail: "Frame N (…)" shortens to "Frame N").
    inline constexpr int HideTracyAddress = 1, HideLegendText = 2, HideFrameDetail = 3, HideFrameCount = 4;
} // namespace Kans::FrameProfiling
