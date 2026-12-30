#include "kspch.h"
#include <cmath>
#include "TileSet.h"

namespace Kans
{
    glm::vec2 TilemapComponent::Center(glm::ivec2 p) const
    {
        float x = float(p.x), y = float(p.y);
        if (Grid == TileGrid::Isometric)
            return CellSize * glm::vec2((x - y) * .5f, (x + y) * .5f);
        if (Grid == TileGrid::Hexagonal)
            return CellSize * glm::vec2(x + y * .5f, .75f * y);
        return CellSize * glm::vec2(p);
    }
    glm::ivec2 TilemapComponent::Locate(glm::vec2 point) const
    {
        auto q = point / CellSize;
        if (Grid == TileGrid::Isometric)
            q = {q.x + q.y, q.y - q.x};
        if (Grid == TileGrid::Hexagonal)
        {
            // Round axial coordinates on the plane x + y + z = 0.
            q.y /= .75f;
            q.x -= .5f * q.y;
            glm::vec3 cube(q, -q.x - q.y), rounded = glm::round(cube), error = glm::abs(cube - rounded);
            if (error.x > error.y && error.x > error.z)
                rounded.x = -rounded.y - rounded.z;
            else if (error.y > error.z)
                rounded.y = -rounded.x - rounded.z;
            q = glm::vec2(rounded);
        }
        auto cell = [](double v) {
            if (!std::isfinite(v))
                return 0;
            return int(std::clamp(std::floor(v + .5), double(INT_MIN), double(INT_MAX)));
        };
        return {cell(q.x), cell(q.y)};
    }
    std::vector<glm::vec2> TilemapComponent::Outline(glm::ivec2 p) const
    {
        std::vector<glm::vec2> points;
        if (Grid == TileGrid::Isometric)
            points = {{0, -.5f}, {.5f, 0}, {0, .5f}, {-.5f, 0}};
        else if (Grid == TileGrid::Hexagonal)
            points = {{0, -.5f}, {.5f, -.25f}, {.5f, .25f}, {0, .5f}, {-.5f, .25f}, {-.5f, -.25f}};
        else
            points = {{-.5f, -.5f}, {.5f, -.5f}, {.5f, .5f}, {-.5f, .5f}};
        auto center = Center(p);
        for (auto& v : points)
            v = center + v * CellSize;
        return points;
    }
} // namespace Kans
