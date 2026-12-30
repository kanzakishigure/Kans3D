#include "Maintenance.h"
#include <windows.h>

#include <shellapi.h>
#include <charconv>
#include <sstream>
#include "App/Window.h"
#include "Bundle.h"
#include "Engines/Internal.h"
#include "KansEditorCore/Launcher/EditorProcess.h"
#include "Registration.h"

namespace Kans::Hub::Setup
{
    namespace
    {
        constexpr auto Help = R"(Kans setup for Windows

/quiet    Install without opening windows or starting the Hub
/folder PATH    Parent folder for a new installation (each version has its own subfolder)
/hubfolder PATH    Optional separate Hub folder for a combined install
/components engine,symbols,samples,nativeaot    Only included components can be installed
/desktop or /nodesktop    Create or remove the Hub desktop shortcut
/allowdowngrade    Allow replacing a newer Hub
/log PATH    Write a UTF-8 log
/repair, /change or /uninstall    Manage the Hub
/engine VERSION    Manage this engine instead
Example: /quiet /engine 1.0.0 /uninstall /log "D:\Kans logs\remove.txt"
/join PATH.zip.001    Join portable ZIP parts
/help    Show this help

Uninstall keeps projects, settings, recent projects and your own files.
Exit codes: 0 success, 2 usage, 3 invalid or damaged, 4 file or Windows error,
5 busy, 6 paused, 7 cancelled, 8 network, 9 insufficient space.)";
        fs::path       Local()
        {
            auto test = TestRoot();
            if (!test.empty())
                return test / "Local";
            auto path = _wgetenv(L"LOCALAPPDATA");
            if (!path || !fs::path(path).is_absolute())
                throw Error(Code::Io, "Cannot find the local application folder.");
            return path;
        }
        std::vector<uint64_t> VersionNumbers(const std::string& version)
        {
            std::vector<uint64_t> result;
            std::istringstream    stream(version);
            for (std::string field; std::getline(stream, field, '.');)
            {
                uint64_t value  = 0;
                auto     end    = field.data() + field.size();
                auto     parsed = std::from_chars(field.data(), end, value);
                if (parsed.ec != std::errc() || parsed.ptr != end)
                    throw Error(Code::Invalid, "Invalid Hub version " + version);
                result.push_back(value);
            }
            if (result.empty())
                throw Error(Code::Invalid, "Missing Hub version.");
            while (result.size() > 1 && !result.back())
                result.pop_back();
            return result;
        }
        std::string Hex(const std::array<unsigned char, 32>& digest)
        {
            std::string    result;
            constexpr char digits[] = "0123456789abcdef";
            for (auto byte : digest)
            {
                result += digits[byte >> 4];
                result += digits[byte & 15];
            }
            return result;
        }
        void Join(const fs::path& source, const fs::path& output, const Json& manifest, const Callback& report)
        {
            const auto count  = manifest.at("parts").get<uint64_t>();
            const auto bytes  = manifest.at("size").get<uint64_t>();
            const auto digest = manifest.at("sha256").get<std::string>();
            if (!count || count > bytes || !IsContentDigest(digest))
                throw Error(Code::Invalid, "Invalid ZIP part list.");
            if (fs::space(output.parent_path()).available < bytes)
                throw Error(Code::Space, "Not enough space for " + output.u8string());
            auto temp = output;
            temp += "." + SourceAssetID::Generate().ToString();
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
                    file += "." + std::string(suffix.size() < 3 ? 3 - suffix.size() : 0, '0') + suffix;
                    std::ifstream input(file, std::ios::binary);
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
    } // namespace

    void Maintenance::Parse(const Names& args)
    {
        Quiet = std::find(args.begin(), args.end(), "/quiet") != args.end();
        for (size_t i = 0; i < args.size(); ++i)
        {
            auto key   = args[i];
            auto value = [&] {
                if (++i >= args.size() || args[i].empty())
                    throw Error(Code::Usage, "Missing value for " + key);
                return args[i];
            };
            if (key == "/quiet")
                continue;
            if (key == "/folder")
                Folder = fs::u8path(value());
            else if (key == "/hubfolder")
                Bundle.HubFolder = fs::u8path(value());
            else if (key == "/engine")
                Engine = value();
            else if (key == "/log")
            {
                auto file = fs::u8path(value());
                Log.open(file, std::ios::app);
                if (!Log)
                    throw Error(Code::Io, "Cannot write log " + file.u8string());
            }
            else if (key == "/help")
                Mode = key;
            else if (key == "/join")
            {
                Mode   = key;
                Folder = fs::absolute(fs::u8path(value()));
            }
            else if (key == "/desktop" || key == "/nodesktop")
                Desktop = key == "/desktop";
            else if (key == "/allowdowngrade")
                AllowOlder = true;
            else if (key == "/components")
            {
                std::istringstream list(value());
                for (std::string name; std::getline(list, name, ',');)
                    Components.push_back(name);
            }
            else if (key == "/uninstall" || key == "/repair" || key == "/change")
            {
                if (!Mode.empty())
                    throw Error(Code::Usage, "Choose one maintenance action.");
                Mode = key;
            }
            else
                throw Error(Code::Usage, "Unknown option " + key + ". Use /help.");
        }
    }

