#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <optional>
#include <random>
#include "TileSet.h"
namespace Kans
{
    enum class TileTool
    {
        Brush,
        Rectangle,
        Line,
        Fill,
        Erase,
        Pick,
        Select,
        Move,
        Random
    };
    struct TileBrush
    {
        TileTool                                     Tool = TileTool::Brush;
        std::vector<std::pair<glm::ivec2, TileCell>> Stamp {{{}, {1, 0}}};
        glm::ivec2                                   Anchor {}, End {};
        std::mt19937                                 Random {std::random_device {}()};
        std::optional<TileCells>                     Selection;
        bool   Selected(const TileCells& cells) const { return Selection && Selection->Identity() == cells.Identity(); }
        KANS_API void Stroke(TilemapComponent&, const TileSet&, glm::ivec2 a, glm::ivec2 b);
        size_t Flood(TilemapComponent&, glm::ivec2 start, TileCell replacement);
    };
} // namespace Kans
