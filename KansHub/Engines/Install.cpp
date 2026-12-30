#include <set>
#include "Kans3D/Core/FileSystem/PathResolution.h"
#include "Distribution.h"
#include "Internal.h"
#include "Paths.h"
#ifdef _WIN32
#include <windows.h>
#include <winternl.h>
#else
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#endif

namespace Kans::Hub
{
    namespace
    {
        void CheckPlatform(const Json& release)
        {
#ifdef _WIN32
            using Query = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
            auto query  = reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
            RTL_OSVERSIONINFOW info {};
            info.dwOSVersionInfoSize = sizeof(info);
            if (!query || query(&info) != 0)
                throw Error(Code::Io, "Cannot read the Windows build");
            auto build = release.at("minimumWindows").get<uint32_t>();
            if (info.dwBuildNumber < build)
                throw Error(Code::Invalid, "Requires Windows build " + std::to_string(build));
#else
            (void)release;
#endif
        }

        bool SameVolume(const fs::path& left, const fs::path& right)
        {
#ifdef _WIN32
            auto volume = [](const fs::path& path) {
                std::wstring name(32768, L'\0');
                if (!GetVolumePathNameW(path.c_str(), name.data(), DWORD(name.size())))
                    throw Error(Code::Io, "Cannot find the volume for " + path.u8string());
                DWORD serial = 0;
                if (!GetVolumeInformationW(name.c_str(), nullptr, 0, &serial, nullptr, nullptr, nullptr, 0))
                    throw Error(Code::Io, "Cannot read the volume for " + path.u8string());
                return serial;
            };
#else
            auto volume = [](const fs::path& path) {
                struct stat info {};
                if (stat(path.c_str(), &info) != 0)
                    throw Error(Code::Io, "Cannot find the volume for " + path.u8string());
                return info.st_dev;
            };
#endif
            return volume(left) == volume(right);
        }

        void CheckProgram(const fs::path& program)
        {
            if (!fs::exists(program))
                return;
#ifdef _WIN32
            auto handle = CreateFileW(program.c_str(),
                                      GENERIC_WRITE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr,
                                      OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL,
                                      nullptr);
            if (handle != INVALID_HANDLE_VALUE)
            {
                CloseHandle(handle);
                return;
            }
            auto code = GetLastError();
#else
            int handle = open(program.c_str(), O_WRONLY | O_CLOEXEC);
            if (handle >= 0)
            {
                close(handle);
                return;
            }
            auto code = errno;
#endif
            throw Error(Code::Busy,
                        "Close the program or check write access to " + program.u8string() + " (system error " +
                            std::to_string(code) + ")");
        }

        bool Owned(const Json& row)
        {
            if (!row.contains("token"))
                return false;
            const auto path   = fs::u8path(row.at("folder").get<std::string>());
            const auto token  = row.at("token").get<std::string>();
            const auto marker = path / ".kans-hub";
            return !token.empty() && path.filename() == fs::u8path("Kans-" + token) && !fs::is_symlink(path) &&
                   fs::is_regular_file(fs::symlink_status(marker)) && Absolute(fs::canonical(path)) == path &&
                   Read(marker) == token;
        }

        void CheckIdle(const Json& row)
        {
            if (!Owned(row))
                return;
            const auto path = fs::u8path(row.at("folder").get<std::string>());
            CheckProgram(Distribution::Editor(path));
            for (const auto& name : {"KansPlayer", "KansCLI", "KansHub"})
                CheckProgram(path / (std::string(name) + Distribution::Editor(path).extension().u8string()));
        }

