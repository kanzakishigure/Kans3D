#pragma once
#include "TileSet.h"

namespace Kans
{
    inline glm::ivec2 TileNeighbour(bool hex, size_t side)
    {
        const glm::ivec2 square[] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
        const glm::ivec2 axial[]  = {{1, -1}, {1, 0}, {0, 1}, {-1, 1}, {-1, 0}, {0, -1}};
        return hex ? axial[side] : square[side];
    }

    inline bool TileSolid(TileShape shape) { return shape == TileShape::Full || shape == TileShape::Outline; }

    // Both the Box2D contour and the light blocker use the same face order and one-way transforms.
    template<class Occupied, class Emit>
    void
    TileBoundary(const std::vector<glm::vec2>& vertices, TileCell c, bool one, bool hex, Occupied occupied, Emit emit)
    {
        for (size_t i = 0; i < vertices.size(); ++i)
        {
            auto delta = TileNeighbour(hex, i);
            if (!one && occupied(delta))
                continue;
            glm::ivec2 a(vertices[i]), b(vertices[(i + 1) % vertices.size()]);
            if (one)
            {
                if (a.y + b.y <= 0)
                    continue;
                for (auto v : {&a, &b})
                {
                    if (c.Flags & 1)
                        v->x = -v->x;
                    if (c.Flags & 2)
                        v->y = -v->y;
                    for (unsigned j = 0; j < ((c.Flags >> 2) & 3); ++j)
                        *v = {-v->y, v->x};
                }
                if (bool(c.Flags & 1) != bool(c.Flags & 2))
                    std::swap(a, b);
            }
            emit(a, b);
        }
    }

    inline std::vector<glm::vec2>
    TilePolygon(const TilemapComponent& map, glm::ivec2 p, const TileDefinition& tile, TileCell cell)
    {
        auto points = tile.Polygon;
        for (auto& point : points)
        {
            if (cell.Flags & 1)
                point.x = -point.x;
            if (cell.Flags & 2)
                point.y = -point.y;
            for (unsigned n = 0; n < ((cell.Flags >> 2) & 3); ++n)
                point = {-point.y, point.x};
            point = map.Center(p) + point * map.CellSize;
        }
        return points;
    }
} // namespace Kans
