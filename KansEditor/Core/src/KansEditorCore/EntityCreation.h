#pragma once
#include <optional>
#include <string>
#include <typeindex>
#include <vector>
#include <glm/glm.hpp>
#include "Kans3D/Scene/Entity.h"
namespace Kans
{
    class Scene;
    struct ComponentEntry;
    struct EntityPreset
    {
        std::type_index Type;
        const char*     Name;
        void (*Create)(Entity);
    };
    // A new entity for something dropped on the scene, under `parent` (may be null), at the world `position` when
    // given (else the parent's origin).
    Entity PlaceEntity(Scene&                   scene,
                       const std::string&       name,
                       Entity                   parent   = {},
                       std::optional<glm::vec3> position = {});
    void                             ResetEditorText(Entity);
    void                             ResetEditorSprite(Entity);
    void                             ResetEditorVideo(Entity);
    void                             AddEditorMesh(Entity);
    void                             ResetEditorPrefab(Entity);
    void                             AddEditorVehicle(Entity);
    void                             ResetEditorVehicle(Entity);
    void                             AddEditorText(Entity);
    const std::vector<EntityPreset>& CreationPresets();
    void                             ConfigureCreation(ComponentEntry& entry);
} // namespace Kans
