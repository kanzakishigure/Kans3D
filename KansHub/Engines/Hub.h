#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>
#include <nlohmann/json.hpp>
#include "Kans3D/Project/RecentProjects.h"

namespace Kans::Hub
{
    namespace fs = std::filesystem;
    using Json   = nlohmann::json;
    using Names  = std::vector<std::string>;

    enum class Code
    {
        Usage = 2,
        Invalid,
        Io,
        Busy,
        Paused,
        Cancelled,
        Network,
        Space
    };
    struct Error : std::runtime_error
    {
        Code Reason;
        Error(Code code, const std::string& message) : std::runtime_error(message), Reason(code) {}
    };

    enum class Action
    {
        Continue,
        Pause,
        Cancel
    };
    struct Progress
    {
        std::string Stage, File;
        uint64_t    Bytes = 0, Total = 0, BytesPerSecond = 0;
    };
    using Callback = std::function<Action(const Progress&)>;

    struct Version
    {
        std::string Id;
        fs::path    Folder;
        Names       Components;
        bool        Managed = false;
        std::string Problem;
        fs::path    PreservedFolder;
        // A second copy of a release has its own registry key.
        std::string        ReleaseId;
        const std::string& Release() const { return ReleaseId.empty() ? Id : ReleaseId; }
    };
    struct ProjectInfo
    {
        fs::path    File, Picture;
        std::string Name, Engine, Problem;
        int64_t     LastOpened = 0;
        bool        Missing    = false;
        bool        Pinned     = false;
    };

    struct Plan
    {
        uint64_t    Download = 0, Required = 0, Free = 0;
        std::string Problem;
        Code        Failure = Code::Io;
    };

    using ProjectHistory = std::map<fs::path, std::vector<std::pair<size_t, RecentProjectEntry>>>;
    using EditorExit     = std::function<std::optional<int>()>;

    struct BundleInstall
    {
        fs::path    CacheFolder;
        uint64_t    CacheBytes = 0;
        std::string PreviousToken, SetupHash, UninstallHash;
        fs::path    Setup, HubFolder;
        Json        HubPart, Release;
        std::string Version;
        bool        Desktop = false;
    };

    class Library
    {
    public:
        explicit Library(fs::path home = {}, std::string publicKey = {});
        std::vector<ProjectInfo> Projects() const;
        Json                     Templates(const fs::path& folder) const;
        void                     Add(const fs::path& file) const;
#ifdef _WIN32
        bool OpenSaved(const fs::path& file, const std::string& saved, EditorExit* poll = nullptr) const;
#endif
        void                     Restore(const ProjectInfo& item) const;
        ProjectHistory           Forget(const fs::path& file) const;
        ProjectHistory           Forget(const std::vector<fs::path>& files) const;
        void                     SetPins(const std::vector<ProjectInfo>& items, bool pinned) const;
        void                     Restore(const ProjectHistory& history) const;
        fs::path                 Create(const fs::path& source, const fs::path& parent, const std::string& name) const;
        fs::path                 Open(const fs::path&    file,
                                      std::string        id        = {},
                                      EditorExit*        poll      = nullptr,
                                      const std::string& preferred = {}) const;
        std::vector<Version>     Installed(bool verify = false) const;
        Version                  Locate(const fs::path& folder, std::string sourceId = {}) const;
        Version                  Discover(const fs::path& folder, std::string fallback = "Local") const;
        fs::path                 Remove(const std::string& id, const Callback& report = {}) const;
        std::string              Base() const;
        void                     SetBase(const std::string& url) const;
        Json                     Available(const Callback& report = {}) const;
        Json                     VerifiedCatalog(Json& signedList, const Callback& report = {}) const;
        Plan                     Preview(const Json&          release,
                                         const fs::path&      destination,
                                         const Names&         components,
                                         const BundleInstall* bundle = nullptr) const;
        Version                  Install(const std::string& id,
                                         const fs::path&    destination,
                                         Names              components = {},
                                         const Callback&    report     = {}) const;
        Version Repair(const std::string& id, Names components = {}, const Callback& report = {}) const;

        Version                                 InstallBundle(const BundleInstall& bundle,
                                                              const fs::path&      destination,
                                                              Names                components,
                                                              const Callback&      report = {}) const;
        fs::path                                RemoveHub(const Callback& report = {}) const;
        std::optional<Json>                     MaintenanceRelease(const std::string& id) const;
        std::function<void(const std::string&)> Warning;

    private:
        Version     Register(const fs::path& folder, std::string sourceId, bool discover) const;
        fs::path    Home;
        std::string PublicKey;
    };
} // namespace Kans::Hub
