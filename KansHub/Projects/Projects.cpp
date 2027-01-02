#include <algorithm>
#include <ctime>
#include <unordered_set>
#include "Kans3D/Project/ProjectFile.h"
#include "Kans3D/Project/ProjectThumbnail.h"
#include "Kans3D/Project/RecentProjects.h"
#include "Engines/Distribution.h"
#include "Engines/Internal.h"
#include "Engines/Paths.h"
#include "Engines/Signing.h"
#include "KansEditorCore/Launcher/EditorProcess.h"
#include "KansEditorCore/Launcher/LauncherModel.h"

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

        void SaveList(const Library& client, const RecentProjects& recent)
        {
            std::string warning;
            Check(recent.Save(&warning));
            if (!warning.empty() && client.Warning)
                client.Warning(warning);
        }

        void Record(const Library& client, const fs::path& home, const fs::path& file, int64_t opened)
        {
            try
            {
                const auto     project = Checked(ReadProject(file, ProjectRead::Summary));
                RecentProjects recent(home / "recent-projects.yaml", 0);
                recent.Touch(file, project.Name, opened);
                SaveList(client, recent);
            }
            catch (const std::exception& error)
            {
                if (!opened || !client.Warning)
                    throw;
                client.Warning(std::string("Project opened. Cannot update recent projects. ") + error.what());
            }
        }

        std::vector<fs::path> RecentFiles(const fs::path& home)
        {
            std::vector<fs::path> files {home / "recent-projects.yaml"};
            if (fs::exists(home))
                for (const auto& entry : fs::directory_iterator(home))
                {
                    std::error_code ec;
                    if (!entry.is_directory(ec) && !ec)
                        continue;
                    const auto file = entry.path() / "recent-projects.yaml";
                    // Leave inaccessible files to Load so their error stays with
                    // that list and does not hide healthy engine versions.
                    if (fs::is_regular_file(file, ec) || (ec && ec != std::errc::no_such_file_or_directory))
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
        std::vector<ProjectInfo>        result;
        std::vector<RecentProjectEntry> entries;
        const auto                      files = RecentFiles(Home);
        for (const auto& file : files)
        {
            RecentProjects list(file, 0, Home);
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
        RecentProjects                  pins(Home / "pinned-projects.yaml", 0);
        std::unordered_set<std::string> pinned;
        if (auto error = pins.Load())
        {
            auto& item   = result.emplace_back();
            item.File    = Home / "pinned-projects.yaml";
            item.Problem = error->Message;
        }
        else
            for (const auto& entry : pins.Entries())
                pinned.insert(RecentProjects::ProjectKey(entry.ProjectFile));
        for (const auto& entry : entries)
        {
            result.emplace_back();
            auto& item      = result.back();
            item.File       = entry.ProjectFile;
            item.Name       = entry.Name;
            item.LastOpened = entry.LastOpened;
            item.Pinned     = !pinned.empty() && pinned.count(RecentProjects::ProjectKey(item.File)) != 0;
            item.Missing    = !RecentProjects::Exists(entry);
            if (item.Missing)
                continue;
            try
            {
                const auto summary = Checked(ReadProject(item.File, ProjectRead::Summary));
                item.Name          = summary.Name;
                item.Engine        = summary.SavedEngineVersion;
                auto loaded        = LoadProjectFile(item.File);
                if (const auto* error = std::get_if<AssetError>(&loaded);
                    error && error->Code == AssetErrorCode::UnsupportedVersion)
                    continue;
                const auto project = Checked(std::move(loaded));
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
        Record(*this, Home, Checked(Launcher::ResolveSelection(Absolute(file), ProjectRead::Summary)), 0);
    }

    ProjectHistory Library::Forget(const fs::path& file) const { return Forget(std::vector<fs::path> {file}); }

    ProjectHistory Library::Forget(const std::vector<fs::path>& projects) const
    {
        ProjectHistory removed;
        std::unordered_set<std::string> keys;
        for (const auto& file : projects)
            keys.insert(RecentProjects::ProjectKey(RecentProjects::Identity(file)));
        auto files = RecentFiles(Home);
        std::sort(files.begin(), files.end());
        // The legacy pin migration always takes the pin lock last.
        files.push_back(Home / "pinned-projects.yaml");
        Check(
            RecentProjects::EditLists(files, Home, [&](const fs::path& path, std::vector<RecentProjectEntry>& entries) {
                size_t index = 0;
                auto   end   = std::remove_if(entries.begin(), entries.end(), [&](const RecentProjectEntry& entry) {
                    const auto position = index++;
                    if (!keys.count(RecentProjects::ProjectKey(entry.ProjectFile)))
                        return false;
                    removed[path].emplace_back(position, entry);
                    return true;
                });
                entries.erase(end, entries.end());
                return removed.count(path) != 0;
            }));
        return removed;
    }

    void Library::Restore(const ProjectHistory& history) const
    {
        std::vector<fs::path> files;
        const auto            pins = Home / "pinned-projects.yaml";
        for (const auto& row : history)
            if (row.first != pins)
                files.push_back(row.first);
        if (history.count(pins))
            files.push_back(pins);
        Check(
            RecentProjects::EditLists(files, Home, [&](const fs::path& path, std::vector<RecentProjectEntry>& entries) {
                std::unordered_set<std::string> existing;
                for (const auto& entry : entries)
                    existing.insert(RecentProjects::ProjectKey(entry.ProjectFile));
                for (const auto& [index, entry] : history.at(path))
                    if (!existing.count(RecentProjects::ProjectKey(entry.ProjectFile)))
                        entries.insert(entries.begin() + std::min(index, entries.size()), entry);
                return true;
            }));
    }

    void Library::SetPins(const std::vector<ProjectInfo>& items, bool pinned) const
    {
        RecentProjects pins(Home / "pinned-projects.yaml", 0);
        for (const auto& item : items)
            if (pinned)
                pins.Touch(item.File, item.Name, item.LastOpened);
            else
                pins.Remove(item.File);
        SaveList(*this, pins);
    }

    void Library::Restore(const ProjectInfo& item) const
    {
        RecentProjects list(Home / "recent-projects.yaml", 0);
        list.Touch(item.File, item.Name, item.LastOpened);
        SaveList(*this, list);
        SetPins({item}, item.Pinned);
    }

    fs::path Library::Create(const fs::path& source, const fs::path& parent, const std::string& name) const
    {
        const auto location = Absolute(parent);
        if (auto error = Launcher::NewProjectProblem(location, name))
            throw Error(Code::Invalid, *error);
        fs::create_directories(location);
        auto file = Checked(CreateProjectFromTemplate(Absolute(source), location, name, TemplateVersion::Preserve));
        Record(*this, Home, file, 0);
        return file;
    }

#ifdef _WIN32
    bool Library::OpenSaved(const fs::path& file, const std::string& saved, EditorExit* poll) const
    {
        if (saved.empty())
            return false;
        try
        {
            Open(file, saved, poll);
            return true;
        }
        catch (const Error& error)
        {
            if (error.Reason != Code::Invalid)
                throw;
            return false;
        }
    }
#endif

    fs::path Library::Open(const fs::path& file, std::string id, EditorExit* poll, const std::string& preferred) const
    {
        const auto  path      = Checked(Launcher::ResolveSelection(Absolute(file), ProjectRead::Summary));
        const auto  saved     = Distribution::ProjectVersion(path);
        auto        launching = Lock(Home / "launch.lock");
        const auto  state     = State(Home);
        const auto& versions  = state.at("versions");
        if (id.empty() && !preferred.empty() && versions.contains(preferred) &&
            versions.at(preferred).value("release", preferred) == saved)
            id = preferred;
        if (id.empty() && versions.contains(saved))
            id = saved;
        fs::path program;
        for (const auto& [candidate, row] : versions.items())
        {
            if (!id.empty() && candidate != id)
                continue;
            const auto release = row.value("release", candidate);
            const auto status  = CompareProjectVersion(saved, release);
            if (id.empty() && !saved.empty() && saved != release && status != ProjectVersion::Compatible)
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
        {
            const auto& required = id.empty() ? saved : id;
            throw Error(Code::Invalid,
                        required.empty() ?
                            "Install an engine to open this project." :
                            "Install Kans3D " + required + " or choose another version in the project menu.");
        }
        if (auto error = EditorProcess::SpawnEditor(program, path, poll))
            throw Error(Code::Io, *error);
        Record(*this, Home, path, std::time(nullptr));
        return program;
    }
} // namespace Kans::Hub