        // Visit real entries rather than following paths supplied by the manifest.
        // Even a correctly marked installation can contain a user's project.
        fs::path Retire(const Json& row, const fs::path& root)
        {
            if (!fs::exists(root))
                return {};
            if (!Owned(row) || !row.contains("files"))
                return root;
            CheckIdle(row);
            const auto&           files = row.at("files");
            std::vector<fs::path> directories;
            for (fs::recursive_directory_iterator it(root), end; it != end; ++it)
            {
                const auto path = it->path();
                const auto name = path.lexically_relative(root).generic_u8string();
                if (name == ".kans-hub")
                    continue;
                if (it->is_symlink() || (it->is_directory() && Absolute(fs::canonical(path)) != path))
                {
                    it.disable_recursion_pending();
                    continue;
                }
                if (it->is_directory())
                {
                    directories.push_back(path);
                    continue;
                }
                if (!it->is_regular_file() || !files.contains(name))
                    continue;
                const auto& file = files.at(name);
                if (it->file_size() == file.at("size").get<uint64_t>() &&
                    HashFile(path) == file.at("sha256").get<std::string>())
                    fs::remove(path);
            }
            for (auto it = directories.rbegin(); it != directories.rend(); ++it)
                if (fs::is_empty(*it))
                    fs::remove(*it);
            fs::remove(root / ".kans-hub");
            if (!fs::is_empty(root))
                return root;
            fs::remove(root);
            return {};
        }

        void CleanStage(const fs::path& path)
        {
            for (const auto& entry : fs::directory_iterator(path))
                if (entry.path().filename() != ".kans-hub")
                    fs::remove_all(entry.path());
            fs::remove(path / ".kans-hub");
            fs::remove(path);
        }

        // The atomic hub.json replacement is the commit point. A restart can
        // tell which generation to keep even if killed immediately after rename.
        fs::path Recover(const fs::path& home)
        {
            auto journal = home / "install.json";
            if (!fs::exists(journal))
                return {};
            fs::path    preserved;
            const auto  data     = State(home);
            const auto  change   = Json::parse(Read(journal));
            const auto  id       = change.at("id").get<std::string>();
            const auto& versions = data.at("versions");
            auto        current  = versions.value(id, Json::object());
            for (const auto& row : change.at("generations"))
            {
                if (!row.contains("token") || row.at("token") == current.value("token", ""))
                    continue;
                auto path = fs::u8path(row.at("folder").get<std::string>());
                if (path.filename() != fs::u8path("Kans-" + row.at("token").get<std::string>()))
                    throw Error(Code::Invalid, "Invalid installation journal");
                auto stage = path;
                stage += ".stage";
                if (fs::exists(stage))
                {
                    if (fs::is_symlink(stage) || Absolute(fs::canonical(stage)) != stage ||
                        (!fs::is_empty(stage) && Read(stage / ".kans-hub") != row.at("token").get<std::string>()))
                        throw Error(Code::Invalid, "Unexpected staging folder " + stage.u8string());
                    CleanStage(stage);
                }
                preserved = Retire(row, path);
            }
            fs::remove(journal);
            return preserved;
        }

        void Journal(const fs::path& home, const std::string& id, const Json& old, const Json& next)
        {
            Write(home / "install.json", Json {{"id", id}, {"generations", Json::array({old, next})}}.dump());
        }

        void Charge(uint64_t& available, uint64_t amount, const fs::path& folder)
        {
            if (amount > available)
                throw Error(Code::Space, "Not enough space in " + folder.u8string());
            available -= amount;
        }

        const Json& Release(const Json& catalog, const std::string& id)
        {
            for (const auto& release : catalog.at("versions"))
                if (release.at("id") == id)
                    return release;
            throw Error(Code::Invalid, "Version is not available: " + id);
        }

