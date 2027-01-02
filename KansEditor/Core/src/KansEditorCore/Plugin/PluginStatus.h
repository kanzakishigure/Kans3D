#pragma once
#include "Kans3D/Plugin/PluginModule.h"

namespace Kans
{
    inline std::string MissingPluginLabel(const std::string& component, const std::string& owner)
    {
        return std::string(component.c_str()) + "  Missing plugin " + (owner.empty() ? "(unknown owner)" : owner);
    }

    struct PluginStatus
    {
        std::string State, Reason;
        bool        Restart = false, Stale = false;
    };

    struct PluginSession
    {
        std::map<std::string, PluginReport>                              Reports;
        std::map<std::filesystem::path, std::filesystem::file_time_type> Binaries;
        KANS_EDITOR_API void         Capture(const PluginResolution& plugins, const PluginHost* host);
        KANS_EDITOR_API DiscoveredPlugin Buildable(const DiscoveredPlugin& plugin) const;
        KANS_EDITOR_API PluginStatus Inspect(const DiscoveredPlugin& plugin) const;
    };
} // namespace Kans
