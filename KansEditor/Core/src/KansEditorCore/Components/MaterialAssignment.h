#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <string>
#include <vector>
#include "Kans3D/Asset/Asset.h"
#include "Kans3D/Renderer/View/ViewSorting.h"
#include "Kans3D/Scene/Entity.h"

namespace Kans
{
    class AssetManager;
    class Scene;

    // Puts `material` in `entity`'s material slot, as a per-instance override: a prefab
    // part records a prefab override, a mesh or editable mesh its own slot. An invalid
    // material restores the imported one. A viewport hit targets only the picked renderer.
    KANS_EDITOR_API bool
    AssignMaterial(Scene& scene, Entity entity, uint32_t slot, AssetID material, SortPart renderer = SortPart::Entity);

    struct PrefabMaterialRow
    {
        struct Use
        {
            Entity   Part;
            uint32_t Slot;
        };
        AssetID          Imported;
        std::vector<Use> Uses;
        size_t           PartCount = 0;
    };
    KANS_EDITOR_API std::vector<PrefabMaterialRow> PrefabMaterialRows(const Scene& scene, Entity root);

    // A mesh slot drawn with a given material.
    struct MaterialUse
    {
        UUID        Entity = 0;
        uint32_t    Slot   = 0;
        std::string EntityName, SlotName;
        bool        Overridden = false; // Assigned on this entity rather than the mesh's or prefab's own.
    };
    // Every mesh slot in `scene` drawn with `material`, in hierarchy order. A prefab
    // part counts only the slot of the section it draws (its mesh from `assets` or
    // the prefab instance).
    KANS_EDITOR_API std::vector<MaterialUse>
                    FindMaterialUses(const Scene& scene, AssetID material, AssetManager* assets = nullptr);
} // namespace Kans
