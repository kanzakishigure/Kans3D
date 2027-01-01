#include "PluginBuild.h"
#include "Kans3D/Asset/Product/ContentDigest.h"
#include <fstream>
#include <regex>
#include <set>
#include <sstream>

namespace Kans::PluginBuild
{
    namespace fs = std::filesystem;
    namespace
    {
#if defined(KS_DEBUG)
        constexpr auto Config = "Debug";
#elif defined(KS_DIST)
        constexpr auto Config = "Dist";
#else
        constexpr auto Config = "Release";
#endif

        fs::path BuildFolder(const DiscoveredPlugin& plugin) { return plugin.Directory / "Build/Kans"; }

        fs::path SourceRoot(const DiscoveredPlugin& plugin)
        {
            std::error_code ec;
            if (fs::is_regular_file(plugin.Directory / "CMakeLists.txt", ec))
                return plugin.Directory;
            // The SDK example declares sibling modules together using ROOT.
            const auto parent = plugin.Directory.parent_path();
            if (fs::is_regular_file(parent / "CMakeLists.txt", ec))
                return parent;
            return {};
        }

        fs::path BinaryDir(const DiscoveredPlugin& plugin)
        {
            // CMake caches absolute paths. A copied project must never reuse the original cache.
            const auto path = plugin.Directory.generic_u8string();
            return BuildFolder(plugin) / ("VS-" + ComputeContentDigest(path.data(), path.size()).substr(0, 12));
        }

        // Keep machine-specific paths and the VS startup target out of the author's CMake project.
        // The SDK's imported libraries supply IntelliSense with the same headers as the compiler.
        constexpr auto Workspace = R"cmake(cmake_minimum_required(VERSION 4.2)
project(KansPlugins LANGUAGES CXX)
find_package(Kans3D CONFIG REQUIRED)
add_subdirectory("${KANS_SOURCE}" modules EXCLUDE_FROM_ALL)
set(stage "${CMAKE_BINARY_DIR}/staged")
# Capture one cutoff before any module compiles, including builds started in Visual Studio.
set(started "${CMAKE_BINARY_DIR}/started")
add_custom_target(Kans.BuildStart COMMAND "${CMAKE_COMMAND}" -E touch "${started}" VERBATIM)
foreach(module IN LISTS KANS_MODULES)
    add_dependencies("${module}" Kans.BuildStart)
    target_compile_options("${module}" PRIVATE /Zi /Od /FC /diagnostics:column)
    target_link_options("${module}" PRIVATE /DEBUG:FULL)
    set_target_properties("${module}" PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${stage}/$<0:>"
        LIBRARY_OUTPUT_DIRECTORY "${stage}/$<0:>")
endforeach()
add_custom_target(KansEditor ALL
    COMMAND "${CMAKE_COMMAND}" "-Dstage=${stage}" "-Doutput=${CMAKE_CURRENT_SOURCE_DIR}/../../../Binaries/Win64"
        "-Dstarted=${started}" -P "${CMAKE_CURRENT_SOURCE_DIR}/Publish.cmake"
    DEPENDS ${KANS_MODULES} VERBATIM)
get_filename_component(editorFolder "${KANS_EDITOR}" DIRECTORY)
set_target_properties(KansEditor PROPERTIES
    VS_DEBUGGER_COMMAND "${KANS_EDITOR}"
    VS_DEBUGGER_COMMAND_ARGUMENTS "--project \"${KANS_PROJECT}\""
    VS_DEBUGGER_WORKING_DIRECTORY "${editorFolder}")
set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT KansEditor)
)cmake";

        // Never link into a loaded DLL. Windows allows renaming the mapped image,
        // which keeps the running editor on the old code until it closes.
        constexpr auto Publish = R"cmake(cmake_minimum_required(VERSION 4.2)
