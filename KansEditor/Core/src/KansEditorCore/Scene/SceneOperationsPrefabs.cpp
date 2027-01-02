#include "SceneOperations.h"
#include <chrono>
#include <exception>
#include <functional>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <utility>
#include "Kans3D/Renderer/View/Sorting.h"
#include <algorithm>
#include <cfloat>
#include <set>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Core/Utilities/YamlFields.h"
#include "Kans3D/Project/SourceTransaction.h"
#include "Kans3D/Scene/Prefab/AuthoredPrefab.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Prefab/PrefabReferences.h"
#include "Kans3D/Scene/Serialization/SceneAssetReferences.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "EntityCreation.h"
#include "SceneFieldTypes.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include "SceneCommandFields.h"

namespace Kans
{
    using namespace SceneCommand;

    namespace SceneCommand
    {
#include "PrefabOperations.inl"
    } // namespace SceneCommand

    std::optional<AssetError> SavePrefabDocument(Scene&                       scene,
                                                 EditorAssetImportService&    imports,
                                                 const std::filesystem::path& file,
                                                 const std::string&           disk,
                                                 const std::string&           text)
    {
        AssetDocuments documents;
        documents.Imports = &imports;
        PrefabWrites writes;
        try
        {
            const bool restoring = !std::filesystem::exists(file);
            PublishPrefab(scene,
                          writes,
                          documents,
                          imports.LogicalSourcePath(file),
                          restoring ? std::nullopt : std::optional<std::string>(disk),
                          text,
                          restoring);
            return {};
        }
        catch (const std::exception& error)
        {
            try
            {
                // A deleted document may still have its original asset ID. Leave that
                // sidecar in place if publishing the restored source failed.
                if (!writes.empty() && !writes.front().second.Before)
                {
                    if (Contents(file) != text)
                        throw std::runtime_error("File changed during rollback: " + file.u8string());
                    std::filesystem::remove(file);
                }
                else
                    RollbackPrefabs(scene, documents, writes);
            }
            catch (const std::exception& rollback)
            {
                return AssetError {AssetErrorCode::IoError,
                                   std::string(error.what()) + ". Rollback: " + rollback.what()};
            }
            return AssetError {AssetErrorCode::InvalidData, error.what()};
        }
    }

    std::string SceneOperations::UnpackReason(Scene& scene, Entity root, bool complete)
    {
        if (!root || !root.HasComponent<PrefabInstanceComponent>() || root.HasComponent<PrefabOwnedComponent>())
            return "Select the outer instance to unpack it.";
        auto check = [&](auto&& self, Entity item) -> std::string {
            if (item.HasComponent<PrefabInstanceComponent>())
            {
                const auto& link = item.GetComponent<PrefabInstanceComponent>();
                const auto& name = item.GetComponent<TagComponent>().Tag;
                if (!link.Expanded || link.Missing)
                    return "Restore " + name + " before unpacking.";
                if (!link.Authored && link.Source && link.Source->GetMeshData().Skeleton.IsValid())
                    return name + " needs the model skeleton for animation.";
            }
            if (complete)
                for (auto child : scene.GetChildren(item))
                    if (auto reason = self(self, child); !reason.empty())
                        return reason;
            return {};
        };
        return check(check, root);
    }
} // namespace Kans
