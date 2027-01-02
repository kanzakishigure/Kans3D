#pragma once
#include <atomic>
#include <deque>
#include <future>
#include <mutex>
#include <optional>
#include <set>
#include "Engines/Hub.h"

namespace Kans::Hub
{
    enum class Page
    {
        Projects,
        Engines,
        Samples,
        Updates,
        Downloads,
        Settings,
        Setup,
        Installing,
        Ready,
        New
    };
    enum class Severity
    {
        Information,
        Warning
    };
    struct Job
    {
        std::string Id, Folder;
        Names       Components;
        bool        Repair = false;
        Progress    Status;
        std::string Failure;
        bool        Running = false, Done = false;
        bool        Finishing() const { return Status.Stage == "publish" || Status.Stage == "commit"; }
        float       Ratio() const;
    };
    struct Example
    {
        std::string Name, Engine;
        fs::path    Folder;
    };
    class PageModel
    {
    public:
        explicit PageModel(fs::path home = {}, std::string publicKey = {});
        ~PageModel();
        const BundleInstall*            Package = nullptr;
        std::string                     ComponentsVersion;
        void                            ReadyForProject(const std::string& version);
        void                            Start(const fs::path& adjacent = {});
        void                            Refresh(bool verify = false);
        void                            CheckUpdates();
        bool                            Poll();
        bool                            Busy() const;
        bool                            Transferring() const { return Transfer.valid(); }
        bool                            WatchingEditors() const { return !Editors.empty(); }
        bool                            Working() const { return Task.valid(); }
        void                            Navigate(Page page);
        void                            SavePreferences(bool saveView = true);
        void                            SaveSettings();
        void                            Notify(std::string text, Severity level = Severity::Warning);
        void                            LocateEngine(const fs::path& path);
        void                            SelectProject(const fs::path& selection);
        void                            ConfirmProject(bool create);
        void                            Run(size_t index);
        void                            Pause();
        void                            Dismiss(size_t index);
        void                            RemoveVersion(const std::string& version);
        bool                            LoadingCatalog() const { return Fetching.valid(); }
        void                            Configure(std::string id = {}, bool repair = false);
        void                            SelectVersion(const std::string& id);
        const Json*                     Release() const;
        void                            Validate();
        void                            Create();
        void                            NewProject(const Example& example = {});
        void                            LoadTemplates();
        void                            Open(const fs::path& file, const std::string& version = {});
        fs::path                        ProjectChoice;
#ifdef _WIN32
        bool                            ChoosingEngine = false;
        bool                            CanActivate() const;
        void                            OpenFromExplorer(const fs::path& file);
        void                            RecordTrayHint();
        void                            PauseForSessionEnd();
        void                            CancelSessionEnd();
#endif
        void                            Select(const fs::path& file, bool toggle, bool range);
        void                            ClearSelection();
        std::vector<ProjectInfo>        Selection() const;
        bool                            AllPinned() const;
        void                            PinProjects(std::vector<ProjectInfo> items);
        void                            ForgetProjects(std::vector<ProjectInfo> items);
        size_t                          RemovedCount = 0;
        void                            Pin(const ProjectInfo& item);
        void                            Forget(const ProjectInfo& item);
        void                            Undo();
        std::vector<const ProjectInfo*> Group(bool pinned) const;
        bool                            HasRelease(const std::string& release) const;
        const Version*                  Find(const std::string& id) const;
        static int                      Columns(float width, bool pinned);
        struct Settings
        {
            std::string Engines, Projects, Url;
        } Draft;
        fs::path                   PendingFolder;
        uint64_t                   Revision = 0;
        Library                    Client;
        Page                       Current = Page::Projects;
        std::string                Message, ListWarning, Offline, Search, BaseUrl, DefaultFolder, ProjectsFolder;
        Severity                   MessageLevel = Severity::Warning;
        bool                       List = false, ByName = false, ResetScroll = false;
#ifdef _WIN32
        bool                       KeepRunning = true, TrayHintShown = false;
#endif
        std::vector<ProjectInfo>   Projects;
        std::set<fs::path>         SelectedFiles;
        fs::path                   Anchor;
        std::vector<Version>       Versions;
        std::vector<Example>       Samples, Templates;
        std::optional<ProjectInfo> Removed, Menu;
        std::vector<Job>           Jobs;
        Json                       Catalog;
        std::optional<Json>        LocalRelease;
        fs::path                   HubSetup, HubUninstall;
        std::string                Id, FolderPath, Name, Parent, RemoveId;
        std::string                FreeSpace;
        fs::path                   Source;
        std::set<std::string>      Components;
        Plan                       Space;
        bool                       Repair = false, FirstStart = false;
        size_t                     Active = 0;

    private:
        std::vector<std::pair<fs::path, EditorExit>> Editors;
        fs::path                                     Home, Adjacent;
        ProjectHistory                               RemovedHistory;
        std::deque<std::function<void()>>            PendingActions;
        void RunAndRefresh(std::function<void()> work, std::function<void()> finish);
        void ResolveProject(const fs::path& selection, bool create);
        std::string                                  PreferredId, CompletedId;
        std::future<void>                            Task;
        std::future<Version>                         Transfer;
        std::atomic<bool>                            Closing {false};
        bool                                         Starting = false, RefreshPending = false, VerifyPending = false;
        bool                                         SetupPending = false;
        std::function<void()>                        Complete;
        std::future<Json>                            Fetching;
        std::atomic<Action>                          Control {Action::Continue};
#ifdef _WIN32
        struct ForwardedProject
        {
            fs::path                 File;
            std::future<std::string> Version;
        };
        std::vector<ForwardedProject>      Forwarded;
        void                               OpenForwarded(const fs::path& file, const std::string& saved);
        bool                               SessionPaused = false;
        std::shared_ptr<std::atomic<bool>> CancelLookup;
        void                               RunLookup(std::function<void(const std::atomic<bool>&)> work);
#endif
        std::mutex                                   Guard;
        Progress                                     Latest;
        void                                         FinishTransfer();
        void                                         StoreJobs();
    };
    inline std::string DisplayPath(fs::path path) { return path.make_preferred().u8string(); }

    std::string Bytes(uint64_t count);
    std::string ComponentName(const std::string& name);
} // namespace Kans::Hub
