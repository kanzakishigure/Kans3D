#include "ProfilerHeaderLayout.h"
#include <algorithm>

namespace Kans::FrameProfiling
{
    namespace
    {
        float WidthAt(const HeaderItem& item, int level)
        {
            return item.ReduceAt > 0 && level >= item.ReduceAt ? item.Reduced : item.Width;
        }
    } // namespace

    HeaderLayout LayoutHeader(const std::vector<HeaderItem>& items, float available)
    {
        HeaderLayout layout;
        int          last = 0;
        for (const auto& item : items)
            last = std::max(last, item.ReduceAt);
        // Wrapping comes first: a level applies only while some item is wider than a whole row.
        for (; layout.Level < last; ++layout.Level)
        {
            bool fits = true;
            for (const auto& item : items)
                fits = fits && WidthAt(item, layout.Level) <= available;
            if (fits)
                break;
        }

        layout.Items.resize(items.size());
        int   row = 0, lastOnRow = -1;
        float x = 0.0f;
        const auto alignRight = [&](int index) {
            if (index < 0 || !items[size_t(index)].AlignRight)
                return;
            auto& placed = layout.Items[size_t(index)];
            placed.X     = std::max(placed.X, available - placed.Width);
        };
        for (size_t i = 0; i < items.size(); ++i)
        {
            const auto& item   = items[i];
            auto&       placed = layout.Items[i];
            placed.Reduced     = item.ReduceAt > 0 && layout.Level >= item.ReduceAt;
            placed.Width       = WidthAt(item, layout.Level);
            if (placed.Width <= 0.0f)
            {
                placed.Visible = false;
                continue;
            }
            const bool rowStart = lastOnRow < 0;
            float      gap      = rowStart ? 0.0f : item.Gap;
            if (!rowStart && (item.NewRow || x + gap + placed.Width > available))
            {
                alignRight(lastOnRow);
                ++row;
                x         = 0.0f;
                gap       = 0.0f;
                lastOnRow = -1;
            }
            placed.Row = row;
            placed.X   = x + gap;
            x          = placed.X + placed.Width;
            lastOnRow  = int(i);
        }
        alignRight(lastOnRow);
        layout.Rows = lastOnRow < 0 && row == 0 ? 0 : row + 1;
        return layout;
    }
} // namespace Kans::FrameProfiling