file(MAKE_DIRECTORY "${output}")
file(GLOB files RELATIVE "${stage}" "${stage}/*.dll")
foreach(file IN LISTS files)
    set(dest "${output}/${file}")
    file(COPY_FILE "${stage}/${file}" "${dest}.new" ONLY_IF_DIFFERENT)
    if(EXISTS "${dest}")
        file(SHA256 "${dest}" old)
        file(SHA256 "${dest}.new" fresh)
        if(old STREQUAL fresh)
            file(REMOVE "${dest}.new")
            continue()
        endif()
        # Another build may still have a mapped predecessor. Keep its filename distinct.
        set(backup "${dest}.${old}.previous")
        file(RENAME "${dest}" "${backup}")
    endif()
    file(RENAME "${dest}.new" "${dest}" RESULT problem)
    if(NOT problem STREQUAL "0")
        if(DEFINED backup AND EXISTS "${backup}")
            file(RENAME "${backup}" "${dest}")
        endif()
        message(FATAL_ERROR "Cannot publish ${file} (${problem})")
    endif()
    unset(backup)
    file(GLOB previous "${dest}.*.previous")
    foreach(path IN LISTS previous)
        # Ignore sharing violations until the old editor closes.
        execute_process(COMMAND "${CMAKE_COMMAND}" -E rm -f "${path}" ERROR_QUIET)
    endforeach()
