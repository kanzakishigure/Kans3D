#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <functional>
#include <optional>
#include <string>
#include <typeindex>
#include <vector>
#include <glm/glm.hpp>
#include "Kans3D/Asset/AssetType.h"
#include "Kans3D/Scene/Entity.h"
namespace Kans
{
    namespace ComponentEditors
    {
        KANS_EDITOR_API const char* ShapeName(ShapeType type);
        KANS_EDITOR_API void        CreateShape(Entity entity, ShapeType type);
    } // namespace ComponentEditors

    class Scene;
    struct ComponentEntry;
    class SceneHistory;
    struct DroppedAsset
    {
        AssetType   Type;
        AssetID     ID;
        std::string Name;
    };
    KANS_EDITOR_API Entity
    PlaceModel(Scene& scene, AssetID model, const std::string& name, UUID parent, std::optional<glm::vec3> position);
    KANS_EDITOR_API std::vector<Entity> PlaceDroppedAssets(Scene&                             scene,
                                                           SceneHistory&                      history,
                                                           Entity                             parent,
                                                           std::optional<glm::vec3>           position,
                                                           const std::vector<DroppedAsset>&   assets,
                                                           bool                               topView = false,
                                                           const std::function<void(Entity)>& snap    = {});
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
    KANS_EDITOR_API void             ResetEditorText(Entity);
    KANS_EDITOR_API void             AddEditorSprite(Entity);
    KANS_EDITOR_API void             ResetEditorSprite(Entity);
    KANS_EDITOR_API void             ResetEditorVideo(Entity);
    KANS_EDITOR_API void             AddEditorMesh(Entity);
    KANS_EDITOR_API void             ResetEditorPrefab(Entity);
    KANS_EDITOR_API void             AddEditorVehicle(Entity);
    KANS_EDITOR_API void             ResetEditorVehicle(Entity);
    KANS_EDITOR_API void             AddEditorText(Entity);
    const std::vector<EntityPreset>& CreationPresets();
    KANS_EDITOR_API void             ConfigureCreation(ComponentEntry& entry);
} // namespace Kans
