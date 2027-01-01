#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <unordered_set>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/ModelData.h"
#include "Kans3D/Scene/Entity.h"

namespace Kans
{
    bool InheritedPrefabRemoval(Scene& scene, Entity root, const std::string& key);
    KANS_API void RefreshPrefabFieldValues(const Scene&                               scene,
                                           UUID                                       owner,
                                           std::map<std::string, PrefabNodeOverride>& overrides,
                                           const std::function<uint64_t(uint64_t)>&   remap = {});

    // Removing a parent also hides unedited descendants. Those IDs are in the
    // model even when neither the live hierarchy nor the override map lists them.
    template<typename F>
    void VisitPrefabPartKeys(Scene& scene, Entity root, F visit)
    {
        std::unordered_set<AssetID> path;
        auto walk = [&](auto&& self, AssetID id, UUID owner) -> void {
            Ref<const PrefabAsset> source;
            if (auto live = scene.GetEntityByUUID(owner); live && live.HasComponent<PrefabInstanceComponent>())
                source = live.GetComponent<PrefabInstanceComponent>().Source;
            if (!source && scene.GetAssetManager())
                source = scene.GetAssetManager()->GetLoaded<PrefabAsset>(id);
            if (!source || !path.insert(id).second)
                return;
            for (const auto& node : source->GetEntities())
            {
                visit(owner, node.Key);
                if (node.Prefab.IsValid())
                    self(self, node.Prefab, Scene::PrefabEntityUUID(owner, node.Key));
            }
            path.erase(id);
        };
        walk(walk, root.GetComponent<PrefabInstanceComponent>().Prefab, root.GetUUID());
    }
} // namespace Kans