        Json CheckSpace(const Json&     release,
                        const fs::path& parent,
                        const fs::path& cache,
                        const Names&    components,
                        Plan&           plan)
        {
            std::set<std::string> selected(components.begin(), components.end());
            selected.insert("engine");
            auto existing = [](fs::path folder) {
                while (!folder.empty() && !fs::exists(folder) && folder != folder.parent_path())
                    folder = folder.parent_path();
                if (!fs::is_directory(folder))
                    throw Error(Code::Io, "Choose an existing drive and a folder.");
                return folder;
            };
            auto disk = existing(parent), cacheDisk = existing(cache);
            plan.Free      = fs::space(disk).available;
            auto available = plan.Free, downloads = fs::space(cacheDisk).available;
            bool shared = SameVolume(disk, cacheDisk);
            Json parts  = Json::array();
            for (const auto& name : selected)
            {
                if (!release.at("components").contains(name))
                    throw Error(Code::Invalid, "Unknown component " + name);
                for (const auto& part : release.at("components").at(name))
                {
                    auto path     = cache / part.at("sha256").get<std::string>();
                    auto total    = part.at("size").get<uint64_t>();
                    auto have     = fs::exists(path) ? fs::file_size(path) : 0;
                    auto needed   = have <= total ? total - have : total;
                    auto unpacked = part.at("unpacked").get<uint64_t>();
                    Charge(shared ? available : downloads, needed, cache);
                    Charge(available, unpacked, parent);
                    plan.Download += needed;
                    plan.Required += unpacked + (shared ? needed : 0);
                    parts.push_back(part);
                }
            }
            return parts;
        }

        Version Deploy(const Library&     library,
                       const fs::path&    home,
                       const std::string& id,
                       const fs::path&    destination,
                       Names              components,
                       const Callback&    report,
                       bool               repair)
        {
            auto lock = Lock(home / "hub.lock");
            Recover(home);
            auto     state    = State(home);
            auto&    versions = state.at("versions");
            auto     old      = versions.value(id, Json::object());
            fs::path parent;
            if (repair)
            {
                if (!old.contains("token"))
                    throw Error(Code::Invalid, "Repair requires a Hub installation of " + id);
                auto folder = fs::u8path(old.at("folder").get<std::string>());
                CheckIdle(old);
                parent = folder.parent_path();
                if (components.empty())
                    components = old.at("components").get<Names>();
            }
            else
            {
                if (versions.contains(id) || destination.empty())
                    throw Error(Code::Invalid, "Choose a new version and a destination");
                parent        = Absolute(destination);
                auto resolved = Absolute(fs::weakly_canonical(parent));
                for (const auto& [installed, record] : versions.items())
                    if (record.contains("token") &&
                        !RelativePathWithin(resolved, fs::u8path(record.at("folder").get<std::string>())).empty())
                        throw Error(Code::Invalid, "Choose a folder outside the installation of " + installed);
            }
            auto        catalog = library.Available(report);
            const auto& release = Release(catalog, id);
            CheckPlatform(release);
            const auto            base = library.Base();
            std::set<std::string> selected(components.begin(), components.end());
            selected.insert("engine");
            fs::create_directories(parent);
            parent     = Absolute(fs::canonical(parent));
            auto cache = home / "Downloads";
            fs::create_directories(cache);
            Notify(report, {"space", parent.u8string()});
            Plan plan;
            auto parts  = CheckSpace(release, parent, cache, components, plan);
            auto token  = SourceAssetID::Generate().ToString();
            auto folder = Absolute(parent / ("Kans-" + token));
            auto stage  = folder;
            stage += ".stage";
            Json next = {
                {"folder", folder.u8string()}, {"token", token}, {"components", selected}, {"files", Json::object()}};
            auto purge = [&] {
                for (const auto& part : parts)
                    fs::remove(cache / part.at("sha256").get<std::string>());
            };
            try
            {
                uint64_t downloadTotal = 0, unpackTotal = 0;
                for (const auto& part : parts)
                {
                    downloadTotal += part.at("size").get<uint64_t>();
                    unpackTotal += part.at("unpacked").get<uint64_t>();
                }
                uint64_t downloaded = 0;
                for (const auto& part : parts)
                {
                    Download(part,
                             Address(base, part.at("url").get<std::string>()),
                             cache / part.at("sha256").get<std::string>(),
                             [&](Progress progress) {
                                 progress.Bytes += downloaded;
                                 progress.Total = downloadTotal;
                                 return report ? report(progress) : Action::Continue;
                             });
                    downloaded += part.at("size").get<uint64_t>();
                }
                if (fs::exists(folder) || fs::exists(stage))
                    throw Error(Code::Io, "Installation folder is occupied: " + folder.u8string());
                Journal(home, id, old, next);
                if (!fs::create_directory(stage))
                    throw Error(Code::Io, "Cannot stage in " + stage.u8string());
                Write(stage / ".kans-hub", token, false);
                Notify(report, {"stage", stage.u8string()});
                uint64_t extracted = 0, entryStart = 0;
                for (const auto& part : parts)
                    Extract(cache / part.at("sha256").get<std::string>(),
                            stage,
                            part.at("unpacked").get<uint64_t>(),
                            next["files"],
                            [&](Progress progress) {
                                if (!progress.Bytes)
                                    entryStart = extracted;
                                extracted      = entryStart + progress.Bytes;
                                progress.Bytes = extracted;
                                progress.Total = unpackTotal;
                                return report ? report(progress) : Action::Continue;
                            });
                Distribution::ValidateEditor(stage);
                if (Distribution::VersionFile(stage) != id)
                    throw Error(Code::Invalid, "Missing editor or incorrect version for " + id);
                // Record the complete manifest before the folder becomes visible.
                Journal(home, id, old, next);
                Notify(report, {"publish", folder.u8string()});
                fs::rename(stage, folder);
                Notify(report, {"commit", folder.u8string()});
                auto launching = Lock(home / "launch.lock");
                CheckIdle(old);
                versions[id] = next;
                Save(home, state);
            }
            catch (const Error& error)
            {
                Recover(home);
                if (error.Reason == Code::Cancelled)
                    purge();
                throw;
            }
            catch (...)
            {
                Recover(home);
                throw;
            }
            auto result            = Inspect(id, next, false);
            result.PreservedFolder = Recover(home);
            purge();
            return result;
        }
    } // namespace

