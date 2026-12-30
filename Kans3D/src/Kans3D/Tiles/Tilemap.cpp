#include "kspch.h"
#include <charconv>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Scene/Components/ComponentRegistry.h"
#include "TileSet.h"
namespace Kans
{
    namespace
    {
        constexpr int Side = TileChunk::Side;
        int           Offset(glm::ivec2 p) { return (unsigned(p.x) % Side) + Side * (unsigned(p.y) % Side); }
    } // namespace
    TileKey TileCells::Key(glm::ivec2 p)
    {
        auto divide = [](int x) { return x / Side - (x % Side < 0); };
        return {divide(p.x), divide(p.y)};
    }
    TileCell TileCells::Get(glm::ivec2 p) const
    {
        auto it = m_Data->find(Key(p));
        return it == m_Data->end() ? TileCell {} : it->second->Cells[Offset(p)];
    }
    bool TileCells::Set(glm::ivec2 p, TileCell value)
    {
        if (!value.ID)
            value.Flags = 0;
        auto key = Key(p);
        if (Get(p) == value)
            return false;
        if (Variants && Variants->Owner != Identity())
            Variants.reset();
        if (!m_Data.unique())
            m_Data = std::make_shared<Blocks>(*m_Data);
        if (Variants)
        {
            Variants->Owner = Identity();
            for (int64_t y = int64_t(p.y) - 1; y <= int64_t(p.y) + 1; ++y)
                for (int64_t x = int64_t(p.x) - 1; x <= int64_t(p.x) + 1; ++x)
                    if (x >= INT_MIN && x <= INT_MAX && y >= INT_MIN && y <= INT_MAX)
                        Variants->Values.erase({int(x), int(y)});
        }
        auto& chunk = (*m_Data)[key];
        if (!chunk)
            chunk = std::make_shared<TileChunk>();
        else if (!chunk.unique())
            chunk = std::make_shared<TileChunk>(*chunk);
        auto& cell = chunk->Cells[Offset(p)];
        chunk->Count += int(value.ID != 0) - int(cell.ID != 0);
        cell = value;
        if (!chunk->Count)
            m_Data->erase(key);
        return true;
    }
    void TileCells::Fill(glm::ivec2 a, glm::ivec2 b, TileCell value)
    {
        if (a.x > b.x)
            std::swap(a.x, b.x);
        if (a.y > b.y)
            std::swap(a.y, b.y);
        for (int64_t y = a.y; y <= b.y; ++y)
            for (int64_t x = a.x; x <= b.x; ++x)
                Set({int(x), int(y)}, value);
    }
    bool TileCells::operator==(const TileCells& other) const
    {
        return m_Data == other.m_Data ||
               (m_Data->size() == other.m_Data->size() &&
                std::equal(m_Data->begin(), m_Data->end(), other.m_Data->begin(), [](const auto& a, const auto& b) {
                    return a.first == b.first && (a.second == b.second || *a.second == *b.second);
                }));
    }
    // One run stream per nonempty block. Text never depends on struct padding or byte order.
    std::string TileCells::Encode() const
    {
        std::string text;
        auto        append = [&](int64_t n) {
            char buf[32];
            auto end = std::to_chars(buf, buf + sizeof(buf), n).ptr;
            text.append(buf, end);
            text += ' ';
        };
        for (const auto& [key, chunk] : *m_Data)
        {
            append(key.first);
            append(key.second);
            const auto& cells = chunk->Cells;
            for (size_t i = 0; i < cells.size();)
            {
                size_t j = i + 1;
                while (j < cells.size() && cells[j] == cells[i])
                    ++j;
                append(j - i);
                append((int64_t(cells[i].ID) << 8) | cells[i].Flags);
                i = j;
            }
        }
        if (!text.empty())
            text.pop_back();
        return text;
    }
    TileCells TileCells::Decode(const std::string& text)
    {
        TileCells result;
        auto      cursor = text.data(), end = cursor + text.size();
        auto      read = [&](int64_t low, int64_t high) {
            int64_t n;
            auto    parsed = std::from_chars(cursor, end, n);
            if (parsed.ec != std::errc {} || n < low || n > high || (parsed.ptr != end && *parsed.ptr != ' '))
                throw std::runtime_error("Invalid tile run at byte " + std::to_string(cursor - text.data()));
            cursor = parsed.ptr + (parsed.ptr != end);
            return n;
        };
        while (cursor != end)
        {
            TileKey key {int(read(INT_MIN / Side, INT_MAX / Side)), int(read(INT_MIN / Side, INT_MAX / Side))};
            auto    chunk = std::make_shared<TileChunk>();
            auto&   cells = chunk->Cells;
            for (size_t i = 0; i < cells.size();)
            {
                size_t count = read(1, cells.size() - i);
                auto   bits  = read(0, (int64_t(1) << 40) - 1);
                auto   id    = uint32_t(bits >> 8);
                if (id)
                    chunk->Count += unsigned(count);
                std::fill_n(cells.begin() + i, count, TileCell {id, uint8_t(bits)});
                i += count;
            }
            if (!chunk->Count || !result.m_Data->emplace(key, chunk).second)
                throw std::runtime_error("Empty or repeated tile block");
        }
        return result;
    }
    TilemapComponent TilemapComponent::Resolved(Scene& scene, Entity entity)
    {
        auto map    = entity.GetComponent<TilemapComponent>();
        auto parent = scene.GetParent(entity);
        if (parent && parent.HasComponent<TilemapComponent>())
        {
            const auto& grid = parent.GetComponent<TilemapComponent>();
            map.CellSize     = grid.CellSize;
            map.Grid         = grid.Grid;
        }
        return map;
    }
    void RegisterTilemap(ComponentRegistry& registry)
    {
        if (registry.Find(typeid(TilemapComponent)))
            return;
        auto& entry     = registry.Register<TilemapComponent>("Tilemap", "\xef\x80\x89", "Rendering");
        entry.SceneKey  = "TilemapComponent";
        entry.Serialize = [](Entity e) {
            const auto& m = e.GetComponent<TilemapComponent>();
            if (!m.InvalidSource.empty())
                return m.InvalidSource;
            YAML::Node node;
            node["Set"]       = m.Set.Persistent().ToString();
            node["Material"]  = m.Material.Persistent().ToString();
            node["Color"]     = std::array<float, 4> {m.Color.r, m.Color.g, m.Color.b, m.Color.a};
            node["CellSize"]  = std::array<float, 2> {m.CellSize.x, m.CellSize.y};
            node["Grid"]      = int(m.Grid);
            if (m.Lighting != SpriteLighting::Material)
                node["Lighting"] = int(m.Lighting);
            if (m.SortingLayer)
                node["SortingLayer"] = m.SortingLayer;
            if (m.SortingOrder)
                node["SortingOrder"] = m.SortingOrder;
            if (m.MaskInteraction)
                node["MaskInteraction"] = m.MaskInteraction;
            node["Collision"] = m.Collision;
            node["Cells"]     = m.Cells.Encode();
            return YAML::Dump(node);
        };
        entry.Deserialize = [](Entity e, const std::string& text) {
            TilemapComponent m;
            try
            {
                const YAML::Node node = YAML::Load(text);
                m.Set                 = AssetID::FromString(node["Set"].as<std::string>());
                m.Material            = AssetID::FromString(node["Material"].as<std::string>());
                for (int i = 0; i < 4; ++i)
                    m.Color[i] = node["Color"][i].as<float>();
                for (int i = 0; i < 2; ++i)
                    m.CellSize[i] = node["CellSize"][i].as<float>();
                m.Grid = TileGrid(node["Grid"].as<int>());
                if (m.Grid < TileGrid::Square || m.Grid > TileGrid::Hexagonal ||
                    !(m.CellSize.x > 0 && m.CellSize.y > 0 && std::isfinite(m.CellSize.x) &&
                      std::isfinite(m.CellSize.y)))
                    throw std::runtime_error("Invalid tile grid or cell size");
                m.Lighting = SpriteLighting(node["Lighting"].as<int>(0));
                m.SortingLayer    = node["SortingLayer"].as<uint32_t>(0);
                m.SortingOrder    = node["SortingOrder"].as<int>(0);
                m.MaskInteraction = node["MaskInteraction"].as<int>(0);
                if (m.Lighting < SpriteLighting::Material || m.Lighting > SpriteLighting::Both)
                    throw std::runtime_error("Invalid tile lighting mode");
                m.Collision = node["Collision"].as<bool>();
                m.Cells     = TileCells::Decode(node["Cells"].as<std::string>());
            }
            catch (const std::exception& error)
            {
                if (e.HasComponent<TilemapComponent>() && e.GetComponent<TilemapComponent>().InvalidSource.empty())
                    throw;
                m               = {};
                m.InvalidSource = text;
                m.Error         = error.what();
                if (Log::GetCoreLogger())
                    CORE_WARN("Tilemap {}: {}", uint64_t(e.GetUUID()), m.Error);
            }
            if (e.HasComponent<TilemapComponent>())
                e.SetComponent(m);
            else
                e.AddComponent<TilemapComponent>(m);
        };
    }
} // namespace Kans
