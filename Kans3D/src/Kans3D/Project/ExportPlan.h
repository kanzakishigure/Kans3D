#pragma once
#include "ProjectFile.h"

namespace Kans
{
    struct ExportEntry
    {
        std::string Kind, Path, Reason;
        uint64_t    Bytes = 0;
        AssetID     ID;
    };

    struct ExportPlan
    {
        std::vector<ExportEntry> Entries;
        std::vector<std::string> Errors, Warnings;
        Ref<const AssetRegistry> Registry;
    };

    // Call with exclusive use of the project, after resolving any dirty documents.
    ExportPlan PlanExport(Project&                                               project,
                          const std::filesystem::path&                           projectFile,
                          const std::filesystem::path&                           resources,
                          const std::filesystem::path&                           fonts,
                          const std::function<void(const AssetSourceProgress&)>& progress = {});
} // namespace Kans
