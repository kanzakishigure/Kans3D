#pragma once
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>
#include <glm/glm.hpp>

namespace Kans
{
    struct SortingLayer
    {
        uint32_t    ID;
        std::string Name;
    };

    enum class SortingMode
    {
        Distance,
        ViewDepth,
        Axis
    };

    struct SortingSettings
    {
        std::vector<SortingLayer> Layers {{0, "Default"}};
        SortingMode               Mode = SortingMode::Distance;
        glm::vec3                 Axis {0, 1, 0};

        bool PlaneXZ = false;
        float PixelsPerUnit = 100;

        // Session-only tombstones suppress duplicate warnings from views after a named removal.
        std::unordered_set<uint32_t> Removed;
        std::string                  Remove(size_t index)
        {
            if (index >= Layers.size() || !Layers[index].ID)
                return {};
            auto layer = Layers[index];
            Removed.insert(layer.ID);
            Layers.erase(Layers.begin() + index);
            return layer.Name;
        }

        const SortingLayer* Find(const std::string& name) const
        {
            for (const auto& layer : Layers)
                if (layer.Name == name)
                    return &layer;
            return nullptr;
        }

        size_t Rank(uint32_t id) const
        {
            size_t fallback = 0;
            for (size_t i = 0; i < Layers.size(); ++i)
            {
                if (Layers[i].ID == id)
                    return i;
                if (!Layers[i].ID)
                    fallback = i;
            }
            return fallback;
        }
    };

} // namespace Kans
