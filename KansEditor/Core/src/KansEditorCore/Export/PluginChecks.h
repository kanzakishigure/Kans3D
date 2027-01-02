#pragma once
#ifdef _WIN32
#include "Kans3D/Project/ProjectFile.h"

namespace Kans
{
    struct PluginChecks
    {
        std::vector<std::string>           Errors, Warnings;
        std::vector<std::filesystem::path> Scenes;
    };
    KANS_EDITOR_API PluginChecks CheckExportPlugins(const std::filesystem::path& root,
                                                    const ProjectFile&           settings,
                                                    Project*                     opened = nullptr);
} // namespace Kans
#endif
