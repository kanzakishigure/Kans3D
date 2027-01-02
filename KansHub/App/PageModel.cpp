#include "PageModel.h"
#ifdef _WIN32
#include <thread>
#include "Setup/Registration.h"
#endif
#include <algorithm>
#include <cctype>
#include <cstdio>
#include "Kans3D/Project/RecentProjects.h"
#include "Engines/Distribution.h"
#include "Engines/Internal.h"
#include "KansEditorCore/Launcher/LauncherModel.h"

namespace Kans::Hub
{
    namespace
    {
        struct Snapshot
        {
            fs::path                 Choice;
            std::vector<Version>     Engines;
            std::vector<ProjectInfo> Items;
            std::vector<Example>     Samples;
            std::string              Warning, Preferred, FreeSpace;
        };

        template<class T>
        bool Ready(std::future<T>& work)
        {
            return work.valid() && work.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        }

        std::string Fold(std::string value)
        {
            for (auto& ch : value)
                ch = char(std::tolower(static_cast<unsigned char>(ch)));
            return value;
        }
    } // namespace

    float Job::Ratio() const
    {
        if (Done || Finishing())
            return 1.f;
        return Status.Total ? std::clamp(float(Status.Bytes) / float(Status.Total), 0.f, 1.f) : 0.f;
    }

    PageModel::PageModel(fs::path home, std::string publicKey) :
        Client(home, std::move(publicKey)), Home(home.empty() ? RecentProjects::StorageDirectory() : home)
    {
        Client.Warning = [this](const std::string& text) { ListWarning = text; };
        DefaultFolder  = (Launcher::HomeDirectory() / "Kans3D").u8string();
        ProjectsFolder = Launcher::DefaultLocation({}, Launcher::HomeDirectory()).u8string();
    }
    PageModel::~PageModel()
    {
        Closing = true;
#ifdef _WIN32
        if (CancelLookup)
        {
            *CancelLookup = true;
            Task          = {};
        }
#endif
        Pause();
        if (Transfer.valid())
            FinishTransfer();
        if (Task.valid())
            Task.wait();
        if (Fetching.valid())
            Fetching.wait();
    }

    void PageModel::ReadyForProject(const std::string& version)
    {
        CompletedId = version;
        FirstStart  = true;
        Navigate(Page::Ready);
    }

    void PageModel::Start(const fs::path& adjacent)
    {
        Adjacent = adjacent;
        try
        {
            BaseUrl = Client.Base();
#ifdef _WIN32
            const auto hub = State(Home).value("hub", Json::object());
            HubSetup       = fs::u8path(hub.value("setup", ""));
            HubUninstall   = Setup::Uninstaller(hub);
#endif
            if (fs::exists(Home / "preferences.json"))
            {
                auto settings  = Json::parse(Read(Home / "preferences.json"));
                List           = settings.value("list", false);
                ByName         = settings.value("name", false);
#ifdef _WIN32
                KeepRunning    = settings.value("keepRunning", true);
                TrayHintShown  = settings.value("trayHintShown", false);
                SetupPending   = settings.value("setupPending", false);
#endif
                DefaultFolder  = settings.value("engines", DefaultFolder);
                ProjectsFolder = settings.value("projects", ProjectsFolder);
            }
            if (fs::exists(Home / "downloads.json"))
            {
                auto pending = Json::parse(Read(Home / "downloads.json"));
                for (const auto& row : pending)
                    Jobs.push_back({row.at("id").get<std::string>(),
                                    row.at("folder").get<std::string>(),
                                    row.at("components").get<Names>(),
                                    row.at("repair").get<bool>()});
            }
        }
        catch (const std::exception& error)
        {
            Notify(error.what());
        }
        Starting = true;
        Refresh();
    }

#ifdef _WIN32
    void PageModel::PauseForSessionEnd()
    {
        if (Transferring() && Control == Action::Continue)
        {
            SessionPaused = true;
            Control       = Action::Pause;
        }
    }

