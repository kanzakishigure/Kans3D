#include <fstream>
#include <set>
#ifdef _WIN32
#include "Setup/Registration.h"
#endif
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
    void CacheArchive(const fs::path& source, const fs::path& output, const Json& manifest, const Callback& report)
    {
        const auto count  = manifest.value("parts", uint64_t {1});
        const auto bytes  = manifest.at("size").get<uint64_t>();
        const auto digest = manifest.at("sha256").get<std::string>();
        if (!count || count > bytes || !IsContentDigest(digest))
            throw Error(Code::Invalid, "Invalid ZIP part list.");
        if (fs::space(output.parent_path()).available < bytes)
            throw Error(Code::Space, "Not enough space for " + output.u8string());
        auto temp = Absolute(fs::path(output).concat("." + SourceAssetID::Generate().ToString()));
        try
        {
            std::ofstream result(temp, std::ios::binary);
            result.exceptions(std::ios::failbit | std::ios::badbit);
            std::vector<char> buffer(256 * 1024);
            uint64_t          done = 0;
            for (uint64_t i = 1; i <= count; ++i)
            {
                auto file   = source;
                auto suffix = std::to_string(i);
                if (manifest.contains("parts"))
                    file += "." + std::string(suffix.size() < 3 ? 3 - suffix.size() : 0, '0') + suffix;
                std::ifstream input(Absolute(file), std::ios::binary);
                if (!input)
                    throw Error(Code::Io, "Missing ZIP part " + file.u8string());
                while (input)
                {
                    input.read(buffer.data(), buffer.size());
                    auto length = input.gcount();
                    if (input.bad())
                        throw Error(Code::Io, "Cannot read " + file.u8string());
                    if (uint64_t(length) > bytes - done)
                        throw Error(Code::Invalid, "Oversized ZIP part " + file.u8string());
                    result.write(buffer.data(), length);
                    done += length;
                    Notify(report, {"join", file.u8string(), done, bytes});
                }
            }
            result.close();
            if (done != bytes || HashFile(temp, report) != digest)
                throw Error(Code::Invalid, "A ZIP part is damaged.");
            fs::rename(temp, output);
        }
        catch (...)
        {
            fs::remove(temp);
            throw;
        }
    }

    std::string VersionBase(const std::string& base, const std::string& id)
    {
        // Relative assets on GitHub belong to the signed version, even when latest changes.
        const std::string latest = "/releases/latest/download";
        if (base.size() >= latest.size() && base.compare(base.size() - latest.size(), latest.size(), latest) == 0)
            return base.substr(0, base.size() - latest.size()) + "/releases/download/v" + id;
        return base;
    }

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
            std::set<std::string> installedDirectories;
            for (const auto& [file, metadata] : files.items())
                for (auto pos = file.find('/'); pos != std::string::npos; pos = file.find('/', pos + 1))
                    installedDirectories.insert(file.substr(0, pos));
            const auto tree = Absolute(root, true);
            for (fs::recursive_directory_iterator it(tree), end; it != end; ++it)
            {
                const auto path = it->path();
                const auto name = path.lexically_relative(tree).generic_u8string();
                if (name == ".kans-hub")
                    continue;
                if (it->is_symlink() || (it->is_directory() && Absolute(fs::canonical(path), true) != path))
                {
                    it.disable_recursion_pending();
                    continue;
                }
                if (it->is_directory())
                {
                    if (installedDirectories.count(name))
                        directories.push_back(path);
                    else
                        it.disable_recursion_pending();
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
            for (const auto& entry : fs::directory_iterator(Absolute(path, true)))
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
            auto        current =
                change.value("hub", false) ? data.value("hub", Json::object()) : versions.value(id, Json::object());
#ifdef _WIN32
            // If Windows was updated but hub.json was not committed, put the previous
            // entries back before retiring any generation. Replaying this is safe.
            if (change.value("registering", false))
            {
                const auto& rows = change.at("generations");
                if (current.value("token", "") == rows.at(0).value("token", ""))
                {
                    Setup::Register(id, rows.at(1), rows.at(0), true);
                    if (rows.size() == 4)
                        Setup::Register("", rows.at(3), rows.at(2), true);
                }
            }
#endif
            for (const auto& row : change.at("generations"))
            {
                const auto& live = row.contains("hubVersion") ? data.value("hub", Json::object()) : current;
                if (!row.contains("token") || row.at("token") == live.value("token", ""))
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
                auto remaining = Retire(row, path);
#ifdef _WIN32
                Setup::ClearUnusedPackage(row, data);
#endif
                if (!remaining.empty())
                    preserved = remaining;
            }
            fs::remove(journal);
            return preserved;
        }

        void Journal(const fs::path&    home,
                     const std::string& id,
                     const Json&        old,
                     const Json&        next,
                     const Json&        oldHub = {},
                     const Json&        hub    = {})
        {
            Write(
                home / "install.json",
                Json {{"id", id},
                      {"hub", id.empty()},
                      {"generations", hub.is_null() ? Json::array({old, next}) : Json::array({old, next, oldHub, hub})}}
                    .dump());
        }

        void Commit(const fs::path&    home,
                    const Json&        state,
                    const std::string& id,
                    const Json&        old,
                    const Json&        next,
                    const Json&        oldHub = {},
                    const Json&        hub    = {})
        {
#ifdef _WIN32
            if (old.contains("setup") || next.contains("setup"))
            {
                auto journal          = home / "install.json";
                auto change           = Json::parse(Read(journal));
                change["registering"] = true;
                Write(journal, change.dump());
                Setup::Register(id, old, next);
                if (!hub.is_null())
                    Setup::Register("", oldHub, hub);
            }
#endif
            Save(home, state);
        }

        void CopyPart(const fs::path& setup,
                      const Json&     release,
                      const Json&     part,
                      const fs::path& target,
                      const Callback& report)
        {
            auto file = setup.parent_path() / "Payload.bin";
            if (part.contains("file"))
            {
                auto name = fs::u8path(part.at("file").get<std::string>());
                if (name != name.filename() || name == ".." || name == ".")
                    throw Error(Code::Invalid, "Invalid package part name.");
                file = Absolute(setup.parent_path() / name);
                if (release.contains("media"))
                {
                    auto lock = Lock(setup.parent_path() / "package.lock", true);
                    if (!fs::exists(file) || HashFile(file, report) != part.at("sha256").get<std::string>())
                    {
                        auto source = fs::u8path(release.at("media").get<std::string>()) / name;
                        CacheArchive(source, file, part, report);
                    }
                }
                if (!fs::exists(file))
                    throw Error(Code::Io, "Run the original offline setup with " + name.u8string() + " beside it.");
            }
            std::ifstream input(file, std::ios::binary);
            auto          size   = part.at("size").get<uint64_t>();
            auto          offset = part.value("offset", uint64_t {0});
            if (!input || !input.seekg(offset))
                throw Error(Code::Io, "Cannot read " + file.u8string());
            ContentHasher     hash;
            std::ofstream     output(target, std::ios::binary);
            std::vector<char> buffer(256 * 1024);
            for (uint64_t done = 0; done < size;)
            {
                auto count = size - done < buffer.size() ? size - done : buffer.size();
                if (!input.read(buffer.data(), count))
                    throw Error(Code::Invalid, "Incomplete package " + file.u8string());
                if (!output.write(buffer.data(), count))
                    throw Error(Code::Io, "Cannot write " + target.u8string());
                hash.Update(buffer.data(), count);
                done += count;
                Notify(report, {"verify", file.u8string(), done, size});
            }
            output.close();
            if (!output)
                throw Error(Code::Io, "Cannot finish " + target.u8string());
            if (hash.Finish() != part.at("sha256").get<std::string>())
                throw Error(Code::Invalid, "Damaged package " + file.u8string());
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

        Json CheckSpace(const Json&          release,
                        const fs::path&      parent,
                        const fs::path&      cache,
                        const Names&         components,
                        Plan&                plan,
                        const BundleInstall* bundle)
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
            // Physical volumes may be shared by the target, staging cache, Hub and repair media.
            auto disk = existing(parent);
            plan.Free = fs::space(disk).available;
            std::vector<std::pair<fs::path, uint64_t>> disks {{disk, plan.Free}};
            auto                                       reserve = [&](const fs::path& folder, uint64_t bytes) {
                auto path = existing(Absolute(folder));
                for (auto& [volume, available] : disks)
                    if (SameVolume(volume, path))
                    {
                        Charge(available, bytes, folder);
                        if (volume == disk)
                            plan.Required += bytes;
                        return;
                    }
                auto available = fs::space(path).available;
                Charge(available, bytes, folder);
                disks.emplace_back(path, available);
            };
            if (bundle && bundle->CacheBytes)
                reserve(bundle->CacheFolder, bundle->CacheBytes);
            Json parts = Json::array();
            for (const auto& name : selected)
            {
                if (!release.at("components").contains(name))
                    throw Error(Code::Invalid, "Unknown component " + name);
                for (const auto& part : release.at("components").at(name))
                {
                    const auto digest = part.at("sha256").get<std::string>();
                    if (!IsContentDigest(digest))
                        throw Error(Code::Invalid, "Invalid component hash.");
                    auto path     = cache / digest;
                    auto total    = part.at("size").get<uint64_t>();
                    auto have     = fs::exists(path) ? fs::file_size(path) : 0;
                    auto needed   = have <= total ? total - have : total;
                    auto unpacked = part.at("unpacked").get<uint64_t>();
                    if (bundle && bundle->CacheBytes && part.contains("file"))
                        reserve(bundle->CacheFolder, total);
                    reserve(cache, needed);
                    reserve(parent, unpacked);
                    plan.Download += needed;
                    parts.push_back(part);
                }
            }
            if (bundle && !bundle->HubPart.empty() && !bundle->Release.at("id").get<std::string>().empty())
            {
                reserve(cache, bundle->HubPart.at("size").get<uint64_t>());
                reserve(bundle->HubFolder.empty() ? parent : bundle->HubFolder,
                        bundle->HubPart.at("unpacked").get<uint64_t>());
                parts.push_back(bundle->HubPart);
            }
            return parts;
        }

        Version Deploy(const Library&       library,
                       const fs::path&      home,
                       const std::string&   id,
                       const fs::path&      destination,
                       Names                components,
                       const Callback&      report,
                       bool                 repair,
                       const BundleInstall* bundle = nullptr)
        {
            auto lock = Lock(home / "hub.lock");
            Recover(home);
            auto       state    = State(home);
            auto&      versions = state.at("versions");
            const bool hubOnly  = bundle && id.empty();
            const bool together = bundle && !hubOnly && !bundle->HubPart.empty();
            auto       oldHub   = state.value("hub", Json::object());
            auto       old      = hubOnly ? oldHub : versions.value(id, Json::object());
            if (bundle)
            {
                if ((together || hubOnly) && oldHub.value("token", "") != bundle->PreviousToken)
                    throw Error(Code::Busy, "Kans Hub changed. Reopen setup to review the installed version.");
                repair = old.contains("token");
            }
            if (together)
            {
                CheckIdle(oldHub);
                auto resolved = Absolute(fs::weakly_canonical(Absolute(bundle->HubFolder)));
                for (const auto& [installed, record] : versions.items())
                    if (record.contains("token") &&
                        !RelativePathWithin(resolved, fs::u8path(record.at("folder").get<std::string>())).empty())
                        throw Error(Code::Invalid, "Choose a Hub folder outside the installation of " + installed);
            }
            fs::path parent;
            if (repair)
            {
                if (!old.contains("token"))
                    throw Error(Code::Invalid, "Repair requires a Hub installation of " + id);
                auto folder = fs::u8path(old.at("folder").get<std::string>());
                CheckIdle(old);
                parent = folder.parent_path();
                if (bundle && parent != destination && !fs::equivalent(parent, destination))
                    throw Error(Code::Busy, "The installation folder changed. Reopen setup.");
                if (components.empty())
                    components = old.at("components").get<Names>();
            }
            else
            {
                if ((!hubOnly && versions.contains(id)) || destination.empty())
                    throw Error(Code::Invalid, "Choose a new version and a destination");
                parent        = Absolute(destination);
                auto resolved = Absolute(fs::weakly_canonical(parent));
                if (oldHub.contains("token") &&
                    !RelativePathWithin(resolved, fs::u8path(oldHub.at("folder").get<std::string>())).empty())
                    throw Error(Code::Invalid, "Choose a folder outside the Hub installation.");
                for (const auto& [installed, record] : versions.items())
                    if (record.contains("token") &&
                        !RelativePathWithin(resolved, fs::u8path(record.at("folder").get<std::string>())).empty())
                        throw Error(Code::Invalid, "Choose a folder outside the installation of " + installed);
            }
            Json        offline    = bundle ? bundle->Release : old.value("offline", Json());
            const bool  local      = !offline.is_null();
            auto        signedList = old.value("catalog", Json());
            auto        catalog    = local ? Json() : library.VerifiedCatalog(signedList, report);
            const auto& release    = local ? offline : Release(catalog, id);
            CheckPlatform(release);
            const auto base = local ? library.Base() : VersionBase(library.Base(), id);
            std::set<std::string> selected(components.begin(), components.end());
            selected.insert("engine");
            fs::create_directories(parent);
            parent     = Absolute(fs::canonical(parent));
            auto cache = home / "Downloads";
            fs::create_directories(cache);
            Notify(report, {"space", parent.u8string()});
            Plan plan;
            auto parts  = CheckSpace(release, parent, cache, components, plan, bundle);
            auto token  = SourceAssetID::Generate().ToString();
            auto folder = Absolute(parent / ("Kans-" + token));
            auto stage  = folder;
            stage += ".stage";
            Json next = {
                {"folder", folder.u8string()}, {"token", token}, {"components", selected}, {"files", Json::object()}};
            Json     hub;
            fs::path hubPath, hubStage;
            if (bundle)
                next["setup"] = bundle->Setup.u8string();
            else if (old.contains("setup"))
                next["setup"] = old.at("setup");
            else if (oldHub.contains("setup"))
                next["setup"] = oldHub.at("setup");
            if (next.contains("setup"))
                next["setupHash"] = bundle && !bundle->SetupHash.empty() ?
                                        bundle->SetupHash :
                                        (old.contains("setup") ? old : oldHub).value("setupHash", "");
            const auto uninstall = bundle && !bundle->UninstallHash.empty() ?
                                       bundle->UninstallHash :
                                       (old.contains("setup") ? old : oldHub).value("uninstallHash", "");
            if (!uninstall.empty())
                next["uninstallHash"] = uninstall;
            if (!local)
                next["catalog"] = std::move(signedList);
            if (local && !hubOnly)
                next["offline"] = offline;
            if (hubOnly || together)
            {
                auto& record = hubOnly ? next : hub;
                if (together)
                {
                    auto hubToken = SourceAssetID::Generate().ToString();
                    fs::create_directories(Absolute(bundle->HubFolder));
                    hubPath  = Absolute(fs::canonical(Absolute(bundle->HubFolder)) / ("Kans-" + hubToken));
                    hubStage = hubPath;
                    hubStage += ".stage";
                    record = {{"token", hubToken}, {"folder", hubPath.u8string()}, {"files", Json::object()}};
                }
                if (together)
                    for (const auto& group : offline.at("components"))
                        for (const auto& part : group)
                            if (part.contains("file"))
                                record["external"].push_back(part);
                if (hubOnly && oldHub.contains("external") && oldHub.value("setup", "") == bundle->Setup.u8string())
                    record["external"] = oldHub.at("external");
                record["setup"]      = bundle->Setup.u8string();
                record["setupHash"]  = bundle->SetupHash;
                if (!uninstall.empty())
                    record["uninstallHash"] = uninstall;
                record["hubVersion"] = bundle->Version;
                record["desktop"]    = bundle->Desktop;
            }
            auto journal = [&] { Journal(home, id, old, next, together ? oldHub : Json(), hub); };
            auto purge   = [&] {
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
                    auto progressForPart = [&](Progress progress) {
                        progress.Bytes += downloaded;
                        progress.Total = downloadTotal;
                        return report ? report(progress) : Action::Continue;
                    };
                    if (local)
                        CopyPart(fs::u8path(next.at("setup").get<std::string>()),
                                 release,
                                 part,
                                 cache / part.at("sha256").get<std::string>(),
                                 progressForPart);
                    else
                        Download(part,
                                 Address(base, part.at("url").get<std::string>()),
                                 cache / part.at("sha256").get<std::string>(),
                                 progressForPart);
                    downloaded += part.at("size").get<uint64_t>();
                }
                if (fs::exists(folder) || fs::exists(stage))
                    throw Error(Code::Io, "Installation folder is occupied: " + folder.u8string());
                journal();
                if (!fs::create_directory(stage))
                    throw Error(Code::Io, "Cannot stage in " + stage.u8string());
                Write(stage / ".kans-hub", token, false);
                if (together)
                {
                    if (!fs::create_directory(hubStage))
                        throw Error(Code::Io, "Cannot create " + hubStage.u8string());
                    Write(hubStage / ".kans-hub", hub.at("token").get<std::string>(), false);
                }
                Notify(report, {"stage", stage.u8string()});
                uint64_t extracted = 0, entryStart = 0;
                for (const auto& part : parts)
                {
                    const bool forHub = together && &part == &parts.back();
                    Extract(cache / part.at("sha256").get<std::string>(),
                            forHub ? hubStage : stage,
                            part.at("unpacked").get<uint64_t>(),
                            (forHub ? hub : next)["files"],
                            [&](Progress progress) {
                                if (!progress.Bytes)
                                    entryStart = extracted;
                                extracted      = entryStart + progress.Bytes;
                                progress.Bytes = extracted;
                                progress.Total = unpackTotal;
                                return report ? report(progress) : Action::Continue;
                            });
                }
                if ((together || hubOnly) && !fs::is_regular_file((together ? hubStage : stage) / "KansHub.exe"))
                    throw Error(Code::Invalid, "Missing Kans Hub program.");
                if (!hubOnly)
                    Distribution::ValidateEditor(stage);
                if (!hubOnly && Distribution::VersionFile(stage) != id)
                    throw Error(Code::Invalid, "Missing editor or incorrect version for " + id);
                // Record the complete manifest before the folder becomes visible.
                journal();
                Notify(report, {"publish", folder.u8string()});
                fs::rename(stage, folder);
                if (together)
                    fs::rename(hubStage, hubPath);
                Notify(report, {"commit", folder.u8string()});
                auto launching = Lock(home / "launch.lock");
                CheckIdle(old);
                if (together)
                {
                    CheckIdle(oldHub);
                    state["hub"] = hub;
                }
                if (hubOnly)
                    state["hub"] = next;
                else
                    versions[id] = next;
                Commit(home, state, id, old, next, together ? oldHub : Json(), hub);
            }
            catch (const Error& error)
            {
                Recover(home);
                if (local || error.Reason == Code::Cancelled)
                    purge();
                throw;
            }
            catch (...)
            {
                Recover(home);
                if (local)
                    purge();
                throw;
            }
            Version result;
            if (hubOnly)
                result.Folder = folder;
            else
                result = Inspect(id, next, false);
            result.PreservedFolder = Recover(home);
            purge();
            return result;
        }
    } // namespace

    Plan Library::Preview(const Json&          release,
                          const fs::path&      destination,
                          const Names&         components,
                          const BundleInstall* bundle) const
    {
        Plan plan;
        try
        {
            if (!destination.is_absolute())
                throw Error(Code::Invalid, "Choose a full folder path.");
            CheckPlatform(release);
            auto parent = Absolute(destination);
            CheckSpace(release, parent, Home / "Downloads", components, plan, bundle);
            // Test real create permission without leaving a project or installation behind.
            for (auto folder : {parent, Home / "Downloads"})
            {
                while (!fs::exists(folder) && folder != folder.parent_path())
                    folder = folder.parent_path();
                if (!fs::is_directory(folder))
                    throw Error(Code::Io, "Cannot write to " + folder.u8string());
                auto probe = Absolute(folder / (".kans-write-" + SourceAssetID::Generate().ToString()));
                if (!fs::create_directory(probe))
                    throw Error(Code::Io, "Cannot write to " + folder.u8string());
                fs::remove(probe);
            }
        }
        catch (const std::exception& error)
        {
            if (auto failure = dynamic_cast<const Error*>(&error))
                plan.Failure = failure->Reason;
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

    Version Library::InstallBundle(const BundleInstall& bundle,
                                   const fs::path&      destination,
                                   Names                components,
                                   const Callback&      report) const
    {
        auto id = bundle.Release.at("id").get<std::string>();
        return Deploy(*this, Home, id, destination, std::move(components), report, false, &bundle);
    }

    std::optional<Json> Library::MaintenanceRelease(const std::string& id) const
    {
        auto row = State(Home).at("versions").value(id, Json::object());
        if (row.contains("offline"))
            return row.at("offline");
        if (row.contains("catalog"))
            return Release(VerifiedCatalog(row.at("catalog")), id);
        return {};
    }

    fs::path Library::RemoveHub(const Callback& report) const
    {
        auto lock = Lock(Home / "hub.lock");
        Recover(Home);
        auto state = State(Home);
        if (!state.contains("hub"))
            throw Error(Code::Invalid, "Kans Hub is not installed.");
        auto row = state.at("hub");
        Notify(report, {"remove", "Kans Hub"});
        CheckIdle(row);
        Journal(Home, "", row, Json::object());
        state.erase("hub");
        try
        {
            Commit(Home, state, "", row, Json::object());
        }
        catch (...)
        {
            Recover(Home);
            throw;
        }
        return Recover(Home);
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
        try
        {
            Commit(Home, state, id, row, Json::object());
        }
        catch (...)
        {
            Recover(Home);
            throw;
        }
        return Recover(Home);
    }
} // namespace Kans::Hub
