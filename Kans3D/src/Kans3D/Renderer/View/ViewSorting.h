#pragma once
#include <array>
#include <cmath>
#include <entt.hpp>
#include "Sorting.h"

namespace Kans
{
    enum class SortPart : uint8_t
    {
        Entity,
        Sprite,
        Mesh,
        Text,
        UI,
        Particle,
        Line,
        Trail,
        Tile,
        Count
    };

    struct SortingSubject
    {
        uint64_t ID;
        SortPart Part;
        template<class T>
        SortingSubject(T id, SortPart part = SortPart::Entity) : ID(id), Part(part)
        {}
    };

    struct SortingKey
    {
        size_t   Layer    = 0;
        int      Order    = 0;
        float    Distance = 0;
        uint64_t ID       = 0;

        bool operator<(const SortingKey& other) const
        {
            if (Layer != other.Layer)
                return Layer < other.Layer;
            if (Order != other.Order)
                return Order < other.Order;
            if (Distance != other.Distance)
                return Distance > other.Distance;
            return ID < other.ID;
        }
    };

    struct ObjectSorting
    {
        size_t    Layer = 0;
        int       Order = 0;
        glm::vec3 Pivot {0};
        bool      Centre      = false;
        int       Interaction = 0;
        uint64_t  Group       = 0;
    };

    struct ViewSorting
    {
        SortingMode                                             Mode = SortingMode::Distance;
        glm::vec3                                               Axis {0, 1, 0};
        entt::dense_hash_map<uint64_t, ObjectSorting>           Objects;
        entt::dense_hash_map<uint64_t, std::vector<SortingKey>> Paths;
        using Parts = std::array<ObjectSorting, size_t(SortPart::Count)>;
        entt::dense_hash_map<uint64_t, Parts> Components;
        ObjectSorting                         Default;
        bool                                  Masked = false;
        bool  Active() const { return !Objects.empty() || Mode != SortingMode::Distance; }
        float Distance(glm::vec3 offset) const
        {
            const float value = Mode == SortingMode::Distance ? glm::dot(offset, offset) : glm::dot(offset, Axis);
            return std::isfinite(value) ? value : 0.f;
        }
        const ObjectSorting& Get(SortingSubject subject) const
        {
            if (!Components.empty() && subject.Part != SortPart::Entity)
                if (auto found = Components.find(subject.ID); found != Components.end())
                    return found->second[size_t(subject.Part)];
            const auto it = Objects.find(subject.ID);
            return it == Objects.end() ? Default : it->second;
        }
        const std::vector<SortingKey>& Path(uint64_t group) const
        {
            static const std::vector<SortingKey> root;
            return group ? Paths.at(group) : root;
        }

        bool Before(SortingSubject a, float da, SortingSubject b, float db) const
        {
            const auto&      left  = Get(a);
            const auto&      right = Get(b);
            const SortingKey x {left.Layer, left.Order, da, a.ID}, y {right.Layer, right.Order, db, b.ID};
            if (left.Group == right.Group)
                return x < y;
            const auto& lhs = Path(left.Group);
            const auto& rhs = Path(right.Group);
            size_t      i   = 0;
            while (i < lhs.size() && i < rhs.size() && lhs[i].ID == rhs[i].ID)
                ++i;
            return (i < lhs.size() ? lhs[i] : x) < (i < rhs.size() ? rhs[i] : y);
        }
    };
} // namespace Kans