    Plan Library::Preview(const Json& release, const fs::path& destination, const Names& components) const
    {
        Plan plan;
        try
        {
            if (!destination.is_absolute())
                throw Error(Code::Invalid, "Choose a full folder path.");
            CheckPlatform(release);
            auto parent = Absolute(destination);
            CheckSpace(release, parent, Home / "Downloads", components, plan);
            // Test real create permission without leaving a project or installation behind.
            for (auto folder : {parent, Home / "Downloads"})
            {
                while (!fs::exists(folder) && folder != folder.parent_path())
                    folder = folder.parent_path();
                if (!fs::is_directory(folder))
                    throw Error(Code::Io, "Cannot write to " + folder.u8string());
                auto probe = folder / (".kans-write-" + SourceAssetID::Generate().ToString());
                if (!fs::create_directory(probe))
                    throw Error(Code::Io, "Cannot write to " + folder.u8string());
                fs::remove(probe);
            }
        }
        catch (const std::exception& error)
        {
            plan.Problem = error.what();
        }
        return plan;
    }

    Version
    Library::Install(const std::string& id, const fs::path& destination, Names components, const Callback& report) const
    {
        return Deploy(*this, Home, id, destination, std::move(components), report, false);
    }

    Version Library::Repair(const std::string& id, Names components, const Callback& report) const
    {
        return Deploy(*this, Home, id, {}, std::move(components), report, true);
    }

    fs::path Library::Remove(const std::string& id, const Callback& report) const
    {
        auto lock = Lock(Home / "hub.lock");
        Recover(Home);
        auto  state    = State(Home);
        auto& versions = state.at("versions");
        if (!versions.contains(id))
            throw Error(Code::Invalid, "Version is not installed: " + id);
        auto row = versions.at(id);
        Notify(report, {"remove", id});
        auto launching = Lock(Home / "launch.lock");
        CheckIdle(row);
        Journal(Home, id, row, Json::object());
        versions.erase(id);
        Save(Home, state);
        return Recover(Home);
    }
} // namespace Kans::Hub