    void PageModel::CancelSessionEnd()
    {
        if (!SessionPaused)
            return;
        if (Transferring())
            Control = Action::Continue;
        else
            Run(Active);
    }

    void PageModel::RecordTrayHint()
    {
        TrayHintShown = true;
        fs::create_directories(Home);
        auto file                 = Home / "preferences.json";
        auto settings             = fs::exists(file) ? Json::parse(Read(file)) : Json {{"setupPending", true}};
        SetupPending              = settings.value("setupPending", false);
        settings["trayHintShown"] = true;
        Write(file, settings.dump());
    }
#endif

    void PageModel::SavePreferences(bool saveView)
    {
        fs::create_directories(Home);
        auto file = Home / "preferences.json";
        if (!saveView && !SetupPending && fs::exists(file))
            return;
        auto settings = fs::exists(file) ? Json::parse(Read(file)) : Json::object();
#ifdef _WIN32
        settings.erase("setupPending");
        SetupPending = false;
#endif
        if (saveView)
        {
            settings["list"] = List;
            settings["name"] = ByName;
#ifdef _WIN32
            settings["keepRunning"]   = KeepRunning;
            settings["trayHintShown"] = TrayHintShown;
#endif
        }
        Write(file, settings.dump());
    }

    void PageModel::Notify(std::string text, Severity level)
    {
        Message      = std::move(text);
        MessageLevel = level;
    }

    void PageModel::SaveSettings()
    {
        if (Busy())
            Notify("Wait for the current operation to finish.");
        else if (!fs::u8path(Draft.Engines).is_absolute() || !fs::u8path(Draft.Projects).is_absolute())
            Notify("Choose full folder paths.");
        else
        {
            auto file            = Home / "preferences.json";
            auto settings        = fs::exists(file) ? Json::parse(Read(file)) : Json::object();
            settings["engines"]  = Draft.Engines;
            settings["projects"] = Draft.Projects;
            Client.SetBase(Draft.Url);
            BaseUrl = Draft.Url;
            Catalog.clear();
            Write(file, settings.dump());
            if (DefaultFolder != Draft.Engines)
                FreeSpace.clear();
            DefaultFolder  = Draft.Engines;
            ProjectsFolder = Draft.Projects;
            Notify("Settings saved", Severity::Information);
        }
    }

