#include "PluginPermission.h"
#include <fstream>
#include <functional>
#include "Kans3D/Plugin/PluginModule.h"
#include "Kans3D/Project/RecentProjects.h"
#include "KansEditorCore/Workspace/EditorVisibilityStore.h"

namespace Kans
{
    namespace fs = std::filesystem;
    namespace
    {
        bool CommandAllowed = false;
    }

    PluginPermission::PluginPermission(const fs::path& project, fs::path storage)
    {
        if (storage.empty())
            storage = RecentProjects::DefaultStorageFile().parent_path() / "PluginPermissions";
        // The hash only selects a file. Verify the full path before trusting a saved answer.
        std::error_code error;
        m_Key = fs::canonical(project, error).generic_u8string();
        if (!error && storage.is_absolute())
            m_File = storage / (std::to_string(std::hash<std::string> {}(m_Key)) + ".txt");
    }

    std::optional<bool> PluginPermission::Read() const
    {
        std::ifstream input(m_File, std::ios::binary);
        if (!input)
            return {};
        const std::string record {std::istreambuf_iterator<char>(input), {}};
        if (record == "Allow\n" + m_Key)
            return true;
        if (record == "Deny\n" + m_Key)
            return false;
        return {};
    }

    bool PluginPermission::Save(bool allowed) const
    {
        return !m_File.empty() && EditorVisibilityStore::WriteFile(m_File, (allowed ? "Allow\n" : "Deny\n") + m_Key);
    }

    std::string PluginPermission::Names(const PluginResolution& plugins)
    {
        auto modules = CompiledRuntimePluginModules();
        const auto editor = CompiledEditorPluginModules();
        modules.insert(modules.end(), editor.begin(), editor.end());
        return Names(plugins, modules);
    }

    std::string PluginPermission::Names(const PluginResolution& plugins,
                                        const std::vector<PluginModuleRegistration>& compiled)
    {
        std::string names;
        for (const auto& name : plugins.Order)
        {
            const auto& plugin = plugins.Plugins.at(name);
            if (!plugin.ProjectOwned || !plugin.Enabled)
                continue;
            for (const auto& module : plugin.Manifest.Modules)
            {
                std::error_code error;
                if (!FindCompiledModule(plugin, module, compiled) &&
                    fs::is_regular_file(PluginBinaryPath(plugin.Directory, module), error))
                {
                    if (!names.empty())
                        names += "\n";
                    names += name;
                    break;
                }
            }
        }
        return names;
    }

    void PluginPermission::AllowForCommand() { CommandAllowed = true; }
    bool PluginPermission::AllowedForCommand() { return CommandAllowed; }
} // namespace Kans
