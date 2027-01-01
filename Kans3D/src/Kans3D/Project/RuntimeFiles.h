#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "ExportPlan.h"
#include "ScriptPublish.h"

namespace Kans
{
#ifdef _WIN32
    inline constexpr uint32_t PlayerTemplateVersion = 3; // Player and engine are distributed together.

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
    KANS_API std::vector<RuntimeFile>
             RuntimeFiles(const std::filesystem::path& player,
                          const ExportPlan&            plan,
                          const PublishedScripts&      scripts,
                          PlayerConfiguration          configuration = PlayerConfiguration::Development);
#endif
} // namespace Kans
