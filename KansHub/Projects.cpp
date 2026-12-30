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
            const auto     project = Checked(LoadProjectFile(file));
            RecentProjects recent(home / "recent-projects.yaml", 0);
            recent.Touch(file, project.Name, opened);
            Check(recent.Save());
        }
    } // namespace

    Library::Library(fs::path home, std::string publicKey) :
        Home(Absolute(home.empty() ? RecentProjects::DefaultStorageFile().parent_path() : home)),
        PublicKey(publicKey.empty() ? ReleaseKey : std::move(publicKey))
    {}

    std::vector<ProjectInfo> Library::Projects() const
    {
        RecentProjects list(Home / "recent-projects.yaml", 0);
        Check(list.Load());
        std::vector<ProjectInfo> result;
        for (const auto& entry : list.Entries())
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
                const auto project = Checked(LoadProjectFile(item.File));
                item.Name          = project.Name;
                item.Engine        = Distribution::ProjectVersion(item.File);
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
        Record(Home, Checked(Launcher::ResolveSelection(Absolute(file))), 0);
    }

    void Library::Forget(const fs::path& file) const
    {
        RecentProjects list(Home / "recent-projects.yaml");
        list.Remove(Absolute(file));
        Check(list.Save());
    }

    fs::path Library::Create(const fs::path& source, const fs::path& parent, const std::string& name) const
    {
        const auto location = Absolute(parent);
        if (auto error = Launcher::NewProjectProblem(location, name))
            throw Error(Code::Invalid, *error);
        fs::create_directories(location);
        auto file = Checked(CreateProjectFromTemplate(Absolute(source), location, name));
        Record(Home, file, 0);
        return file;
    }

    fs::path Library::Open(const fs::path& file, std::string id) const
    {
        const auto path = Checked(Launcher::ResolveSelection(Absolute(file)));
        if (id.empty())
            id = Distribution::ProjectVersion(path);
        auto       launching = Lock(Home / "launch.lock");
        const auto state     = State(Home);
        fs::path   program;
        for (const auto& [candidate, row] : state.at("versions").items())
        {
            if (!id.empty() && candidate != id)
                continue;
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
            throw Error(Code::Invalid, "No usable engine found for " + path.u8string() + " " + id);
        if (auto error = EditorProcess::SpawnEditor(program, path))
            throw Error(Code::Io, *error);
        Record(Home, path, std::time(nullptr));
        return program;
    }
} // namespace Kans::Hub
