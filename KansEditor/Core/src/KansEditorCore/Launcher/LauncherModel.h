#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <variant>
#include <vector>
#include "Kans3D/Project/ProjectSelection.h"
#include "KansEditorCore/Profiling/BenchmarkOptions.h"

// Project launcher logic without UI, shared by the launcher layer and the editor's File menu.
namespace Kans::Launcher
{
    struct ProjectTemplate
    {
        std::string           Name;
        std::filesystem::path Directory;
    };

    // A folder that holds no .kproj yet; the launcher offers to create one.
    struct MissingProjectFile
    {
        std::filesystem::path Folder;
    };

    using Selection = std::variant<std::filesystem::path /* .kproj */, MissingProjectFile, AssetError>;

    // Resolves a path picked by the user: a valid .kproj, or a folder holding exactly one.
    KANS_API Selection ResolveSelection(const std::filesystem::path& path, ProjectRead mode = ProjectRead::Selection);
    // Creates <Folder>.kproj in a folder without one (and its asset folder) and returns it.
    KANS_API std::variant<std::filesystem::path, AssetError>
    CreateProjectFile(const std::filesystem::path& folder, TemplateVersion version = TemplateVersion::CurrentEngine);

    // Subfolders of `templatesDir` holding a .kproj, sorted with Blank first.
    KANS_API std::vector<ProjectTemplate> ListTemplates(const std::filesystem::path& templatesDir);
    // Why `location / name` cannot become a new project, or nothing when it can.
    KANS_API std::optional<std::string> NewProjectProblem(const std::filesystem::path& location,
                                                          const std::string&           name);
    // A free "<base>", "<base>2", ... name inside `location`.
    KANS_API std::string UniqueProjectName(const std::filesystem::path& location, const std::string& base);
    // Where new projects go: next to the most recent one, else a folder in the user's home.
    KANS_API std::filesystem::path DefaultLocation(const std::vector<std::filesystem::path>& recentProjectFiles,
                                                   const std::filesystem::path&              home);
    KANS_API std::filesystem::path HomeDirectory();

    // "just now", "5 minutes ago", "yesterday", "3 days ago", or the date.
    KANS_API std::string FormatLastOpened(int64_t now, int64_t then);

    struct LaunchArguments
    {
        std::filesystem::path Project; // Empty: show the launcher.
        std::string           Error;
        std::optional<Benchmark::Options> Benchmark;
    };
    KANS_API LaunchArguments ParseLaunchArguments(int argc, const char* const* argv);
    // Panel layout and per-project editor state: kept with the project's derived data.
    KANS_API std::filesystem::path LayoutFile(const std::filesystem::path& projectRoot,
                                              const std::filesystem::path& cacheDirectory);
} // namespace Kans::Launcher
