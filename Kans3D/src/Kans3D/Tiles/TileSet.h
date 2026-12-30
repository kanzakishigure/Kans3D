#pragma once
#include "Tilemap.h"
namespace Kans
{
    enum class TileShape
    {
        None,
        Full,
        Outline,
        Polygon,
        OneWay
    };
    enum class TileRule
    {
        None,
        Sides,
        Corners
    };
    enum class TileLayout
    {
        Numeric,
        Terrain,
        Blob
    };
    struct TileDefinition
    {
        TileShape                          Shape = TileShape::None;
        std::vector<glm::vec2>             Polygon;
        float                              Weight = 1;
        float                              FPS    = 8;
        std::vector<uint32_t>              Frames;
        std::map<std::string, std::string> Values;
        TileLayout                         Layout  = TileLayout::Numeric;
        TileRule                           Rule    = TileRule::None;
        unsigned                           Columns = 4;
        std::string                        Ground;
    };
    class TileSet final : public Asset
    {
    public:
        static AssetType                   GetStaticType() { return AssetType::TileSet; }
        AssetType                          GetAssetType() const override { return GetStaticType(); }
        AssetID                            Picture;
        bool                               Sprite = false;
        glm::uvec2                         Size {16}, Gap {}, Margin {};
        std::map<uint32_t, TileDefinition> Tiles;
        static uint32_t                    Index(unsigned column, unsigned row);
        static glm::uvec2                  Position(uint32_t id);
        glm::uvec2                         Dimensions(glm::uvec2 pixels) const;
        glm::vec4             UV(uint32_t id, glm::uvec4 region, glm::uvec2 pixels, bool nearest = false) const;
        const TileDefinition& Definition(uint32_t id) const;
        uint32_t              Resolve(const TilemapComponent&, glm::ivec2, TileCell) const;
        uint32_t              Animate(uint32_t id, double time) const;
        uint32_t              Cached(const TilemapComponent&, glm::ivec2, TileCell, TileVariants&) const;
        static unsigned       Variant(unsigned bits);
        uint32_t              Display(const TilemapComponent&, glm::ivec2, TileCell) const;
        std::string           Encode() const;
        static Ref<TileSet>   Decode(const std::string&);
    };
} // namespace Kans