    void Maintenance::Prepare(const fs::path& setup, const fs::path& resources)
    {
        Source               = setup;
        auto test            = TestRoot();
        Home                 = test.empty() ? RecentProjects::StorageDirectory() : test / "Home";
        const auto  state    = State(Home);
        auto        hub      = state.value("hub", Json::object());
        const auto& versions = state.at("versions");
        auto        index    = Json::parse(Read(resources.parent_path() / "package.json"));
        Bundle.Version       = index.at("version").get<std::string>();
        auto parts           = index.at("components");
        VersionNumbers(Bundle.Version);
        if (Mode.empty())
        {
            if (!Engine.empty())
                throw Error(Code::Usage, "Use /engine with a maintenance action.");
            if (!parts.empty())
                Engine = Bundle.Version;
        }
        auto current = Engine.empty() ? hub : versions.value(Engine, Json::object());
        if (!Mode.empty() && !current.contains("setup"))
            throw Error(Code::Invalid, "This program is not installed.");
        auto fixedFolder = [](const Json& row, const fs::path& requested) {
            const auto      parent = fs::u8path(row.at("folder").get<std::string>()).parent_path();
            std::error_code error;
            if (!requested.empty() && (!requested.is_absolute() || (requested.lexically_normal() != parent &&
                                                                    !fs::equivalent(requested, parent, error))))
                throw Error(Code::Usage,
                            "This version is already installed in " + parent.u8string() +
                                ". Remove it before choosing another folder.");
            return parent;
        };
        ManageHub = Engine.empty() || Mode.empty();
        if (!Bundle.HubFolder.empty() && (!ManageHub || (Engine.empty() && !Folder.empty())))
            throw Error(Code::Usage, "Use /hubfolder for a combined installation.");
        Existing = current.contains("token");
        if (Existing)
            Folder = fixedFolder(current, Folder);
        if (ManageHub)
        {
            if (hub.contains("hubVersion"))
            {
                Bundle.PreviousToken = hub.at("token").get<std::string>();
                Previous             = hub.at("hubVersion").get<std::string>();
                Older                = VersionNumbers(Previous) > VersionNumbers(Bundle.Version);
                Bundle.HubFolder     = fixedFolder(hub, Bundle.HubFolder);
            }
            if (Engine.empty() && Bundle.HubFolder.empty())
                Bundle.HubFolder = !Folder.empty() ? Folder : Local() / "Programs" / "Kans Hub";
            Bundle.Desktop = Desktop.value_or(hub.value("desktop", false));
            std::ifstream input(Source, std::ios::binary);
            auto          header = Kans::Hub::Bundle::ReadTrailer(input);
            StubSize             = header.Offset;
            for (const auto& group : parts)
                for (const auto& part : group)
                    if (auto offset = part.value("offset", header.Offset); offset < StubSize)
                        StubSize = offset;
            Bundle.CacheFolder = Local() / "Kans3D" / "Setup";
            if (Source.filename() != "Payload.bin")
            {
                Bundle.CacheBytes = fs::file_size(Source) + StubSize + sizeof(header);
                if (!Engine.empty())
                    for (const auto& group : parts)
                        for (const auto& part : group)
                            if (part.contains("file"))
                                Bundle.CacheBytes += part.at("size").get<uint64_t>();
            }
            uint64_t bytes = 0;
            for (auto& entry : fs::recursive_directory_iterator(resources.parent_path()))
                if (entry.is_regular_file())
                    bytes += entry.file_size();
            Bundle.HubPart = {
                {"offset", header.Offset}, {"sha256", Hex(header.Digest)}, {"size", header.Size}, {"unpacked", bytes}};
        }
        if (Engine.empty())
        {
            Folder = Bundle.HubFolder;
            parts  = {{"engine", Json::array({Bundle.HubPart})}};
        }
        else if (!Existing && !current.empty())
            throw Error(Code::Invalid, "This engine is already listed. Choose another version.");
        else if (Folder.empty())
            Folder = Local() / "Programs" / "Kans3D" / fs::u8path(Engine);
        if (Components.empty())
            Components = current.value("components", Names {"engine"});
        if (!ManageHub && Desktop)
            throw Error(Code::Usage, "Change desktop shortcuts in Hub setup.");
        if (Mode == "/uninstall")
        {
            Folder = fs::u8path(current.at("folder").get<std::string>());
            return;
        }
        if (!ManageHub)
        {
            if (current.contains("offline"))
                Bundle.Release = current.at("offline");
            else
                Online = true;
        }
        else
            Bundle.Release = {{"id", Engine}, {"minimumWindows", 10240}, {"components", parts}};
        if (!Online)
        {
            for (auto& name : Components)
                if (!Bundle.Release.at("components").contains(name))
                    throw Error(Code::Invalid, "Unavailable component " + name);
        }
    }

