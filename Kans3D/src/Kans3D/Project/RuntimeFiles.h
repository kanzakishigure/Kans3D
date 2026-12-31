#pragma once
#include "ExportPlan.h"
#include "ScriptPublish.h"

namespace Kans
{
#ifdef _WIN32
    inline constexpr uint32_t PlayerTemplateVersion = 2; // Includes startup settings and Splash.kpak.

    enum class PlayerConfiguration
    {
        Development,
        Dist
    };
    struct RuntimeFile
    {
        std::filesystem::path Source, Destination;
        std::string           Reason;
        std::filesystem::path Notice;
        uint64_t              Bytes;
    };
    // No writes. The caller copies each Source to Destination under the staging root.
    std::vector<RuntimeFile> RuntimeFiles(const std::filesystem::path& player,
                                          const ExportPlan&            plan,
                                          const PublishedScripts&      scripts,
                                          PlayerConfiguration configuration = PlayerConfiguration::Development);
#endif
} // namespace Kans
