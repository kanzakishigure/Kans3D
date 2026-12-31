#pragma once
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Tiles/Tilemap.h"

namespace Kans
{
    // Old files used one transform key for the group and all visible parts.
    // The outside key belongs to the group. Preserve explicit renderer keys inside it.
    inline void MigrateTransformSorting(Entity entity)
    {
        auto& t = entity.GetComponent<TransformComponent>();
        if (t.SortingGroup)
        {
            if (!entity.HasComponent<SortingGroupComponent>())
                entity.AddComponent<SortingGroupComponent>(SortingGroupComponent {t.SortingLayer, t.SortingOrder});
            t.SortingGroup = false;
            t.SortingLayer = 0;
            t.SortingOrder = 0;
        }
        if (!t.SortingLayer && !t.SortingOrder && !t.MaskInteraction && !t.SortByCentre)
            return;
        bool moved = false, receiver = false;
        auto migrate = [&](auto* type) {
            using T = std::remove_pointer_t<decltype(type)>;
            if (!entity.HasComponent<T>())
                return;
            auto& component = entity.GetComponent<T>();
            if (!component.SortingOrder)
                component.SortingOrder = t.SortingOrder;
            if (!component.SortingLayer)
                component.SortingLayer = t.SortingLayer;
            moved = true;
            if constexpr (std::is_same_v<T, SpriteRendererComponent> || std::is_same_v<T, TilemapComponent> ||
                          std::is_same_v<T, TextComponent> || std::is_same_v<T, ParticleSystemComponent> ||
                          std::is_base_of_v<RibbonStyle, T>)
            {
                if (!component.MaskInteraction)
                    component.MaskInteraction = t.MaskInteraction;
                receiver = true;
            }
            if constexpr (std::is_same_v<T, SpriteRendererComponent>)
            {
                component.SortByCentre |= t.SortByCentre;
                t.SortByCentre = false;
            }
        };
        migrate(static_cast<SpriteRendererComponent*>(nullptr));
        migrate(static_cast<TilemapComponent*>(nullptr));
        migrate(static_cast<MeshComponent*>(nullptr));
        migrate(static_cast<EditableMeshComponent*>(nullptr));
        migrate(static_cast<TextComponent*>(nullptr));
        migrate(static_cast<UIWorldComponent*>(nullptr));
        migrate(static_cast<ParticleSystemComponent*>(nullptr));
        migrate(static_cast<LineComponent*>(nullptr));
        migrate(static_cast<TrailComponent*>(nullptr));
        if (moved)
        {
            t.SortingLayer = 0;
            t.SortingOrder = 0;
        }
        if (receiver)
            t.MaskInteraction = 0;
    }

    inline void SetSortingGroup(Entity entity, bool enabled)
    {
        if (enabled && !entity.HasComponent<SortingGroupComponent>())
        {
            auto& t = entity.GetComponent<TransformComponent>();
            entity.AddComponent<SortingGroupComponent>(SortingGroupComponent {t.SortingLayer, t.SortingOrder});
            entity.PatchComponent<TransformComponent>([](auto& value) {
                value.SortingLayer = 0;
                value.SortingOrder = 0;
                value.SortingGroup = false;
            });
        }
        if (!enabled)
        {
            if (entity.HasComponent<SortingGroupComponent>())
                entity.RemoveComponent<SortingGroupComponent>();
            if (entity.GetComponent<TransformComponent>().SortingGroup)
                entity.PatchComponent<TransformComponent>([](auto& t) { t.SortingGroup = false; });
        }
    }

    // Entity-level script and timeline properties address the first renderer in view extraction order.
    template<class F>
    decltype(auto) WithSortingOwner(Entity entity, F access)
    {
        if (entity.HasComponent<SpriteRendererComponent>())
            return access(entity.GetComponent<SpriteRendererComponent>());
        if (entity.HasComponent<TilemapComponent>())
            return access(entity.GetComponent<TilemapComponent>());
        if (entity.HasComponent<MeshComponent>())
            return access(entity.GetComponent<MeshComponent>());
        if (entity.HasComponent<EditableMeshComponent>())
            return access(entity.GetComponent<EditableMeshComponent>());
        if (entity.HasComponent<TextComponent>())
            return access(entity.GetComponent<TextComponent>());
        if (entity.HasComponent<UIWorldComponent>())
            return access(entity.GetComponent<UIWorldComponent>());
        if (entity.HasComponent<ParticleSystemComponent>())
            return access(entity.GetComponent<ParticleSystemComponent>());
        if (entity.HasComponent<LineComponent>())
            return access(entity.GetComponent<LineComponent>());
        if (entity.HasComponent<TrailComponent>())
            return access(entity.GetComponent<TrailComponent>());
        if (entity.HasComponent<SortingGroupComponent>())
            return access(entity.GetComponent<SortingGroupComponent>());
        return access(entity.GetComponent<TransformComponent>());
    }

    template<class T = void, class Owner, class Value>
    Value SortingValue(Entity entity, Value Owner::* member, const Value* write)
    {
        using Component = std::conditional_t<std::is_void_v<T>, Owner, T>;
        auto value = entity.GetComponent<Component>().*member;
        if (write && *write != value)
        {
            value = *write;
            entity.PatchComponent<Component>([&](Component& data) { data.*member = value; });
        }
        return value;
    }

    inline uint32_t SortingLayerValue(Entity entity, const uint32_t* write = nullptr)
    {
        return WithSortingOwner(entity, [&](auto& owner) {
            using T = std::decay_t<decltype(owner)>;
            if (!owner.SortingLayer && entity.GetComponent<TransformComponent>().SortingLayer)
                return SortingValue(entity, &TransformComponent::SortingLayer, write);
            return SortingValue<T>(entity, &T::SortingLayer, write);
        });
    }

    inline int SortingInteraction(Entity entity, const int* write = nullptr)
    {
        return WithSortingOwner(entity, [&](auto& owner) {
            using T = std::decay_t<decltype(owner)>;
            if constexpr (std::is_same_v<T, SpriteRendererComponent> || std::is_same_v<T, TilemapComponent> ||
                          std::is_same_v<T, TextComponent> || std::is_same_v<T, ParticleSystemComponent> ||
                          std::is_base_of_v<RibbonStyle, T>)
                if (owner.MaskInteraction || !entity.GetComponent<TransformComponent>().MaskInteraction)
                    return SortingValue<T>(entity, &T::MaskInteraction, write);
            return SortingValue(entity, &TransformComponent::MaskInteraction, write);
        });
    }

    inline int ReadSortingOrder(Entity entity)
    {
        return WithSortingOwner(entity, [&](auto& owner) {
            return owner.SortingOrder ? owner.SortingOrder : entity.GetComponent<TransformComponent>().SortingOrder;
        });
    }

    inline void WriteSortingOrder(Entity entity, int order)
    {
        if (ReadSortingOrder(entity) == order)
            return;
        WithSortingOwner(entity, [&](auto& owner) {
            using T = std::decay_t<decltype(owner)>;
            if (!owner.SortingOrder && entity.GetComponent<TransformComponent>().SortingOrder)
                SortingValue(entity, &TransformComponent::SortingOrder, &order);
            else
                SortingValue<T>(entity, &T::SortingOrder, &order);
        });
    }
} // namespace Kans