    void Maintenance::Run(const Callback& callback)
    {
        Library client(Home);
        if (Mode == "/uninstall")
        {
            auto kept = Engine.empty() ? client.RemoveHub(callback) : client.Remove(Engine, callback);
            WriteLog("Removed installed files. Projects, settings, recent projects and personal files stay.");
            if (!kept.empty())
                WriteLog("Kept " + kept.u8string());
            return;
        }
        if (Older && !AllowOlder)
            throw Error(Code::Invalid, "Kans Hub " + Previous + " is newer. Use /allowdowngrade to replace it.");
        if (Online)
        {
            client.Repair(Engine, Components, callback);
            return;
        }
        if (!Folder.is_absolute() || (ManageHub && !Bundle.HubFolder.empty() && !Bundle.HubFolder.is_absolute()))
            throw Error(Code::Usage, "Choose a full folder path.");
        if (Engine.empty())
            Bundle.HubFolder = Folder;
        try
        {
            if (!ManageHub)
                Bundle.Setup = fs::u8path(State(Home).at("versions").at(Engine).at("setup").get<std::string>());
            else
            {
                const auto hash  = HashFile(Source, callback);
                auto       cache = Bundle.CacheFolder / hash;
                if (fs::exists(cache / "Payload.bin"))
                    Bundle.CacheBytes = 0;
                auto plan = client.Preview(Bundle.Release, Folder, Components, &Bundle);
                if (!plan.Problem.empty())
                    throw Error(plan.Failure, plan.Problem);
                fs::create_directories(cache);
                auto packageLock = Lock(cache / "package.lock", true);
                auto save        = [&](const fs::path& path, const fs::path& target, const std::string& digest) {
                    if (fs::exists(target) && HashFile(target, callback) == digest)
                        return;
                    if (fs::space(cache).available < fs::file_size(path))
                        throw Error(Code::Space, "Not enough space in " + cache.u8string());
                    auto stage = target;
                    stage += "." + SourceAssetID::Generate().ToString();
                    try
                    {
                        fs::copy_file(path, stage);
                        if (HashFile(stage, callback) != digest)
                            throw Error(Code::Invalid, "Damaged setup file " + path.u8string());
                        fs::rename(stage, target);
                    }
                    catch (...)
                    {
                        fs::remove(stage);
                        throw;
                    }
                };
                Bundle.Setup = cache / "Setup.exe";
                save(Source, cache / "Payload.bin", hash);
                std::ifstream source(Source, std::ios::binary);
                auto          trailer = Kans::Hub::Bundle::ReadTrailer(source);
                if (!StubSize || StubSize > trailer.Offset)
                    throw Error(Code::Invalid, "Invalid setup program size.");
                std::string stub(StubSize, 0);
                source.seekg(0);
                if (!source.read(stub.data(), stub.size()))
                    throw Error(Code::Io, "Cannot read setup program.");
                source.close();
                trailer.Offset = StubSize;
                trailer.Size   = 0;
                stub.append(reinterpret_cast<const char*>(&trailer), sizeof(trailer));
                Bundle.SetupHash = ComputeContentDigest(stub.data(), stub.size());
                if (!fs::exists(Bundle.Setup) || Read(Bundle.Setup) != stub)
                    Write(Bundle.Setup, stub);
                for (auto& group : Bundle.Release.at("components"))
                    for (auto& part : group)
                        if (part.contains("file"))
                        {
                            auto name = fs::u8path(part.at("file").get<std::string>());
                            if (name != name.filename() || name == "." || name == "..")
                                throw Error(Code::Invalid, "Invalid package filename.");
                            const auto digest = part.at("sha256").get<std::string>();
                            if (part.contains("parts"))
                            {
                                if (!fs::exists(cache / name) || HashFile(cache / name, callback) != digest)
                                    Join(Source.parent_path() / name, cache / name, part, callback);
                            }
                            else
                                save(Source.parent_path() / name, cache / name, digest);
                        }
            }
            Bundle.CacheBytes = 0;
            auto request      = Bundle;
            if (ManageHub && request.HubFolder.empty())
                request.HubFolder = Folder;
            auto result = client.InstallBundle(request, Folder, Components, callback);
            if (!result.Problem.empty())
                throw Error(Code::Io, result.Problem);
            if (!result.PreservedFolder.empty())
                WriteLog("Kept " + result.PreservedFolder.u8string());
            WriteLog("Installed " + result.Folder.u8string());
        }
        catch (...)
        {
            if (ManageHub && !Bundle.Setup.empty())
            {
                auto lock = Lock(Home / "hub.lock");
                ClearUnusedPackage(Json {{"setup", Bundle.Setup.u8string()},
                                         {"setupHash", Bundle.SetupHash},
                                         {"offline", Bundle.Release}},
                                   State(Home));
            }
            throw;
        }
    }

