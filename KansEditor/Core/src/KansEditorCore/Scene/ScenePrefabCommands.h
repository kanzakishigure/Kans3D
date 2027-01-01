#pragma once
#include "SceneCommandArguments.h"
#include "Kans3D/Project/SourceTransaction.h"

namespace Kans
{
    namespace SceneCommand
    {
        using PrefabWrites = std::vector<std::pair<AssetPath, SourceChange>>;

        void BindScenePrefabs(Scene& scene, AssetManager* assets);
        void UnpackInstance(Scene& scene, Entity root);
        std::function<void(Scene&, bool)> PrefabFileHistory(const AssetDocuments* documents, const PrefabWrites& writes);
        void RollbackPrefabs(Scene& scene, const AssetDocuments& documents, PrefabWrites& writes);
        J EditPrefab(Scene&                scene,
                     Entity                item,
                     const std::string&    op,
                     const J&              args,
                     const AssetDocuments* documents,
                     PrefabWrites*         writes);
    } // namespace SceneCommand
} // namespace Kans
