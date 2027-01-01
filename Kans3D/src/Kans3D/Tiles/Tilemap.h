#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <array>
#include <map>
#include <memory>
#include <vector>
#include <glm/glm.hpp>
#include "Kans3D/Asset/Asset.h"
#include "Kans3D/Scene/Components/Light2D.h"

namespace Kans
{
    class ComponentRegistry;
    class Scene;
    class Entity;
    class TileSet;
    struct TileVariants;
    KANS_API void RegisterTilemap(ComponentRegistry&);
    enum class TileGrid
    {
        Square,
        Isometric,
        Hexagonal
    };
    struct TileCell
    {
        // The column and row stay fixed when a sheet gains or loses columns.
        uint32_t ID    = 0;
        uint8_t  Flags = 0;
        bool     operator==(TileCell other) const { return ID == other.ID && Flags == other.Flags; }
        bool     operator!=(TileCell other) const { return !(*this == other); }
    };
    struct TileChunk
    {
        static constexpr int              Side = 32;
        std::array<TileCell, Side * Side> Cells {};
        unsigned                          Count = 0;
        bool                              operator==(const TileChunk& other) const { return Cells == other.Cells; }
    };
    using TileKey = std::pair<int, int>;
    class TileCells
    {
    public:
        using Blocks = std::map<TileKey, std::shared_ptr<TileChunk>>;
        const Blocks&                         Chunks() const { return *m_Data; }
        static TileKey                        Key(glm::ivec2 p);
        KANS_API TileCell                     Get(glm::ivec2 p) const;
        KANS_API bool                         Set(glm::ivec2 p, TileCell value);
        KANS_API void                         Fill(glm::ivec2 a, glm::ivec2 b, TileCell value);
        bool                                  operator==(const TileCells&) const;
        KANS_API std::string                  Encode() const;
        mutable std::shared_ptr<TileVariants> Variants;
        const void*                           Identity() const { return m_Data.get(); }
        static KANS_API TileCells             Decode(const std::string&);

    private:
        std::shared_ptr<Blocks> m_Data = std::make_shared<Blocks>();
    };
    struct TileVariants
    {
        const void*                  Owner = nullptr;
        std::weak_ptr<const TileSet> Source;
        TileGrid                     Grid {};
        std::map<TileKey, uint32_t>  Values;
        size_t                       Evaluations = 0;
    };
    struct TilemapComponent
    {
        AssetID        Set, Material;
        glm::vec4      Color {1};
        glm::vec2      CellSize {1};
        TileGrid       Grid      = TileGrid::Square;
        bool           Collision = true;
        SpriteLighting Lighting  = SpriteLighting::Material;
        uint32_t       SortingLayer = 0;
        int            SortingOrder = 0, MaskInteraction = 0;
        TileCells      Cells;
        double         Time = 0;
        // Retain an unreadable component so saving another object cannot erase it.
        std::string InvalidSource, Error;
        bool        operator==(const TilemapComponent& t) const
        {
            return Set == t.Set && Material == t.Material && Color == t.Color && CellSize == t.CellSize &&
                   Grid == t.Grid && Collision == t.Collision && Lighting == t.Lighting &&
                   SortingLayer == t.SortingLayer && SortingOrder == t.SortingOrder &&
                   MaskInteraction == t.MaskInteraction && Cells == t.Cells && InvalidSource == t.InvalidSource;
        }
        static KANS_API TilemapComponent Resolved(Scene&, Entity);
        KANS_API glm::vec2 Center(glm::ivec2 p) const;
        KANS_API glm::ivec2 Locate(glm::vec2 point) const;
        KANS_API std::vector<glm::vec2> Outline(glm::ivec2 p) const;
    };
} // namespace Kans