    void PageModel::Refresh(bool verify)
    {
        if (Task.valid())
        {
            RefreshPending = true;
            VerifyPending |= verify;
            return;
        }
        verify |= VerifyPending;
        VerifyPending     = false;
        RefreshPending    = false;
        auto result       = std::make_shared<Snapshot>();
        result->Preferred = PreferredId;
        auto adjacent     = std::exchange(Adjacent, fs::path {});
        result->Choice    = ProjectChoice;
        auto scan         = [client = Client, result, verify, folder = DefaultFolder, adjacent]() mutable {
            client.Warning = {};
            try
            {
                result->Items = client.Projects();
                if (!result->Choice.empty())
                {
                    const auto key = RecentProjects::ProjectKey(result->Choice);
                    for (const auto& project : result->Items)
                        if (RecentProjects::ProjectKey(project.File) == key)
                        {
                            result->Choice = project.File;
                            break;
                        }
                }
            }
            catch (const std::exception& error)
            {
                result->Warning = error.what();
            }
            try
            {
                result->Engines = client.Installed(verify);
                if (!adjacent.empty() && fs::is_regular_file(Distribution::Editor(adjacent)))
                {
                    result->Preferred = client.Discover(adjacent).Id;
                    result->Engines   = client.Installed(verify);
                }
                // Keep this window's adjacent installation first for new projects.
                const auto preferred = std::find_if(result->Engines.begin(),
                                                    result->Engines.end(),
                                                    [&](const Version& v) { return v.Id == result->Preferred; });
                if (preferred != result->Engines.end())
                    std::rotate(result->Engines.begin(), preferred, preferred + 1);
                for (const auto& version : result->Engines)
                    if (version.Problem.empty())
                        for (const auto& example : Launcher::ListTemplates(version.Folder / "Samples"))
                            result->Samples.push_back({example.Name, version.Id, example.Directory});
            }
            catch (const std::exception& error)
            {
                result->Warning += error.what();
            }
            // Query once with the library snapshot, never on the render thread.
            const auto root = fs::u8path(folder).root_path();
            if (root.has_root_name())
            {
                std::error_code ec;
                const auto      disk  = fs::space(root, ec);
                const auto      drive = root.root_name().u8string();
                result->FreeSpace =
                    ec ? "Free space unavailable on " + drive : Bytes(disk.available) + " free on " + drive;
            }
        };
#ifdef _WIN32
        if (!ProjectChoice.empty() && adjacent.empty())
            RunLookup([scan = std::move(scan)](const std::atomic<bool>&) mutable { scan(); });
        else
#endif
            Task = std::async(std::launch::async, std::move(scan));
        Complete = [this, result] {
            ++Revision;
            PreferredId   = std::move(result->Preferred);
            FreeSpace     = std::move(result->FreeSpace);
            Projects      = std::move(result->Items);
            ProjectChoice = std::move(result->Choice);
            Versions      = std::move(result->Engines);
            Samples       = std::move(result->Samples);
            if (!result->Warning.empty())
                Notify(result->Warning);
            if (Starting)
            {
                Starting = false;
                if (!ComponentsVersion.empty())
                {
                    const auto* version = Find(ComponentsVersion);
                    if (version && version->Managed)
                        Configure(version->Id, true);
                    else
                        Navigate(Page::Engines);
                    return;
                }
                if (Current == Page::New && !CompletedId.empty() && Id == CompletedId && Templates.empty())
                    LoadTemplates();
                if (Versions.empty() && Projects.empty() && Jobs.empty() && Message.empty() &&
                    (SetupPending || !fs::exists(Home / "preferences.json")))
                {
                    FirstStart = true;
                    Configure();
                }
            }
        };
    }

    void PageModel::Navigate(Page page)
    {
        if (page != Page::Setup && page != Page::Installing && page != Page::Ready)
            FirstStart = false;
        if (page == Page::Settings && Current != page)
            Draft = {DefaultFolder, ProjectsFolder, BaseUrl};
        Current     = page;
        ResetScroll = true;
        if (page == Page::Updates && Catalog.empty())
            CheckUpdates();
    }

    void PageModel::CheckUpdates()
    {
        if (Fetching.valid())
            return;
        Offline.clear();
        Fetching = std::async(std::launch::async, [this] {
            return Client.Available(
                [this](const Progress&) { return Closing.load() ? Action::Cancel : Action::Continue; });
        });
    }

    bool PageModel::Busy() const
    {
#ifdef _WIN32
        if (!Forwarded.empty())
            return true;
#endif
        return Working() || Fetching.valid() || Transfer.valid();
    }

    void PageModel::FinishTransfer()
    {
        auto& job   = Jobs[Active];
        job.Running = false;
        try
        {
            auto result = Transfer.get();
            job.Done    = true;
            if (!result.PreservedFolder.empty())
                Notify("Kept your files in " + result.PreservedFolder.u8string(), Severity::Information);
            if (!Closing && Current == Page::Installing)
            {
                CompletedId = result.Id;
                auto old =
                    std::find_if(Versions.begin(), Versions.end(), [&](const Version& v) { return v.Id == result.Id; });
                if (old == Versions.end())
                    Versions.push_back(result);
                else
                    *old = result;
                Navigate(Page::Ready);
            }
            if (!Closing)
                Refresh();
            StoreJobs();
            SavePreferences(false);
        }
        catch (const std::exception& error)
        {
            auto failure = dynamic_cast<const Error*>(&error);
            if (Closing && (!failure || failure->Reason != Code::Paused))
                std::fprintf(stderr, "Hub download: %s\n", error.what());
            else if (job.Done)
                Notify(error.what());
            else if (!failure || failure->Reason != Code::Paused)
                job.Failure = error.what();
        }
#ifdef _WIN32
        if (job.Done || !job.Failure.empty())
            SessionPaused = false;
        // The worker may have observed Pause just before Windows cancelled the shutdown.
        if (SessionPaused && Control == Action::Continue)
        {
            try
            {
                Run(Active);
            }
            catch (const std::exception& error)
            {
                Notify(error.what());
            }
        }
#endif
    }

