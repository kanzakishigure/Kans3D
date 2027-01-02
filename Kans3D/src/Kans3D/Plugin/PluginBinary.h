#pragma once
#include "PluginModule.h"
#ifdef _WIN32
#include "Kans3D/Project/ExportPlan.h"
#endif

namespace Kans
{
#ifdef _WIN32
    // The packaged player loads modules before device creation and releases them after device shutdown.
    class PlayerPluginLibraries
    {
    public:
        KANS_API PlayerPluginLibraries();
        KANS_API ~PlayerPluginLibraries();
        PlayerPluginLibraries(const PlayerPluginLibraries&) = delete;
        PlayerPluginLibraries& operator=(const PlayerPluginLibraries&) = delete;
        static void Add(const std::shared_ptr<void>& library, const std::string& plugin);

    private:
        friend const std::string* PipelinePlugin(const void*);
        struct Module
        {
            std::shared_ptr<void> Library;
            std::string           Plugin;
            size_t                Bytes;
        };
        std::vector<Module> Modules;
    };

    // Inspect without loading any code, including dependencies already mapped by the editor.
    KANS_API std::vector<PluginFile> RuntimePluginFiles(const DiscoveredPlugin& plugin,
                                                        const std::vector<PluginFile>& earlier = {},
                                                        const PluginReport* loaded = nullptr);
#endif
    PluginModuleEntry
    LoadPluginBinary(const std::filesystem::path& path, const std::string& module, std::shared_ptr<void>& library,
                     PluginReport* report);
} // namespace Kans
