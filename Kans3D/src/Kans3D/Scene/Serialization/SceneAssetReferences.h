#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <functional>
#include <set>
#include <vector>
#include "Kans3D/Asset/Asset.h"

namespace YAML
{
    class Node;
}

namespace Kans
{
    class Scene;
    // Throws on cyclic aliases or excessive traversal before a document is consumed.
    void ValidateSceneGraph(const YAML::Node& document);
    struct SceneReference
    {
        AssetID     ID;
        std::string        Entity, Name, Field, Part, StoredPath;
        const std::string& Owner() const { return Part.empty() ? Entity : Part; }
        AssetType   Type = AssetType::None;
    };
    using SceneReferenceVisitor = std::function<void(const SceneReference&)>;
    struct SceneReferenceSummary
    {
        bool                     UsesHrtf          = false;
        bool                     HasAudioGenerator = false;
        bool                     HasText           = false;
        bool                     StoredScriptsOnly = false;
        std::vector<std::string> Errors, Warnings, Scenes;
        std::vector<std::string> ErrorOwners;
        std::vector<std::pair<std::string, std::string>> PluginComponents;
    };
    enum class SceneReferenceMode
    {
        Stored,
        ValidatePrefab,
        Export,
        PublishedScripts,
        NoScripts,
        PluginCheck
    };
    KANS_API SceneReferenceSummary VisitSceneReferences(const YAML::Node&            document,
                                                        const SceneReferenceVisitor& visit,
                                                        SceneReferenceMode           mode = SceneReferenceMode::Stored);
    // Keep the derived Assets list in existing files in field order. Loading always reads Fields.
    void VisitStoredScriptAssets(const std::string& value, const std::function<void(const std::string&)>& visit);
    // Includes scene settings, prefab overrides and generated entities. Invalid IDs are omitted.
    // Does not load assets, expand prefabs, mutate the scene or write files.
    KANS_API std::set<AssetID> CollectSceneAssetReferences(const Scene& scene);
    // The same from a scene document, on any thread.
    KANS_API std::set<AssetID> CollectSceneAssetReferences(const YAML::Node& document);
} // namespace Kans
