#include "kspch.h"
#include <cmath>
#include "TileSet.h"
namespace Kans
{
    namespace
    {
        // North, east, south, west, then NE, SE, SW, NW.
        unsigned GateCorners(unsigned bits)
        {
            for (unsigned i = 0; i < 4; ++i)
            {
                unsigned pair = (1u << i) | (1u << ((i + 1) % 4));
                if ((bits & pair) != pair)
                    bits &= ~(16u << i);
            }
            return bits;
        }
    } // namespace
    unsigned TileSet::Variant(unsigned bits)
    {
        static const auto table = [] {
            std::array<unsigned, 256> result {};
            unsigned                  index = 0;
            for (unsigned i = 0; i < 256; ++i)
                if (GateCorners(i) == i)
                    result[i] = index++;
            return result;
        }();
        return table[GateCorners(bits & 255)];
    }
    uint32_t TileSet::Resolve(const TilemapComponent& map, glm::ivec2 p, TileCell cell) const
    {
        const auto& tile = Definition(cell.ID);
        if (tile.Rule != TileRule::None)
        {
            static const glm::ivec2 around[] = {{0, 1}, {1, 0}, {0, -1}, {-1, 0}, {1, 1}, {1, -1}, {-1, -1}, {-1, 1}};
            static const glm::ivec2 hex[]    = {{0, 1}, {1, 0}, {1, -1}, {0, -1}, {-1, 0}, {-1, 1}};
            bool                    six      = map.Grid == TileGrid::Hexagonal;
            unsigned                bits = 0, count = six ? 6 : tile.Rule == TileRule::Sides ? 4 : 8;
            for (unsigned i = 0; i < count; ++i)
            {
                auto step = six ? hex[i] : around[i];
                if (six)
                {
                    if (cell.Flags & 1)
                        step.x = -step.x - step.y;
                    if (cell.Flags & 2)
                        step = {step.x + step.y, -step.y};
                    if (cell.Flags & 8)
                        step = -step;
                }
                else
                {
                    if (map.Grid == TileGrid::Isometric)
                    {
                        if (cell.Flags & 1)
                            std::swap(step.x, step.y);
                        if (cell.Flags & 2)
                            step = {-step.y, -step.x};
                    }
                    else
                    {
                        if (cell.Flags & 1)
                            step.x = -step.x;
                        if (cell.Flags & 2)
                            step.y = -step.y;
                    }
                    for (unsigned n = 0; n < ((cell.Flags >> 2) & 3); ++n)
                        step = {-step.y, step.x};
                }
                auto other = glm::tvec2<int64_t>(p) + glm::tvec2<int64_t>(step);
                if (other.x < INT_MIN || other.y < INT_MIN || other.x > INT_MAX || other.y > INT_MAX)
                    continue;
                auto id = map.Cells.Get(glm::ivec2(other)).ID;
                if (id == cell.ID || (id && !tile.Ground.empty() && Definition(id).Ground == tile.Ground))
                    bits |= 1u << i;
            }
            unsigned offset = count == 8 ? Variant(bits) : bits;
            // A nine-patch at top left, then verticals, horizontals and the isolated tile.
            static constexpr unsigned terrain[] = {6, 14, 12, 4, 7, 15, 13, 5, 3, 11, 9, 1, 2, 10, 8, 0};
            // Blob sheet grouped by the matching side pattern, then by inside corners.
            static constexpr unsigned blob[] = {38,  110, 76,  4,  55, 255, 205, 5,   19,  155, 137, 1,
                                                2,   10,  8,   0,  6,  14,  46,  78,  12,  7,   23,  39,
                                                15,  31,  47,  63, 79, 95,  111, 127, 143, 159, 175, 191,
                                                207, 223, 239, 13, 77, 141, 3,   11,  27,  139, 9};
            if (count == 4 && tile.Layout == TileLayout::Terrain)
                offset = unsigned(std::find(std::begin(terrain), std::end(terrain), bits) - terrain);
            if (count == 8 && tile.Layout == TileLayout::Blob)
                offset = unsigned(std::find(std::begin(blob), std::end(blob), GateCorners(bits)) - blob);
            auto base = Position(cell.ID);
            cell.ID   = Index(base.x + offset % tile.Columns, base.y + offset / tile.Columns);
        }
        return cell.ID;
    }
    uint32_t TileSet::Cached(const TilemapComponent& map, glm::ivec2 p, TileCell cell, TileVariants& cache) const
    {
        if (Definition(cell.ID).Rule == TileRule::None)
            return Animate(cell.ID, map.Time);
        auto [it, fresh] = cache.Values.try_emplace({p.x, p.y});
        if (fresh)
        {
            it->second = Resolve(map, p, cell);
            ++cache.Evaluations;
        }
        return Animate(it->second, map.Time);
    }
    uint32_t TileSet::Display(const TilemapComponent& map, glm::ivec2 p, TileCell cell) const
    {
        return Animate(Resolve(map, p, cell), map.Time);
    }
    uint32_t TileSet::Animate(uint32_t id, double time) const
    {
        const auto& frame = Definition(id);
        if (frame.Frames.empty())
            return id;
        return frame.Frames[size_t(std::fmod(std::abs(time) * frame.FPS, double(frame.Frames.size())))];
    }
} // namespace Kans
