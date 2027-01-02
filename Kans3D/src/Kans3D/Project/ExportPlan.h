#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <set>
#include "ProjectFile.h"
#include "Kans3D/Renderer/Passes/AntiAliasing.h"

namespace YAML
{
    class Node;
}

namespace Kans
{
    struct PublishedScripts;
    struct ExportEntry
    {
        std::string Kind, Path, Reason;
        uint64_t    Bytes = 0;
        AssetID     ID;
        // Source files without a product lease must still match the bytes the plan validated.
        std::filesystem::path Input;
        std::string           Digest;
    };

    struct ExportTarget
    {
        std::filesystem::path File;
        std::string           Entity;
    };
    class Scene;
    class AssetManager;
    class Entity;
    struct SceneRequirements
    {
        std::shared_ptr<YAML::Node>       Expanded;
        std::set<AntiAliasing>            Cameras;
        std::set<std::pair<float, float>> Biases;
        bool                              CameraCoverage = false;
        bool                              Probes = false, Scripts = false, RayShadows = false, Post = false;
    };
    KANS_API SceneRequirements ResolveSceneRequirements(Scene&                             scene,
                                                        AssetManager&                      assets,
                                                        const std::function<void(Entity)>& visit = {});
    struct PluginFile
    {
        std::string Plugin, Digest;
        std::filesystem::path Source, Destination;
        uint64_t Bytes = 0;
    };
    struct ExportPlan
    {
        std::map<std::string, ExportTarget> Targets;
        std::vector<ExportEntry>            Entries;
        std::vector<std::string>            Errors, Warnings;
        Ref<const AssetRegistry>            Registry;
        PictureSettings                     Picture;
        SortingMode                         Sorting = SortingMode::Distance;
        bool                                ScannedScripts = false;
        std::set<AntiAliasing>              InstanceCameraModes;
        std::map<std::filesystem::path, SceneRequirements> Instances;
        std::map<std::filesystem::path, std::set<AssetID>> SceneProducts;
        std::map<std::string, std::string>  ScriptDigests;
        std::set<std::string>               ScriptReferences;
        int                                 ValidatedBackend = -1;
        std::vector<PluginFile>             PluginFiles;
        std::set<FeatureShader>             PluginShaders;
        bool                                UsesHrtf         = false;
        bool                                HasAudioGenerator = false;
        uint64_t                            DigestBytesRead = 0; // Content read for input and product integrity checks.
    };

    // Read saved scene and prefab references without importing assets or starting scripts.
    using PluginDocumentVisitor = std::function<void(const std::filesystem::path&,
                                                      const std::vector<std::pair<std::string, std::string>>&)>;
    KANS_API void VisitPluginDocuments(Project& project, const ProjectFile& settings,
                                       const PluginDocumentVisitor& visit);

    // Dispatch runs one scene's script and plugin callbacks on the editor thread and waits for them.
    using ExportDispatch = std::function<void(std::function<void()>)>;
    // Call with exclusive use of the project, after resolving any dirty documents.
    KANS_API ExportPlan PlanExport(Project&                                               project,
                                   const std::filesystem::path&                           projectFile,
                                   const std::filesystem::path&                           resources,
                                   const std::filesystem::path&                           fonts,
                                   const std::function<void(const AssetSourceProgress&)>& progress = {},
                                   const std::function<bool()>&                           cancel   = {},
                                   const ExportDispatch&                                  dispatch = {},
                                   const PublishedScripts*                                scripts  = nullptr,
                                   const std::filesystem::path&                           startup  = {},
                                   std::function<void()>*                                 recheck  = nullptr);
} // namespace Kans
