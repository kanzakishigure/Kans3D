#pragma once
#include <set>
#include "ProjectFile.h"
#include "Kans3D/Renderer/Passes/AntiAliasing.h"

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
    struct ExportPlan
    {
        std::map<std::string, ExportTarget> Targets;
        std::vector<ExportEntry>            Entries;
        std::vector<std::string>            Errors, Warnings;
        Ref<const AssetRegistry>            Registry;
        std::set<AntiAliasing>              InstanceCameraModes;
        std::map<std::string, std::string>  ScriptDigests;
        int                                 ValidatedBackend = -1;
        bool                                UsesHrtf         = false;
        uint64_t                            DigestBytesRead = 0; // Content read for input and product integrity checks.
    };

    // Dispatch runs one scene's script and plugin callbacks on the editor thread and waits for them.
    using ExportDispatch = std::function<void(std::function<void()>)>;
    // Call with exclusive use of the project, after resolving any dirty documents.
    ExportPlan PlanExport(Project&                                               project,
                          const std::filesystem::path&                           projectFile,
                          const std::filesystem::path&                           resources,
                          const std::filesystem::path&                           fonts,
                          const std::function<void(const AssetSourceProgress&)>& progress = {},
                          const std::function<bool()>&                           cancel   = {},
                          const ExportDispatch&                                  dispatch = {},
                          const PublishedScripts*                                scripts  = nullptr,
                          const std::filesystem::path&                           startup = {},
                          std::function<void()>*                                 recheck = nullptr);
} // namespace Kans