    void Launch(const fs::path& program, const std::wstring& args)
    {
        auto                command = EditorProcess::QuoteArgument(program.wstring()) + L" " + args;
        STARTUPINFOW        startup {sizeof(startup)};
        PROCESS_INFORMATION process {};
        if (!CreateProcessW(program.c_str(),
                            command.data(),
                            nullptr,
                            nullptr,
                            FALSE,
                            0,
                            nullptr,
                            program.parent_path().c_str(),
                            &startup,
                            &process))
            throw Error(Code::Io,
                        "Cannot start " + program.u8string() + " (Windows error " + std::to_string(GetLastError()) +
                            ")");
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }

    void Maintenance::Finish()
    {
        Cancel = true;
        if (Work.valid())
        {
            Work.get();
            Result = 0;
        }
        if (Result == 0 && Mode.empty())
        {
            auto folder = fs::u8path(State(Home).at("hub").at("folder").get<std::string>());
            Launch(folder / "KansHub.exe",
                   Engine.empty() ? L"" : L"/ready " + EditorProcess::QuoteArgument(fs::u8path(Engine).wstring()));
        }
    }

    int Start(const fs::path& setup, const fs::path& resources, const Names& args)
    {
        Maintenance job;
        try
        {
            job.Parse(args);
            if (job.Mode == "/help")
            {
                job.WriteLog(Help);
                if (!job.Quiet)
                    MessageBoxW(nullptr, fs::u8path(Help).c_str(), L"Kans Hub Setup", MB_OK);
                return 0;
            }
            if (job.Mode == "/join")
            {
                auto path = job.Folder;
                if (path.extension() != ".001")
                    throw Error(Code::Usage, "Choose the first ZIP part (.001).");
                path.replace_extension();
                if (path.extension() != ".zip" || fs::exists(path))
                    throw Error(Code::Io, "Choose a new ZIP file.");
                auto index = path;
                index += ".json";
                Join(path, path, Json::parse(Read(index)), {});
                job.WriteLog("Joined " + path.u8string());
                job.WriteLog("Exit 0");
                return 0;
            }
            job.Prepare(setup, resources);
            if (job.Quiet)
            {
                std::string stage;
                job.Run([&](const Progress& status) {
                    if (status.Stage != stage)
                    {
                        stage = status.Stage;
                        job.WriteLog(stage + " " + status.File);
                    }
                    return Action::Continue;
                });
                job.Result = 0;
            }
            else
            {
                WindowOptions options;
                options.Home      = job.Home;
                options.Installer = &job;
                RunWindow(resources, {}, 0, options);
                job.Finish();
            }
        }
        catch (const std::exception& e)
        {
            auto error = dynamic_cast<const Error*>(&e);
            job.Result = int(error ? error->Reason : Code::Io);
            job.WriteLog(e.what());
            if (!job.Quiet && job.Result != int(Code::Cancelled))
                MessageBoxW(nullptr, fs::u8path(e.what()).c_str(), L"Kans Hub Setup", MB_ICONERROR);
        }
        job.WriteLog("Exit " + std::to_string(job.Result));
        return job.Result;
    }
} // namespace Kans::Hub::Setup