    bool PageModel::Poll()
    {
        bool redraw = false;
        if (Ready(Fetching))
        {
            redraw = true;
            try
            {
                Catalog = Fetching.get();
                if (Current == Page::Setup)
                    SelectVersion(Id);
            }
            catch (const std::exception& error)
            {
                Offline = error.what();
            }
        }
        if (Transfer.valid())
        {
            std::lock_guard<std::mutex> lock(Guard);
            const auto&                 previous = Jobs[Active].Status;
            if (previous.Stage != Latest.Stage || previous.File != Latest.File || previous.Bytes != Latest.Bytes ||
                previous.Total != Latest.Total || previous.BytesPerSecond != Latest.BytesPerSecond)
            {
                Jobs[Active].Status = Latest;
                redraw              = true;
            }
        }
        // An older list snapshot must not replace the version on the ready page.
        if (Ready(Transfer) && (Current != Page::Installing || !Working()))
        {
            redraw = true;
            FinishTransfer();
        }
        if (Ready(Task))
        {
#ifdef _WIN32
            CancelLookup.reset();
#endif
            redraw      = true;
            auto finish = std::move(Complete);
            Complete    = {};
            try
            {
                Task.get();
                if (finish)
                    finish();
            }
            catch (const std::exception& error)
            {
                Notify(error.what());
            }
            if (!Task.valid() && !PendingActions.empty())
            {
                auto next = std::move(PendingActions.front());
                PendingActions.pop_front();
                next();
            }
            if (RefreshPending && !Task.valid())
                Refresh();
        }
        bool editorClosed = false;
        for (auto it = Editors.begin(); it != Editors.end();)
        {
            const auto code = it->second();
            if (!code)
            {
                ++it;
                continue;
            }
            if (*code != 0)
            {
                const auto file = it->first.filename().u8string();
                switch (*code)
                {
                    case 1:
                        Notify("The editor could not open " + file + ".");
                        break;
                    case 2:
                        Notify("Check the project path for " + file + ".");
                        break;
                    case 3:
                        Notify("Opening " + file + " was cancelled.", Severity::Information);
                        break;
                    case -1:
                        Notify("Could not read the editor exit code for " + file + ".");
                        break;
                    default:
                        Notify("The editor closed with code " + std::to_string(*code) + " for " + file + ".");
                        break;
                }
            }
            editorClosed = true;
            it           = Editors.erase(it);
        }
        if (editorClosed)
            Refresh();
#ifdef _WIN32
        if (CanActivate() && !Forwarded.empty())
        {
            auto ready =
                std::find_if(Forwarded.begin(), Forwarded.end(), [](auto& item) { return Ready(item.Version); });
            if (ready != Forwarded.end())
            {
                auto project = std::move(*ready);
                Forwarded.erase(ready);
                try
                {
                    OpenForwarded(project.File, project.Version.get());
                }
                catch (const std::exception& error)
                {
                    Notify(error.what());
                }
                redraw = true;
            }
        }
#endif
        return redraw || editorClosed;
    }

    int PageModel::Columns(float width, bool pinned) { return std::max(1, int((width + 20) / (pinned ? 370 : 290))); }

    bool PageModel::HasRelease(const std::string& release) const
    {
        return std::any_of(Versions.begin(), Versions.end(), [&](const Version& v) { return v.Release() == release; });
    }

    const Version* PageModel::Find(const std::string& id) const
    {
        for (const auto& version : Versions)
            if (version.Id == id)
                return &version;
        return nullptr;
    }

