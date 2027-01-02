#include "PluginChecks.h"
#ifdef _WIN32
#include <algorithm>
#include "Kans3D/Plugin/PluginBinary.h"
#include "Kans3D/Project/ExportPlan.h"
#include "KansEditorCore/Plugin/PluginStatus.h"

namespace Kans
{
    namespace fs = std::filesystem;

    PluginChecks CheckExportPlugins(const fs::path& root, const ProjectFile& settings, Project* opened)
    {
        PluginChecks  checks;
        const auto    plugins = DiscoverPlugins(EnginePluginDirectory(), root / "Plugins", settings.Plugins);
        PluginSession session;
        std::vector<PluginFile> files;
        for (const auto& [name, enabled] : settings.Plugins)
            if (enabled && !plugins.Plugins.count(name))
                checks.Errors.push_back("Plugin " + name + " is missing.");
        for (const auto& [name, plugin] : plugins.Plugins)
        {
            const auto& manifest   = plugin.Manifest;
            const auto  overrideIt = settings.Plugins.find(name);
            const bool  wanted = overrideIt == settings.Plugins.end() ? manifest.EnabledByDefault : overrideIt->second;
            if (!wanted || manifest.Type != PluginType::Runtime)
                continue;
            if (!plugin.Enabled)
            {
                checks.Errors.push_back("Plugin " + name + " cannot run because " +
                                        (plugin.Errors.empty() ? "it is disabled" : plugin.Errors.front()) + ".");
                continue;
            }
        }
        for (const auto& name : plugins.Order)
        {
            const auto& plugin = plugins.Plugins.at(name);
            if (plugin.Manifest.Type != PluginType::Runtime)
                continue;
            const PluginReport* report = nullptr;
            if (opened)
            {
                const auto& reports = opened->GetPluginHost().Reports();
                if (auto found = reports.find(name); found != reports.end())
                    report = &found->second;
            }
            try
            {
                for (auto& dll : RuntimePluginFiles(plugin, files, report))
                    files.push_back(std::move(dll));
                if (session.Inspect(plugin).Stale)
                    checks.Warnings.push_back("Plugin " + name + " has source files newer than its DLL.");
            }
            catch (const std::exception& error)
            {
                checks.Errors.push_back(error.what());
            }
        }
        if (opened)
        {
            // Project::RefreshAssets can rediscover manifests without restarting the host.
            using Modules = std::map<std::string, std::tuple<fs::path, std::string, std::vector<std::string>>>;
            Modules loaded, requested;
            for (const auto& [name, report] : opened->GetPluginHost().Reports())
                if (report.Type == PluginType::Runtime)
                    loaded[name] = {report.Directory, report.Version, report.Modules};
            for (const auto& name : plugins.Order)
            {
                const auto& plugin = plugins.Plugins.at(name);
                if (plugin.Manifest.Type == PluginType::Runtime)
                    requested[name] = {plugin.Directory, plugin.Manifest.Version, plugin.Manifest.Modules};
            }
            if (loaded != requested)
                checks.Errors.push_back("Restart the editor to load the changed runtime plugins.");
            for (const auto& [name, state] : opened->GetPluginHost().Reports())
                if (!state.Error.empty())
                {
                    if (state.Type == PluginType::Editor)
                        checks.Warnings.push_back(state.Error);
                    else if (checks.Errors.empty())
                        checks.Errors.push_back(state.Error);
                }
        }
        auto inspect = [&](const fs::path& file, const auto& components) {
            checks.Scenes.push_back(file);
            for (const auto& [component, owner] : components)
            {
                const auto separator = owner.find('/');
                const auto found = plugins.Plugins.find(owner.substr(0, separator));
                // The plugin host always qualifies names as Plugin/Module. Registrations
                // made directly by the engine have no descriptor to discover.
                const bool enabled = found == plugins.Plugins.end() ? separator == owner.npos :
                    found->second.Enabled && found->second.Manifest.Type == PluginType::Runtime;
                const auto& entries = ComponentRegistry::Runtime().Entries();
                if (enabled &&
                    std::any_of(entries.begin(), entries.end(), [&](const auto& entry) {
                        return entry.Name == component && entry.PluginModule == owner && entry.Deserialize;
                    }))
                    continue;
                auto message = file.filename().u8string() + " uses " + component + " but " +
                               (owner.empty() ? "its plugin" : "plugin " + owner) + " is missing or disabled.";
                if (std::find(checks.Errors.begin(), checks.Errors.end(), message) == checks.Errors.end())
                    checks.Errors.push_back(std::move(message));
            }
        };
        if (opened)
            VisitPluginDocuments(*opened, settings, inspect);
        return checks;
    }
} // namespace Kans
#endif
