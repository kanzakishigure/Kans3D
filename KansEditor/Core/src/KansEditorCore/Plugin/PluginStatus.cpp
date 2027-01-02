#include "PluginStatus.h"
#include <algorithm>
#include <set>
#include "PluginBuild.h"

namespace Kans
{
    namespace fs = std::filesystem;
    namespace
    {
        bool SourcesNewer(const fs::path& root, fs::file_time_type binary)
        {
            static const std::set<fs::path> extensions {
                ".cpp", ".cc", ".cxx", ".c", ".h", ".hpp", ".hxx", ".inl", ".cmake"};
            std::error_code                  ec;
            fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
            for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
            {
                const auto& path = it->path();
                const auto  leaf = path.filename();
                if (leaf == "Build" || leaf == "Binaries" || leaf == ".git" || leaf == ".vs" || leaf == "out")
                    it.disable_recursion_pending();
                else if ((extensions.count(path.extension()) || leaf == "CMakeLists.txt") &&
                         it->last_write_time(ec) > binary)
                    return true;
            }
            return false;
        }

        PluginStatus Refusal(const std::string& reason)
        {
            if (reason.find("different engine") != reason.npos ||
                reason.find("Incompatible EngineVersion") != reason.npos)
                return {"Built for another engine version", reason};
            return {"Refused", reason};
        }
    } // namespace

    void PluginSession::Capture(const PluginResolution& plugins, const PluginHost* host)
    {
        Reports.clear();
        Binaries.clear();
        if (host)
            Reports = host->Reports();
        for (const auto& [name, plugin] : plugins.Plugins)
            for (const auto& module : plugin.Manifest.Modules)
            {
                const auto      file = PluginBinaryPath(plugin.Directory, module);
                std::error_code ec;
                Binaries[file] = fs::last_write_time(file, ec);
            }
    }

    DiscoveredPlugin PluginSession::Buildable(const DiscoveredPlugin& plugin) const
    {
        auto result = plugin;
        auto& modules = result.Manifest.Modules;
        const auto found = Reports.find(plugin.Manifest.Name);
        const auto runtime = CompiledRuntimePluginModules();
        const auto editor = CompiledEditorPluginModules();
        modules.erase(std::remove_if(modules.begin(), modules.end(), [&](const auto& name) {
            if (found != Reports.end())
            {
                const auto& compiled = found->second.Compiled;
                if (std::find(compiled.begin(), compiled.end(), name) != compiled.end())
                    return true;
            }
            return FindCompiledModule(plugin, name, runtime) || FindCompiledModule(plugin, name, editor);
        }), modules.end());
        return result;
    }

    PluginStatus PluginSession::Inspect(const DiscoveredPlugin& plugin) const
    {
        const auto  found  = Reports.find(plugin.Manifest.Name);
        const auto* report = found == Reports.end() ? nullptr : &found->second;
        const bool  loaded = report && report->Error.empty();
        if (!plugin.Errors.empty())
            return Refusal(plugin.Errors.front());
        if (!plugin.Enabled)
            return loaded ? PluginStatus {"Restart needed", "Still loaded until you restart.", true} :
                            PluginStatus {"Disabled"};
        bool                              updated = false;
        std::optional<fs::file_time_type> oldest;
        const auto buildable = Buildable(plugin);
        for (const auto& module : buildable.Manifest.Modules)
        {
            const auto      file = PluginBinaryPath(plugin.Directory, module);
            std::error_code ec;
            const auto      time = fs::last_write_time(file, ec);
            if (ec)
                return PluginBuild::HasSource(plugin) ?
                           PluginStatus {"Not built yet"} :
                           PluginStatus {"Missing", file.filename().u8string() + " was not found."};
            const auto previous = Binaries.find(file);
            updated |= previous == Binaries.end() || previous->second != time;
            if (!oldest || *oldest > time)
                oldest = time;
        }
        if (!updated && report && !report->Error.empty())
            return Refusal(report->Error);
        if (oldest)
        {
            std::error_code ec;
            const auto stamp = fs::last_write_time(plugin.Directory / "Build/Kans/published", ec);
            // A later link can still contain code compiled before the source was saved.
            const auto built = ec ? *oldest : stamp;
            const auto shared = plugin.Directory.parent_path() / "CMakeLists.txt";
            if (SourcesNewer(plugin.Directory, built) ||
                (plugin.ProjectOwned && !fs::exists(plugin.Directory / "CMakeLists.txt", ec) &&
                 fs::last_write_time(shared, ec) > built))
                return {"Sources newer than the DLL", loaded ? "The previous build is loaded." : "", updated || !loaded, true};
        }
        if (updated || !loaded)
            return {"Restart needed", {}, true};
        return {"Loaded"};
    }
} // namespace Kans
