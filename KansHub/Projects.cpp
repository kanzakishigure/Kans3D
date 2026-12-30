#include <ctime>
#include "Kans3D/Project/ProjectFile.h"
#include "Kans3D/Project/ProjectThumbnail.h"
#include "Kans3D/Project/RecentProjects.h"
#include "Distribution.h"
#include "Internal.h"
#include "KansEditorCore/Launcher/EditorProcess.h"
#include "KansEditorCore/Launcher/LauncherModel.h"
#include "Paths.h"
#include "Signing.h"

namespace Kans::Hub
{
    namespace
    {
        void Check(const std::optional<AssetError>& error)
        {
            if (error)
                throw Error(Code::Io, error->Message);
        }

        template<class T, class... U>
        T Checked(std::variant<T, U...> result)
        {
            if (auto error = std::get_if<AssetError>(&result))
                throw Error(Code::Invalid, error->Message);
            if (!std::holds_alternative<T>(result))
                throw Error(Code::Invalid, "This folder has no project file");
            return std::get<T>(std::move(result));
        }

        void Record(const fs::path& home, const fs::path& file, int64_t opened)
        {
            const auto     project = Checked(ReadProject(file, ProjectRead::Summary));
            RecentProjects recent(home / "recent-projects.yaml", 0);
            recent.Touch(file, project.Name, opened);
            Check(recent.Save());
        }

        std::vector<fs::path> RecentFiles(const fs::path& home)
        {
            std::vector<fs::path> files {home / "recent-projects.yaml"};
            if (fs::exists(home))
                for (const auto& entry : fs::directory_iterator(home))
                    if (fs::is_directory(entry.symlink_status()))
                    {
                        const auto file = entry.path() / "recent-projects.yaml";
                        if (fs::is_regular_file(fs::symlink_status(file)))
                            files.push_back(file);
                    }
            return files;
        }
    } // namespace

    Library::Library(fs::path home, std::string publicKey) :
        Home(Absolute(home.empty() ? RecentProjects::StorageDirectory() : home)),
        PublicKey(publicKey.empty() ? ReleaseKey : std::move(publicKey))
    {}

    std::vector<ProjectInfo> Library::Projects() const
    {
        std::vector<ProjectInfo> result;
        std::vector<RecentProjectEntry> entries;
        const auto                      files = RecentFiles(Home);
        for (const auto& file : files)
        {
            RecentProjects list(file, 0);
            if (auto error = list.Load())
            {
                auto& item   = result.emplace_back();
                item.File    = file;
                item.Problem = error->Message;
                continue;
            }
            entries.insert(entries.end(), list.Entries().begin(), list.Entries().end());
        }
        if (files.size() > 1)
            RecentProjects::SortAndDeduplicate(entries);
        for (const auto& entry : entries)
        {
            result.emplace_back();
            auto& item      = result.back();
            item.File       = entry.ProjectFile;
            item.Name       = entry.Name;
            item.LastOpened = entry.LastOpened;
            item.Missing    = !RecentProjects::Exists(entry);
            if (item.Missing)
                continue;
            try
            {
                const auto summary = Checked(ReadProject(item.File, ProjectRead::Summary));
                item.Name          = summary.Name;
                item.Engine        = summary.SavedEngineVersion;
                const auto project = Checked(LoadProjectFile(item.File));
                if (auto image = FindProjectThumbnail(MakeProjectConfig(item.File.parent_path(), project)))
                    item.Picture = *image;
            }
            catch (const std::exception& error)
            {
                item.Problem = error.what();
            }
        }
        return result;
    }

    Json Library::Templates(const fs::path& folder) const
    {
        if (!fs::is_directory(Absolute(folder)))
            throw Error(Code::Invalid, "Missing templates folder " + folder.u8string());
        Json result = Json::array();
        for (const auto& item : Launcher::ListTemplates(Absolute(folder)))
            result.push_back({{"name", item.Name}, {"folder", item.Directory.u8string()}});
        return result;
    }

    void Library::Add(const fs::path& file) const
    {
        Record(Home, Checked(Launcher::ResolveSelection(Absolute(file), ProjectRead::Summary)), 0);
    }

    void Library::Forget(const fs::path& file) const
    {
        std::string problems;
        for (const auto& path : RecentFiles(Home))
        {
            RecentProjects list(path, 0);
            if (auto error = list.Load())
            {
                problems += error->Message + "\n";
                continue;
            }
            const auto count = list.Entries().size();
            list.Remove(Absolute(file));
            if (list.Entries().size() != count)
                if (auto error = list.Save())
                    problems += error->Message + "\n";
        }
        if (!problems.empty())
            throw Error(Code::Io, problems);
    }

    fs::path Library::Create(const fs::path& source, const fs::path& parent, const std::string& name) const
    {
        const auto location = Absolute(parent);
        if (auto error = Launcher::NewProjectProblem(location, name))
            throw Error(Code::Invalid, *error);
        fs::create_directories(location);
        auto file = Checked(CreateProjectFromTemplate(Absolute(source), location, name, TemplateVersion::Preserve));
        Record(Home, file, 0);
        return file;
    }

    fs::path Library::Open(const fs::path& file, std::string id) const
    {
        const auto  path      = Checked(Launcher::ResolveSelection(Absolute(file), ProjectRead::Summary));
        const auto  saved     = Distribution::ProjectVersion(path);
        auto       launching = Lock(Home / "launch.lock");
        const auto state     = State(Home);
        const auto& versions  = state.at("versions");
        if (id.empty() && versions.contains(saved))
            id = saved;
        fs::path   program;
        for (const auto& [candidate, row] : versions.items())
        {
            if (!id.empty() && candidate != id)
                continue;
            const auto status = CompareProjectVersion(saved, candidate);
            if (id.empty() && !saved.empty() && status != ProjectVersion::Compatible)
                continue;
            if (status == ProjectVersion::Newer)
                throw Error(Code::Invalid, "This project needs engine " + saved + " or later.");
            const auto version = Inspect(candidate, row, false);
            if (!version.Problem.empty())
            {
                if (!id.empty())
                    throw Error(Code::Invalid, version.Problem);
                continue;
            }
            if (!program.empty())
                throw Error(Code::Invalid, "Choose an engine for this project");
            program = Distribution::Editor(version.Folder);
            if (version.Managed && HashFile(program) != row.at("files").at(program.filename().u8string()).at("sha256"))
                throw Error(Code::Invalid, "Damaged editor " + program.u8string());
        }
        if (program.empty())
            throw Error(Code::Invalid,
                        "No usable engine found for " + path.u8string() + " " + (id.empty() ? saved : id));
        if (auto error = EditorProcess::SpawnEditor(program, path))
            throw Error(Code::Io, *error);
        Record(Home, path, std::time(nullptr));
        return program;
    }
} // namespace Kans::Hub