    std::vector<const ProjectInfo*> PageModel::Group(bool pinned) const
    {
        std::vector<const ProjectInfo*> group;
        auto                            needle = Fold(Search);
        for (const auto& item : Projects)
            if (item.Pinned == pinned &&
                (needle.empty() || Fold(item.Name + " " + item.File.u8string()).find(needle) != std::string::npos))
                group.push_back(&item);
        if (ByName)
            std::stable_sort(group.begin(), group.end(), [](auto a, auto b) { return Fold(a->Name) < Fold(b->Name); });
        return group;
    }

    void PageModel::ClearSelection()
    {
        SelectedFiles.clear();
        Anchor.clear();
    }

    void PageModel::Select(const fs::path& file, bool toggle, bool range)
    {
        if (!toggle)
            SelectedFiles.clear();
        if (range && !Anchor.empty())
        {
            auto shown  = Group(true);
            auto recent = Group(false);
            shown.insert(shown.end(), recent.begin(), recent.end());
            auto position = [&](const fs::path& path) {
                return std::find_if(
                    shown.begin(), shown.end(), [&](const ProjectInfo* item) { return item->File == path; });
            };
            auto a = position(Anchor), b = position(file);
            if (a != shown.end() && b != shown.end())
            {
                if (a > b)
                    std::swap(a, b);
                for (; a <= b; ++a)
                    SelectedFiles.insert((*a)->File);
                Anchor = file;
                return;
            }
        }
        if (!toggle || !SelectedFiles.erase(file))
            SelectedFiles.insert(file);
        Anchor = file;
    }

    std::vector<ProjectInfo> PageModel::Selection() const
    {
        std::vector<ProjectInfo> items;
        for (const auto& item : Projects)
            if (SelectedFiles.count(item.File))
                items.push_back(item);
        return items;
    }

    bool PageModel::AllPinned() const
    {
        return std::all_of(Projects.begin(), Projects.end(), [&](const ProjectInfo& item) {
            return item.Pinned || !SelectedFiles.count(item.File);
        });
    }

    void PageModel::RunAndRefresh(std::function<void()> work, std::function<void()> finish)
    {
        if (Task.valid())
        {
            PendingActions.emplace_back([this, work, finish] { RunAndRefresh(work, finish); });
            return;
        }
        Task     = std::async(std::launch::async, std::move(work));
        Complete = [this, finish] {
            finish();
            Refresh();
        };
    }

    void PageModel::Pin(const ProjectInfo& item) { PinProjects({item}); }

    void PageModel::PinProjects(std::vector<ProjectInfo> items)
    {
        const bool pin = std::any_of(items.begin(), items.end(), [](const ProjectInfo& item) { return !item.Pinned; });
        auto       warning = std::make_shared<std::string>();
        RunAndRefresh(
            [client = Client, items = std::move(items), pin, warning]() mutable {
                client.Warning = [warning](const std::string& message) { *warning = message; };
                client.SetPins(items, pin);
            },
            [this, warning] { Notify(*warning); });
    }

    void PageModel::Forget(const ProjectInfo& item) { ForgetProjects({item}); }

    void PageModel::ForgetProjects(std::vector<ProjectInfo> items)
    {
        if (items.empty())
            return;
        auto                  history = std::make_shared<ProjectHistory>();
        std::vector<fs::path> files;
        for (const auto& item : items)
            files.push_back(item.File);
        RunAndRefresh([this, files, history] { *history = Client.Forget(files); },
                      [this, history, first = items.front(), count = items.size()] {
                          if (history->empty())
                              return;
                          RemovedHistory = std::move(*history);
                          Message.clear();
                          Removed      = first;
                          RemovedCount = count;
                          ClearSelection();
                      });
    }

    void PageModel::Undo()
    {
        if (!Removed)
            return;
        RunAndRefresh([this, history = RemovedHistory] { Client.Restore(history); },
                      [this] {
                          RemovedHistory.clear();
                          Removed.reset();
                          Message.clear();
                      });
    }

