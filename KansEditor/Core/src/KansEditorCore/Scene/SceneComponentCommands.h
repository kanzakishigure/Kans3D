#pragma once
#include "SceneCommandArguments.h"
#include <optional>
#include <type_traits>

namespace Kans
{
    namespace SceneCommand
    {
        struct Commands
        {
            void (*Add)(Entity);
            void (*Remove)(Entity);
            bool (*Has)(Entity);
            void (*Copy)(Entity, Entity);
            Change (*Remember)(Entity);
            void (*Reset)(Entity);
            std::type_index Type = typeid(void);
        };
        template<class T>
        void ApplyAuthored(Entity dst, const T& value)
        {
            if constexpr (std::is_same_v<T, MaterialParameterDriversComponent>)
            {
                // Both the copy constructor and assignment intentionally discard live overrides.
                dst.PatchComponent<T>([&](T& drivers) { drivers.Bindings = value.Bindings; });
            }
            else
                dst.SetComponent<T>(value);
        }
        template<class T>
        Commands Component()
        {
            return {[](Entity e) { e.AddComponent<T>(); },
                    [](Entity e) { e.RemoveComponent<T>(); },
                    [](Entity e) { return e.HasComponent<T>(); },
                    [](Entity dst, Entity src) { ApplyAuthored(dst, src.GetComponent<T>()); },
                    [](Entity e) -> Change {
                        std::optional<T> value;
                        if (e.HasComponent<T>())
                            value = e.GetComponent<T>();
                        return [id = e.GetUUID(), value = std::move(value)](Scene& scene) mutable {
                            auto             item = scene.GetEntityByUUID(id);
                            std::optional<T> current;
                            if (item.HasComponent<T>())
                                current = item.GetComponent<T>();
                            if (value)
                            {
                                if (current)
                                    ApplyAuthored(item, *value);
                                else
                                    item.AddComponent<T>(*value);
                            }
                            else if (current)
                                item.RemoveComponent<T>();
                            value = std::move(current);
                        };
                    },
                    [](Entity e) { e.SetComponent(T {}); }};
        }
        using CommandMap = std::map<std::string, Commands>;
        const CommandMap& Types();
        const Commands& Lookup(const std::string& key);
    } // namespace SceneCommand
} // namespace Kans
