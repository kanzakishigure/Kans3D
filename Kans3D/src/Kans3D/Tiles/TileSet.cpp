#include "kspch.h"
#include "TileSet.h"
#include <cmath>
#include <yaml-cpp/yaml.h>
namespace Kans
{
    uint32_t TileSet::Index(unsigned column, unsigned row)
    {
        return column < 65536 && row < 65536 ? (row << 16) + column + 1 : 0;
    }
    glm::uvec2 TileSet::Position(uint32_t id) { return {(id - 1) & 65535, (id - 1) >> 16}; }
    glm::uvec2 TileSet::Dimensions(glm::uvec2 pixels) const
    {
        glm::uvec2 result {};
        for (int i = 0; i < 2; ++i)
            if (Size[i] && pixels[i] >= 2ull * Margin[i] + Size[i])
                result[i] = 1 + unsigned((pixels[i] - 2 * Margin[i] - Size[i]) / (uint64_t(Size[i]) + Gap[i]));
        return result;
    }
    glm::vec4 TileSet::UV(uint32_t id, glm::uvec4 region, glm::uvec2 pixels, bool nearest) const
    {
        auto cell = Position(id);
        if (!id || !pixels.x || !pixels.y || glm::any(glm::greaterThanEqual(cell, Dimensions({region.z, region.w}))))
            return {};
        if (uint64_t(region.x) + region.z > pixels.x || uint64_t(region.y) + region.w > pixels.y)
            return {};
        auto p = glm::uvec2(region) + Margin + cell * (Size + Gap);
        return (glm::vec4(p.x, pixels.y - p.y - Size.y, p.x + Size.x, pixels.y - p.y) +
                (nearest ? glm::vec4(0) : glm::vec4(.5f, .5f, -.5f, -.5f))) /
               glm::vec4(pixels, pixels);
    }
    const TileDefinition& TileSet::Definition(uint32_t id) const
    {
        static const TileDefinition defaults;
        auto                        found = Tiles.find(id);
        return found == Tiles.end() ? defaults : found->second;
    }
    std::string TileSet::Encode() const
    {
        YAML::Node n;
        n["Picture"] = Picture.Persistent().ToString();
        n["Sprite"]  = Sprite;
        auto pair    = [](glm::uvec2 p) { return std::array<unsigned, 2> {p.x, p.y}; };
        n["Size"]    = pair(Size);
        n["Spacing"] = pair(Gap);
        n["Margin"]  = pair(Margin);
        for (const auto& [id, t] : Tiles)
        {
            auto v     = n["Tiles"][id];
            v["Shape"] = int(t.Shape);
            for (auto p : t.Polygon)
                v["Polygon"].push_back(std::array<float, 2> {p.x, p.y});
            v["Weight"]  = t.Weight;
            v["FPS"]     = t.FPS;
            v["Frames"]  = t.Frames;
            v["Values"]  = t.Values;
            v["Rule"]    = int(t.Rule);
            v["Columns"] = t.Columns;
            v["Layout"]  = int(t.Layout);
            v["Ground"]  = t.Ground;
        }
        return YAML::Dump(n);
    }
    Ref<TileSet> TileSet::Decode(const std::string& text)
    {
        const YAML::Node n   = YAML::Load(text);
        auto             set = std::make_shared<TileSet>();
        set->Picture         = AssetID::FromString(n["Picture"].as<std::string>());
        set->Sprite          = n["Sprite"].as<bool>(false);
        auto pair            = [](const YAML::Node p) { return glm::uvec2(p[0].as<unsigned>(), p[1].as<unsigned>()); };
        set->Size            = pair(n["Size"]);
        set->Gap             = pair(n["Spacing"]);
        set->Margin          = pair(n["Margin"]);
        if (!set->Size.x || !set->Size.y)
            throw std::runtime_error("Tile size must be positive");
        if (glm::any(glm::lessThan(set->Size + set->Gap, set->Size)))
            throw std::runtime_error("Tile size and spacing exceed the pixel coordinate range");
        for (const auto& item : n["Tiles"])
        {
            uint32_t         id = item.first.as<uint32_t>();
            const YAML::Node v  = item.second;
            auto&            t  = set->Tiles[id];
            t.Shape             = TileShape(v["Shape"].as<int>(0));
            for (const YAML::Node p : v["Polygon"])
                t.Polygon.emplace_back(p[0].as<float>(), p[1].as<float>());
            for (auto point : t.Polygon)
                if (!std::isfinite(point.x) || !std::isfinite(point.y))
                    throw std::runtime_error("Invalid vertex on tile " + std::to_string(id));
            t.Weight = v["Weight"].as<float>(1);
            t.FPS    = v["FPS"].as<float>(8);
            if (v["Frames"])
                t.Frames = v["Frames"].as<std::vector<uint32_t>>();
            if (v["Values"])
                t.Values = v["Values"].as<std::map<std::string, std::string>>();
            t.Rule   = TileRule(v["Rule"].as<int>(0));
            t.Layout = TileLayout(v["Layout"].as<int>(0));
            if (t.Layout < TileLayout::Numeric || t.Layout > TileLayout::Blob)
                throw std::runtime_error("Unknown tile layout");
            t.Columns = v["Columns"].as<unsigned>(4);
            t.Ground  = v["Ground"].as<std::string>("");
            if (!id || !t.Columns || t.Rule < TileRule::None || t.Rule > TileRule::Corners ||
                t.Shape < TileShape::None || t.Shape > TileShape::OneWay || !std::isfinite(t.Weight) || t.Weight < 0 ||
                !std::isfinite(t.FPS) || t.FPS <= 0 || (t.Shape == TileShape::Polygon && t.Polygon.size() < 3))
                throw std::runtime_error("Invalid tile settings for tile " + std::to_string(id));
        }
        return set;
    }
} // namespace Kans
