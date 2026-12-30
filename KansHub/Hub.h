#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <stdexcept>
#include <vector>
#include <nlohmann/json.hpp>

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
    };
    struct ProjectInfo
    {
        fs::path    File, Picture;
        std::string Name, Engine, Problem;
        int64_t     LastOpened = 0;
        bool        Missing    = false;
    };

    class Library
    {
    public:
        explicit Library(fs::path home = {}, std::string publicKey = {});
        std::vector<ProjectInfo> Projects() const;
        Json                     Templates(const fs::path& folder) const;
        void                     Add(const fs::path& file) const;
        void                     Forget(const fs::path& file) const;
        fs::path                 Create(const fs::path& source, const fs::path& parent, const std::string& name) const;
        fs::path                 Open(const fs::path& file, std::string id = {}) const;
        std::vector<Version>     Installed(bool verify = false) const;
        Version                  Locate(const fs::path& folder, std::string sourceId = {}) const;
        fs::path                 Remove(const std::string& id, const Callback& report = {}) const;
        std::string              Base() const;
        void                     SetBase(const std::string& url) const;
        Json                     Available(const Callback& report = {}) const;
        Version                  Install(const std::string& id,
                                         const fs::path&    destination,
                                         Names              components = {},
                                         const Callback&    report     = {}) const;
        Version Repair(const std::string& id, Names components = {}, const Callback& report = {}) const;

    private:
        fs::path    Home;
        std::string PublicKey;
    };
} // namespace Kans::Hub