    void PageModel::LocateEngine(const fs::path& path)
    {
        auto problem = std::make_shared<std::string>();
        Notify("Checking engine...", Severity::Information);
        RunAndRefresh([this, path, problem] { *problem = Client.Discover(path, path.filename().u8string()).Problem; },
                      [this, problem] { Notify(*problem); });
    }

    void PageModel::SelectProject(const fs::path& selection) { ResolveProject(selection, false); }

    void PageModel::ResolveProject(const fs::path& selection, bool create)
    {
        if (Task.valid())
        {
            PendingActions.emplace_back([this, selection, create] { ResolveProject(selection, create); });
            return;
        }
        Notify(create ? "Creating project file..." : "Checking project...", Severity::Information);
        Task = std::async(std::launch::async, [this, selection, create] {
            if (create)
            {
                auto result = Launcher::CreateProjectFile(selection, TemplateVersion::Preserve);
                if (auto file = std::get_if<fs::path>(&result))
                    Complete = [this, file = *file] { Open(file); };
                else
                    throw Error(Code::Io, std::get<AssetError>(result).Message);
                return;
            }
            auto result = Launcher::ResolveSelection(selection, ProjectRead::Summary);
            if (auto file = std::get_if<fs::path>(&result))
                Complete = [this, file = *file] { Open(file); };
            else if (auto missing = std::get_if<Launcher::MissingProjectFile>(&result))
                Complete = [this, folder = missing->Folder] {
                    Message.clear();
                    PendingFolder = folder;
                };
            else
                throw Error(Code::Invalid, std::get<AssetError>(result).Message);
        });
    }

    void PageModel::ConfirmProject(bool create)
    {
        auto folder = std::exchange(PendingFolder, fs::path {});
        if (create && !folder.empty())
            ResolveProject(folder, true);
    }

#ifdef _WIN32
    void PageModel::RunLookup(std::function<void(const std::atomic<bool>&)> work)
    {
        // Setup must be able to exit the Hub even during a stalled network read.
        auto                       cancel = std::make_shared<std::atomic<bool>>(false);
        std::packaged_task<void()> lookup([work = std::move(work), cancel] { work(*cancel); });
        auto                       ready = lookup.get_future();
        std::thread(std::move(lookup)).detach();
        Task         = std::move(ready);
        CancelLookup = std::move(cancel);
    }

    bool PageModel::CanActivate() const
    {
        return !Working() && ProjectChoice.empty() && !(Current == Page::Projects && ChoosingEngine);
    }

    void PageModel::OpenFromExplorer(const fs::path& file)
    {
        if (Working())
        {
            PendingActions.emplace_back([this, file] { OpenFromExplorer(file); });
            return;
        }
        // A stalled share must not occupy the project queue or hold up shutdown.
        std::packaged_task<std::string()> read([file] { return Distribution::ProjectVersion(file); });
        auto                              version = read.get_future();
        std::thread(std::move(read)).detach();
        Forwarded.push_back({file, std::move(version)});
    }

    void PageModel::OpenForwarded(const fs::path& file, const std::string& saved)
    {
        auto poll   = std::make_shared<EditorExit>();
        auto notice = std::make_shared<std::string>();
        RunLookup([client = Client, file, saved, poll, notice](const std::atomic<bool>& cancelled) mutable {
            client.Warning = [notice](const std::string& text) { *notice = text; };
            if (cancelled || client.OpenSaved(file, saved, poll.get()))
                return;
            if (!cancelled)
                client.Add(file);
        });
        Complete = [this, file, poll, notice] {
            Navigate(Page::Projects);
            if (*poll)
                Editors.emplace_back(file, std::move(*poll));
            else
                ProjectChoice = file;
            Notify(*notice);
            Refresh();
        };
    }
#endif

