#include "kspch.h"
#include "TileBrush.h"
namespace Kans
{
    namespace
    {
        template<class F>
        void VisitCell(int64_t x, int64_t y, F apply)
        {
            if (x >= INT_MIN && x <= INT_MAX && y >= INT_MIN && y <= INT_MAX)
                apply(glm::ivec2(int(x), int(y)));
        }
    } // namespace
    size_t TileBrush::Flood(TilemapComponent& map, glm::ivec2 start, TileCell replacement)
    {
        auto& cells  = map.Cells;
        auto  source = cells.Get(start);
        if (source == replacement)
            return 0;
        // An empty infinite exterior has no finite fill. Bound empty fills to the selected rectangle.
        auto inside = [&](glm::ivec2 p) {
            for (int i = 0; i < 2; ++i)
                if ((p[i] < Anchor[i] && p[i] < End[i]) || (p[i] > Anchor[i] && p[i] > End[i]))
                    return false;
            return true;
        };
        if (!source.ID && (!Selected(cells) || !inside(start)))
            return cells.Set(start, replacement);
        std::vector<glm::ivec2> queue {start};
        cells.Set(start, replacement);
        constexpr int deltas[][2] = {{0, 1}, {1, 0}, {0, -1}, {-1, 0}, {1, -1}, {-1, 1}};
        for (size_t i = 0; i < queue.size(); ++i)
        {
            auto p = queue[i];
            for (int j = 0; j < (map.Grid == TileGrid::Hexagonal ? 6 : 4); ++j)
                VisitCell(int64_t(p.x) + deltas[j][0], int64_t(p.y) + deltas[j][1], [&](glm::ivec2 q) {
                    if ((source.ID || inside(q)) && cells.Get(q) == source && cells.Set(q, replacement))
                        queue.push_back(q);
                });
        }
        return queue.size();
    }
    void TileBrush::Stroke(TilemapComponent& map, const TileSet& tiles, glm::ivec2 a, glm::ivec2 b)
    {
        auto& cells = map.Cells;
        if (Tool == TileTool::Select)
        {
            Selection = cells;
            Anchor    = a;
            End       = b;
            return;
        }
        if (Tool == TileTool::Pick)
        {
            Stamp = {{{}, cells.Get(b)}};
            Tool  = TileTool::Brush;
            return;
        }
        if (Stamp.empty())
            return;
        if (Tool == TileTool::Fill)
        {
            Flood(map, b, Stamp.front().second);
            return;
        }
        if (Tool == TileTool::Move)
        {
            if (!Selected(cells))
                return;
            auto before  = cells;
            auto delta   = glm::tvec2<int64_t>(b) - glm::tvec2<int64_t>(a);
            auto canMove = [&](glm::ivec2 p) {
                auto q = glm::tvec2<int64_t>(p) + delta;
                return q.x >= INT_MIN && q.x <= INT_MAX && q.y >= INT_MIN && q.y <= INT_MAX;
            };
            if (!canMove(Anchor) || !canMove(End))
                return;
            cells.Fill(Anchor, End, {});
            for (int64_t y = (Anchor.y < End.y ? Anchor.y : End.y); y <= Anchor.y || y <= End.y; ++y)
                for (int64_t x = (Anchor.x < End.x ? Anchor.x : End.x); x <= Anchor.x || x <= End.x; ++x)
                    VisitCell(
                        x + delta.x, y + delta.y, [&](glm::ivec2 p) { cells.Set(p, before.Get({int(x), int(y)})); });
            Anchor    = glm::ivec2(glm::tvec2<int64_t>(Anchor) + delta);
            End       = glm::ivec2(glm::tvec2<int64_t>(End) + delta);
            Selection = cells;
            return;
        }
        if (Tool == TileTool::Rectangle)
        {
            if (Stamp.size() == 1)
            {
                cells.Fill(a, b, Stamp.front().second);
                return;
            }
            if (a.x > b.x)
                std::swap(a.x, b.x);
            if (a.y > b.y)
                std::swap(a.y, b.y);
            int64_t width = 1, height = 1;
            for (const auto& part : Stamp)
            {
                if (part.first.x >= width)
                    width = int64_t(part.first.x) + 1;
                if (-int64_t(part.first.y) >= height)
                    height = 1 - int64_t(part.first.y);
            }
            for (int64_t y = b.y; y >= a.y; y -= height)
                for (int64_t x = a.x; x <= b.x; x += width)
                    for (const auto& part : Stamp)
                        VisitCell(x + part.first.x, y + part.first.y, [&](glm::ivec2 p) {
                            if (p.x <= b.x && p.y >= a.y && p.x >= a.x && p.y <= b.y)
                                cells.Set(p, part.second);
                        });
            return;
        }
        std::vector<double> weights;
        if (Tool == TileTool::Random)
            for (auto& part : Stamp)
                weights.push_back(tiles.Definition(part.second.ID).Weight);
        if (!weights.empty() && std::all_of(weights.begin(), weights.end(), [](double w) { return w == 0; }))
            return;
        std::discrete_distribution<size_t> choose(weights.begin(), weights.end());
        int64_t dx = std::abs(int64_t(b.x) - a.x), dy = -std::abs(int64_t(b.y) - a.y), error = dx + dy;
        auto    paint = [&](glm::ivec2 a) {
            if (Tool == TileTool::Erase)
                cells.Set(a, {});
            else if (Tool == TileTool::Random)
                cells.Set(a, Stamp[choose(Random)].second);
            else
                for (auto& part : Stamp)
                    VisitCell(int64_t(a.x) + part.first.x, int64_t(a.y) + part.first.y, [&](glm::ivec2 p) {
                        cells.Set(p, part.second);
                    });
        };
        if (map.Grid == TileGrid::Hexagonal)
        {
            const int64_t dz    = std::abs(int64_t(b.x) - a.x + int64_t(b.y) - a.y);
            const auto    count = (dx > -dy ? dx : -dy) > dz ? (dx > -dy ? dx : -dy) : dz;
            for (int64_t i = 0; i <= count; ++i)
            {
                auto       q = glm::mix(glm::dvec2(a), glm::dvec2(b), count ? double(i) / count : 0.);
                glm::dvec3 cube(q, -q.x - q.y);
                // Use a fixed tie break, including when drawing backwards through zero.
                cube += glm::dvec3(.000001, .000001, -.000002);
                auto r = glm::round(cube), error = glm::abs(cube - r);
                if (error.x > error.y && error.x > error.z)
                    r.x = -r.y - r.z;
                else if (error.y > error.z)
                    r.y = -r.x - r.z;
                paint(glm::ivec2(r));
            }
            return;
        }
        while (true)
        {
            paint(a);
            if (a == b)
                break;
            auto twice = 2 * error;
            if (twice >= dy)
            {
                error += dy;
                a.x += a.x < b.x ? 1 : -1;
            }
            if (twice <= dx)
            {
                error += dx;
                a.y += a.y < b.y ? 1 : -1;
            }
        }
    }
} // namespace Kans
