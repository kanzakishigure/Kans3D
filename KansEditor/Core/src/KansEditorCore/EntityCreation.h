#pragma once
#include <typeindex>
#include <vector>
namespace Kans
{
    class Entity;
    struct ComponentEntry;
    struct EntityPreset
    {
        std::type_index Type;
        const char*     Name;
        void (*Create)(Entity);
    };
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