    void PageModel::Open(const fs::path& file, const std::string& version)
    {
        if (Task.valid())
        {
            PendingActions.emplace_back([this, file, version] { Open(file, version); });
            return;
        }
        auto item =
            std::find_if(Projects.begin(), Projects.end(), [&](const ProjectInfo& p) { return p.File == file; });
        const bool add     = item == Projects.end() && version.empty();
        const bool missing = item != Projects.end() && item->Missing;
        RefreshPending |= add;
        auto notice = std::make_shared<std::string>();
        auto poll   = std::make_shared<EditorExit>();
        auto launch = [client = Client, file, version, notice, poll, preferred = PreferredId, add, missing]() mutable {
            client.Warning = [notice](const std::string& text) { *notice = text; };
            if (missing && !fs::is_regular_file(file))
                throw Error(Code::Invalid, "Project folder missing. Check " + file.parent_path().u8string());
            if (add)
                client.Add(file);
            client.Open(file, version, poll.get(), preferred);
        };
        Task     = std::async(std::launch::async, std::move(launch));
        Complete = [this, file, notice, poll] {
            Editors.emplace_back(file, std::move(*poll));
            Notify(*notice);
            Navigate(Page::Projects);
            Refresh();
        };
        Notify("Opening " + file.stem().u8string() + "...", Severity::Information);
    }