endforeach()
file(RENAME "${started}" "${CMAKE_CURRENT_LIST_DIR}/../published")
)cmake";

        void Generate(const fs::path& path, const char* text)
        {
            std::ofstream file(path, std::ios::binary);
            file << text;
            file.close();
            if (!file)
                throw std::runtime_error("Cannot write " + path.u8string());
        }

        std::vector<std::string> Configure(const Tools& tools, const fs::path& project, const DiscoveredPlugin& plugin)
        {
            const auto folder = BuildFolder(plugin) / "Workspace";
            // Check both files before writing either one. Build/Kans may belong to a third-party project.
            for (auto name : {"CMakeLists.txt", "Publish.cmake"})
                if (fs::exists(folder / name))
                {
                    std::ifstream input(folder / name, std::ios::binary);
                    const std::string contents {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
                    // Upgrade only the exact generated scripts that stamped publication time.
                    const bool workspace = std::string_view(name) == "CMakeLists.txt";
                    const auto previous = workspace ?
                        "17afc4d9a5ad35452bc0993af8f34942ce4f1a4643db932e13ebc8f860df3a8e" :
                        "6696cd5cb2bb2320ff08dd120ee012135fdce8925e6abf4a9a36a034a94ff6e2";
                    if (contents != (workspace ? Workspace : Publish) &&
                        ComputeContentDigest(contents.data(), contents.size()) != previous)
                        throw std::runtime_error("Move your existing " + (folder / name).u8string() +
                                                 " out of the generated build folder first.");
                }
            fs::create_directories(folder);
            Generate(folder / "CMakeLists.txt", Workspace);
            Generate(folder / "Publish.cmake", Publish);
            std::string modules;
            for (const auto& module : plugin.Manifest.Modules)
                modules += (modules.empty() ? "" : ";") + module;
            return {tools.CMake.u8string(),
                    "-S",
                    folder.u8string(),
                    "-B",
                    BinaryDir(plugin).u8string(),
                    "-DKANS_SOURCE=" + SourceRoot(plugin).generic_u8string(),
                    "-G",
                    "Visual Studio 18 2026",
                    "-A",
                    "x64",
                    "-T",
                    "v145",
                    "-DCMAKE_GENERATOR_INSTANCE=" + tools.VisualStudio.generic_u8string(),
                    "-DCMAKE_CONFIGURATION_TYPES=" + std::string(Config),
                    "-DKans3D_DIR=" + (tools.SDK / "lib/cmake/Kans3D").generic_u8string(),
                    "-DKANS_MODULES=" + modules,
                    "-DKANS_EDITOR=" + tools.Editor.generic_u8string(),
                    "-DKANS_PROJECT=" + project.generic_u8string()};
        }
    } // namespace

    bool HasSource(const DiscoveredPlugin& plugin)
    {
        return plugin.ProjectOwned && !plugin.Manifest.Modules.empty() && !SourceRoot(plugin).empty();
    }

    namespace
    {
        void ConfigureDiagnostics(ScriptBuild::Result& result, const std::string& output, const fs::path& folder)
        {
            static const std::regex header(
                R"(^CMake (Error|Warning|Deprecation Warning)(?: \(dev\))? at (.+):([0-9]+)(?: \([^)]+\))?:\s*(.*)$)");
            std::istringstream lines(output);
            ScriptBuild::Diagnostic* current = nullptr;
            for (std::string line; std::getline(lines, line);)
            {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                std::smatch match;
                if (std::regex_match(line, match, header))
                {
                    auto file = fs::u8path(match[2].str());
                    if (file.is_relative())
                        file = folder / file;
                    const bool error = match[1] == "Error";
                    result.Diagnostics.push_back({file.lexically_normal(), std::stoi(match[3]), 1,
                                                  error ? "error" : "warning", "CMake", match[4]});
                    current = &result.Diagnostics.back();
                    if (error)
                        ++result.ErrorCount;
                }
                else if (current && line.rfind("  ", 0) == 0)
                {
                    if (!current->Message.empty())
                        current->Message += ' ';
                    current->Message += line.substr(2);
                }
                else
                    current = nullptr;
            }
        }

        void Diagnostics(ScriptBuild::Result& result, const DiscoveredPlugin& plugin)
        {
            const auto folder = BuildFolder(plugin);
            // MSBuild's file logger is UTF-8 even on machines with a legacy console code page.
            std::ifstream           log(folder / "build.log", std::ios::binary);
            std::set<std::string>   seen;
            static const std::regex pattern(
                R"(^\s*(?:\d+>)?(.+?)(?:\((\d+)(?:,(\d+))?\))?\s*:\s*(?:fatal )?(error|warning)\s+([A-Z]+\d+)\s*:\s*(.*)$)");
            for (std::string line; std::getline(log, line);)
            {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                if (line.rfind("\xef\xbb\xbf", 0) == 0)
                    line.erase(0, 3);
                if ((line.find("error ") == line.npos && line.find("warning ") == line.npos) ||
                    !seen.insert(line).second)
                    continue;
                std::smatch match;
                if (!std::regex_match(line, match, pattern))
                    continue;
                auto file = fs::u8path(match[1].str());
                if (!file.has_extension())
                    file = folder.parent_path().parent_path() / "CMakeLists.txt";
                else if (file.is_relative())
                    file = (BinaryDir(plugin) / "modules" / file).lexically_normal();
                result.Diagnostics.push_back({file,
                                              match[2].matched ? std::stoi(match[2]) : 1,
                                              match[3].matched ? std::stoi(match[3]) : 1,
                                              match[4],
                                              match[5],
                                              match[6]});
                if (match[4] == "error")
                    ++result.ErrorCount;
            }
        }
    } // namespace

    ScriptBuild::Result Run(const Tools&                         tools,
                            const fs::path&                      project,
                            const std::vector<DiscoveredPlugin>& plugins,
                            bool                                 generateOnly,
                            ScriptBuild::LineCallback            output,
                            ScriptBuild::Cancellation&           cancel)
    {
        ScriptBuild::Result result;
        auto                print = [&](const std::string& line) {
            result.Output += line + "\n";
            if (output)
                output(line);
        };
        try
        {
            if (auto problem = tools.Problem(); !problem.empty())
            {
                print(problem);
                return result;
            }
            for (const auto& plugin : plugins)
            {
                if (!HasSource(plugin))
                    throw std::runtime_error("Cannot find the CMake project for " + plugin.Manifest.Name);
                print("Configuring " + plugin.Manifest.Name);
                auto run = [&](std::vector<std::string> args, bool configure = false) {
                    auto step = ScriptBuild::RunProcess(std::move(args), plugin.Directory, output, &cancel);
                    if (configure)
                        ConfigureDiagnostics(result, step.Output, BuildFolder(plugin) / "Workspace");
                    result.Output += step.Output;
                    result.ExitCode = step.ExitCode;
                    return step.Success;
                };
                if (!run(Configure(tools, project, plugin), true))
                    return result;
                if (generateOnly)
                    continue;
                print("Building " + plugin.Manifest.Name);
                const auto folder = BuildFolder(plugin);
                const auto success =
                    run({tools.CMake.u8string(),
                         "--build",
                         BinaryDir(plugin).u8string(),
                         "--target",
                         "KansEditor",
                         "--config",
                         Config,
                         "--",
                         "/m:1",
                         "/nr:false",
                         "/flp:logfile=" + (folder / "build.log").u8string() + ";encoding=UTF-8;verbosity=minimal"});
                Diagnostics(result, plugin);
                if (!success)
                    return result;
            }
            result.Success = !plugins.empty();
        }
        catch (const std::exception& error)
        {
            print(error.what());
        }
        return result;
    }

    fs::path Solution(const DiscoveredPlugin& plugin)
    {
        const auto      path = BinaryDir(plugin);
        std::error_code ec;
        return path / (fs::exists(path / "KansPlugins.slnx", ec) ? "KansPlugins.slnx" : "KansPlugins.sln");
    }
} // namespace Kans::PluginBuild
