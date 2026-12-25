#pragma once
#include <set>
#include "Kans3D/Asset/Asset.h"

namespace YAML
{
    class Node;
}

namespace Kans
{
    class Scene;
    // Includes scene settings, prefab overrides and generated entities. Invalid IDs are omitted.
    // Does not load assets, expand prefabs, mutate the scene or write files.
    std::set<AssetID> CollectSceneAssetReferences(const Scene& scene);
    // The same from a scene document, on any thread.
    std::set<AssetID> CollectSceneAssetReferences(const YAML::Node& document);
} // namespace Kans