    std::string Bytes(uint64_t count)
    {
        const char* units[] = {"B", "KB", "MB", "GB", "TB", "PB", "EB"};
        double      amount  = double(count);
        int         unit    = 0;
        while (amount >= 1000)
        {
            amount /= 1000;
            ++unit;
        }
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), unit >= 3 ? "%.2f %s" : "%.0f %s", amount, units[unit]);
        return buffer;
    }

    std::string ComponentName(const std::string& name)
    {
        if (name == "engine")
            return "Engine";
        if (name == "symbols")
            return "Symbols";
        if (name == "samples")
            return "Samples";
        if (name == "SDK")
            return "C++ plugin SDK";
        if (name == "nativeaot")
            return "NativeAOT export";
        return name;
    }

    void PageModel::StoreJobs()
    {
        Json rows = Json::array();
        for (const auto& job : Jobs)
            if (!job.Done)
                rows.push_back(
                    {{"id", job.Id}, {"folder", job.Folder}, {"components", job.Components}, {"repair", job.Repair}});
        fs::create_directories(Home);
        Write(Home / "downloads.json", rows.dump());
    }

    void PageModel::Dismiss(size_t index)
    {
        if (Jobs.at(index).Running)
            return;
#ifdef _WIN32
        if (Active == index)
            SessionPaused = false;
#endif
        Jobs.erase(Jobs.begin() + index);
        if (Active > index)
            --Active;
        StoreJobs();
    }

    void PageModel::Pause()
    {
#ifdef _WIN32
        SessionPaused = false;
#endif
        Control = Action::Pause;
    }

    void PageModel::Run(size_t index)
    {
        if (Transfer.valid())
        {
            Notify("Wait for the current operation or pause the download.");
            return;
        }
        auto& job = Jobs.at(index);
        StoreJobs();
        Active = index;
#ifdef _WIN32
        SessionPaused = false;
#endif
        Control = Action::Continue;
        Latest  = job.Status;
        job.Failure.clear();
        Transfer    = std::async(std::launch::async, [this, job] {
            auto progress = [this](const Progress& info) {
                std::lock_guard<std::mutex> lock(Guard);
                Latest = info;
                return Control.load();
            };
            return job.Repair ? Client.Repair(job.Id, job.Components, progress) :
                                Client.Install(job.Id, fs::u8path(job.Folder), job.Components, progress);
        });
        job.Running = true;
    }

    void PageModel::RemoveVersion(const std::string& version)
    {
        if (Task.valid())
        {
            Notify("Please wait for the current operation to finish.");
            return;
        }
        Task = std::async(std::launch::async, [this, version] {
            auto preserved = Client.Remove(version);
            Complete       = [this, preserved] {
                if (!preserved.empty())
                    Notify("Kept your files in " + preserved.u8string(), Severity::Information);
                Refresh();
            };
        });
    }

    const Json* PageModel::Release() const
    {
        if (LocalRelease && Repair && LocalRelease->at("id") == Id)
            return &*LocalRelease;
        if (Catalog.contains("versions"))
            for (const auto& release : Catalog.at("versions"))
                if (release.at("id") == Id)
                    return &release;
        return nullptr;
    }

    void PageModel::Configure(std::string id, bool repair)
    {
        Navigate(Page::Setup);
        Repair     = repair;
        Id         = std::move(id);
        Components = {"engine"};
        if (repair)
        {
            try
            {
                if (auto release = Client.MaintenanceRelease(Id))
                {
                    LocalRelease = std::move(*release);
                    SelectVersion(Id);
                    return;
                }
            }
            catch (const std::exception& error)
            {
                LocalRelease.reset();
                Notify(error.what());
                return;
            }
        }
        LocalRelease.reset();
        if (Catalog.empty())
            CheckUpdates();
        else
            SelectVersion(Id);
    }

    void PageModel::SelectVersion(const std::string& id)
    {
        Id = id;
        if (Id.empty() && Catalog.contains("versions"))
            for (const auto& version : Catalog.at("versions"))
                if (!HasRelease(version.at("id").get<std::string>()))
                {
                    Id = version.at("id").get<std::string>();
                    break;
                }
        Components = {"engine"};
        if (Repair)
        {
            if (auto version = Find(Id))
            {
                FolderPath = DisplayPath(version->Folder.parent_path());
                Components.insert(version->Components.begin(), version->Components.end());
            }
        }
        else
        {
            auto leaf  = fs::u8path(Id);
            FolderPath = DisplayPath(fs::u8path(DefaultFolder) /
                                     (leaf == leaf.filename() && Id != ".." && Id != "." ? leaf : fs::path()));
        }
        Validate();
    }

    void PageModel::Validate()
    {
        Space = {};
        if (auto release = Release())
            Space =
                Client.Preview(*release, fs::u8path(FolderPath), Names(Components.begin(), Components.end()), Package);
        else
            Space.Problem = "This version is not available.";
    }

    void PageModel::NewProject(const Example& example)
    {
        Id = Current == Page::Ready && example.Engine.empty() ? CompletedId : example.Engine;
        Navigate(Page::New);
        if (Id.empty())
            for (const auto& v : Versions)
                if (v.Problem.empty())
                {
                    Id = v.Id;
                    break;
                }
        Parent = ProjectsFolder;
        Name   = Launcher::UniqueProjectName(fs::u8path(Parent), example.Name.empty() ? "My Project" : example.Name);
        LoadTemplates();
        if (!example.Folder.empty())
        {
            Templates.insert(Templates.begin(), example);
            Source = example.Folder;
        }
    }

    void PageModel::LoadTemplates()
    {
        Templates.clear();
        if (auto version = Find(Id))
            for (const auto& item : Launcher::ListTemplates(version->Folder / "Templates"))
                Templates.push_back({item.Name, Id, item.Directory});
        Source = Templates.empty() ? fs::path() : Templates.front().Folder;
    }

    void PageModel::Create()
    {
        if (Task.valid())
        {
            Notify("Please wait for the current operation to finish.");
            return;
        }
        if (Source.empty() || !Find(Id))
        {
            Notify("Select a template and engine version.");
            return;
        }
        Notify("Creating " + Name + "...", Severity::Information);
        Task = std::async(std::launch::async,
                          [this, client = Client, source = Source, parent = Parent, name = Name, id = Id]() mutable {
                              std::string warning;
                              client.Warning = [&warning](const std::string& message) { warning = message; };
                              auto file      = client.Create(source, fs::u8path(parent), name);
                              Complete       = [this, file, id, warning] {
                                  ListWarning    = warning;
                                  RefreshPending = true;
                                  Open(file, id);
                              };
                          });
    }
} // namespace Kans::Hub
