#include "Registration.h"
#include <windows.h>

#include <shlobj.h>
#include <wrl/client.h>
#include "Engines/Internal.h"
#include "KansEditorCore/Launcher/EditorProcess.h"

namespace Kans::Hub::Setup
{
    namespace
    {
        using Microsoft::WRL::ComPtr;
        void Check(LONG code, const std::wstring& path)
        {
            if (code != ERROR_SUCCESS)
                throw Error(Code::Io,
                            "Cannot update " + fs::path(path).u8string() + " (Windows error " + std::to_string(code) +
                                ")");
        }
        void ShellResult(HRESULT code, const fs::path& path)
        {
            if (FAILED(code))
                Check(code, path.wstring());
        }
        std::wstring Prefix();
        // Real-file trials have no dependency on a writable user registry.
        fs::path RegistryFile(const std::wstring& name)
        {
            auto test = TestRoot();
            if (test.empty() || !fs::exists(test / ".private-registry"))
                return {};
            // A private registry already has a unique root. Keep its paths short.
            auto path = test / "Registry" / fs::path(name).lexically_relative(Prefix());
            return path / "values.json";
        }

        struct Key
        {
            HKEY     Handle = nullptr;
            fs::path File;
            explicit Key(const std::wstring& name)
            {
                File = RegistryFile(name);
                if (!File.empty())
                {
                    fs::create_directories(File.parent_path());
                    return;
                }
                Check(RegCreateKeyExW(
                          HKEY_CURRENT_USER, name.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &Handle, nullptr),
                      name);
            }
            ~Key()
            {
                if (Handle)
                    RegCloseKey(Handle);
            }
            void Set(const wchar_t* name, const std::wstring& value)
            {
                if (!File.empty())
                {
                    auto values                       = fs::exists(File) ? Json::parse(Read(File)) : Json::object();
                    values[fs::path(name).u8string()] = fs::path(value).u8string();
                    Write(File, values.dump());
                    return;
                }
                Check(RegSetValueExW(Handle,
                                     name,
                                     0,
                                     REG_SZ,
                                     reinterpret_cast<const BYTE*>(value.c_str()),
                                     DWORD((value.size() + 1) * sizeof(wchar_t))),
                      name);
            }
            void Size(DWORD value)
            {
                if (!File.empty())
                    return Set(L"EstimatedSize", std::to_wstring(value));
                Check(RegSetValueExW(
                          Handle, L"EstimatedSize", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value)),
                      L"EstimatedSize");
            }
        };
        std::wstring Value(const std::wstring& key, const wchar_t* name = L"", HKEY hive = HKEY_CURRENT_USER)
        {
            if (auto file = RegistryFile(key); !file.empty())
                return fs::exists(file) ?
                           fs::u8path(Json::parse(Read(file)).value(fs::path(name).u8string(), "")).wstring() :
                           L"";
            DWORD bytes  = 0;
            auto  status = RegGetValueW(hive, key.c_str(), name, RRF_RT_REG_SZ, nullptr, nullptr, &bytes);
            if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND)
                return {};
            Check(status, key);
            std::wstring value(bytes / sizeof(wchar_t), 0);
            Check(RegGetValueW(hive, key.c_str(), name, RRF_RT_REG_SZ, nullptr, value.data(), &bytes), key);
            value.resize(wcslen(value.c_str()));
            return value;
        }
        void Erase(const std::wstring& key, const wchar_t* name = nullptr)
        {
            if (auto file = RegistryFile(key); !file.empty())
            {
                if (!name)
                    fs::remove_all(file.parent_path());
                else if (fs::exists(file))
                {
                    auto values = Json::parse(Read(file));
                    values.erase(fs::path(name).u8string());
                    if (values.empty())
                        fs::remove(file);
                    else
                        Write(file, values.dump());
                }
                return;
            }
            auto code = name ? RegDeleteKeyValueW(HKEY_CURRENT_USER, key.c_str(), name) :
                               RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
            if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND)
                Check(code, key);
        }
        void RemoveEmptyKey(const std::wstring& name)
        {
            if (auto file = RegistryFile(name); !file.empty())
            {
                if (fs::exists(file.parent_path()) && fs::is_empty(file.parent_path()))
                    fs::remove(file.parent_path());
                return;
            }
            HKEY handle = nullptr;
            auto result = RegOpenKeyExW(HKEY_CURRENT_USER, name.c_str(), 0, KEY_READ, &handle);
            if (result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND)
                return;
            Check(result, name);
            DWORD keys = 0, values = 0;
            result = RegQueryInfoKeyW(handle,
                                      nullptr,
                                      nullptr,
                                      nullptr,
                                      &keys,
                                      nullptr,
                                      nullptr,
                                      &values,
                                      nullptr,
                                      nullptr,
                                      nullptr,
                                      nullptr);
            RegCloseKey(handle);
            Check(result, name);
            if (!keys && !values)
                Check(RegDeleteKeyW(HKEY_CURRENT_USER, name.c_str()), name);
        }
        fs::path Known(REFKNOWNFOLDERID id)
        {
            PWSTR path = nullptr;
            ShellResult(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &path), L"Windows folders");
            fs::path result(path);
            CoTaskMemFree(path);
            return result;
        }
        void Shortcut(const fs::path&     path,
                      const fs::path&     program,
                      const fs::path&     previous,
                      bool                enable,
                      const std::wstring& arguments)
        {
            auto init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            struct Session
            {
                HRESULT Result;
                ~Session()
                {
                    if (SUCCEEDED(Result))
                        CoUninitialize();
                }
            } session {init};
            if (init != RPC_E_CHANGED_MODE)
                ShellResult(init, path);
            ComPtr<IShellLinkW> link;
            ShellResult(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)), path);
            ComPtr<IPersistFile> store;
            ShellResult(link.As(&store), path);
            if (fs::exists(path))
            {
                ShellResult(store->Load(path.c_str(), STGM_READ), path);
                std::wstring target(32768, 0);
                ShellResult(link->GetPath(target.data(), int(target.size()), nullptr, SLGP_RAWPATH), path);
                target.resize(wcslen(target.c_str()));
                if (target.empty() || (target != previous.native() && target != program.native()))
                    return; // The user replaced our link.
                if (!enable)
                {
                    fs::remove(path);
                    return;
                }
            }
            if (!enable)
                return;
            fs::create_directories(path.parent_path());
            ShellResult(link->SetPath(program.c_str()), path);
            ShellResult(link->SetArguments(arguments.c_str()), path);
            ShellResult(link->SetWorkingDirectory(program.parent_path().c_str()), path);
            ShellResult(store->Save(path.c_str(), TRUE), path);
        }

        void DeferRemoval(const fs::path& launcher)
        {
            // The cached launcher is waiting for this process. Give the running
            // image a private name so a retry can install a new Setup.exe immediately.
            wchar_t system[MAX_PATH];
            if (!GetSystemDirectoryW(system, MAX_PATH))
                throw Error(Code::Io, "Cannot find the Windows system folder.");
            auto shell = fs::path(system) / L"WindowsPowerShell/v1.0/powershell.exe";
            auto image = launcher.parent_path() / (SourceAssetID::Generate().ToString() + ".pending");
            // Pass the path as data, never as part of a shell command.
            auto variables = GetEnvironmentStringsW();
            if (!variables)
                throw Error(Code::Io, "Cannot read the Windows environment.");
            std::wstring environment;
            for (auto entry = variables; *entry; entry += wcslen(entry) + 1)
                if (_wcsnicmp(entry, L"KANS_PENDING_IMAGE=", 19) != 0)
                    environment.append(entry, wcslen(entry) + 1);
            FreeEnvironmentStringsW(variables);
            environment += L"KANS_PENDING_IMAGE=" + image.wstring();
            environment += L'\0';
            std::wstring        command = LR"(powershell.exe -NoProfile -NonInteractive -Command "
                    $file = $env:KANS_PENDING_IMAGE
                    $dir = [IO.Path]::GetDirectoryName($file)
                    for ($i=0; $i -lt 300; $i++) {
                        try { [IO.File]::Delete($file); break }
                        catch { Start-Sleep -Milliseconds 100 }
                    }
                    if (![IO.Directory]::GetFileSystemEntries($dir).Length) { [IO.Directory]::Delete($dir) }
                ")";
            STARTUPINFOW        startup {sizeof(startup)};
            PROCESS_INFORMATION process {};
            fs::rename(launcher, image);
            if (!CreateProcessW(shell.c_str(),
                                command.data(),
                                nullptr,
                                nullptr,
                                FALSE,
                                CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                                environment.data(),
                                system,
                                &startup,
                                &process))
            {
                auto reason = GetLastError();
                fs::rename(image, launcher);
                throw Error(Code::Io,
                            "Cannot schedule removal of cached setup (Windows error " + std::to_string(reason) + ").");
            }
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
        }

        std::wstring Prefix()
        {
            auto test = TestRoot();
            if (test.empty())
                return L"Software\\";
            auto name = test.u8string();
            return L"Software\\KansSetupTests\\" +
                   fs::u8path(ComputeContentDigest(name.data(), name.size())).wstring() + L"\\";
        }
    } // namespace
    fs::path TestRoot()
    {
        auto value = _wgetenv(L"KANS_SETUP_TEST_ROOT");
        if (!value || !*value)
            return {};
        fs::path test(value);
        if (!test.is_absolute() || !fs::is_regular_file(test / L".setup-test"))
            throw Error(Code::Invalid, "Invalid setup test folder.");
        return test;
    }
    fs::path Uninstaller(const Json& row)
    {
        auto setup = fs::u8path(row.value("setup", ""));
        if (!row.contains("uninstallHash"))
            return setup;
        const auto cache = setup.parent_path();
        return cache.parent_path().parent_path() / "Uninstall" / cache.filename() / "Uninstall.exe";
    }

    void ClearUnusedPackage(const Json& row, const Json& state)
    {
        const auto setup = row.value("setup", "");
        if (setup.empty() || state.value("hub", Json::object()).value("setup", "") == setup)
            return;
        for (const auto& installed : state.at("versions"))
            if (installed.value("setup", "") == setup)
                return;
        auto       folder = fs::u8path(setup).parent_path();
        auto       test   = TestRoot();
        const auto base   = (test.empty() ? Known(FOLDERID_LocalAppData) : test / "Local") / "Kans3D" / "Setup";
        if (folder.parent_path() != base || !IsContentDigest(folder.filename().u8string()))
            return;
        if (row.contains("uninstallHash"))
        {
            const auto program = Uninstaller(row);
            if (fs::is_regular_file(fs::symlink_status(program)) && fs::canonical(program) == program &&
                HashFile(program) == row.at("uninstallHash").get<std::string>())
            {
                std::error_code error;
                if (!fs::remove(program, error) && error)
                    DeferRemoval(program);
                else if (fs::is_empty(program.parent_path()))
                    fs::remove(program.parent_path());
            }
        }
        if (!fs::exists(folder) || fs::canonical(folder) != folder)
            return;
        auto discard = [&](const fs::path& path, const std::string& hash) {
            if (path.parent_path() == folder && fs::is_regular_file(fs::symlink_status(path)) && HashFile(path) == hash)
                fs::remove(path);
        };
        discard(folder / "Payload.bin", folder.filename().u8string());
        if (row.contains("external"))
            for (const auto& part : row.at("external"))
                discard(folder / fs::u8path(part.at("file").get<std::string>()), part.at("sha256").get<std::string>());
        if (row.contains("offline"))
            for (const auto& group : row.at("offline").at("components"))
                for (const auto& part : group)
                    if (part.contains("file"))
                        discard(folder / fs::u8path(part.at("file").get<std::string>()),
                                part.at("sha256").get<std::string>());
        const auto launcher = folder / "Setup.exe";
        if (fs::is_regular_file(fs::symlink_status(launcher)) && HashFile(launcher) == row.value("setupHash", ""))
        {
            std::error_code error;
            if (!fs::remove(launcher, error) && error)
            {
                DeferRemoval(launcher);
                return;
            }
        }
        if (fs::is_empty(folder))
            fs::remove(folder);
    }

    bool OtherAssociation()
    {
        const auto root = Prefix();
        const auto choice =
            Value(root + L"Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\.kproj\\UserChoice", L"ProgId");
        auto current = Value(root + L"Classes\\.kproj");
        if (current.empty() && TestRoot().empty())
            current = Value(L".kproj", L"", HKEY_CLASSES_ROOT);
        for (auto& value : {choice, current})
            if (!value.empty() && value != L"Kans3D.Project")
                return true;
        return false;
    }

    void Register(const std::string& id, const Json& old, const Json& next, bool restoring)
    {
        if (!old.contains("setup") && !next.contains("setup"))
            return;
        const auto  root = Prefix();
        const bool  hub = id.empty(), install = next.contains("setup");
        const auto& row      = install ? next : old;
        auto        version  = fs::u8path(hub ? row.at("hubVersion").get<std::string>() : id).wstring();
        auto        name     = hub ? std::wstring(L"Kans Hub") : L"Kans3D " + version;
        auto        key      = root + L"Microsoft\\Windows\\CurrentVersion\\Uninstall\\" +
                               (hub ? std::wstring(L"KansHub") :
                                      L"Kans3D-" + fs::u8path(ComputeContentDigest(id.data(), id.size())).wstring());
        auto        folder   = fs::u8path(row.at("folder").get<std::string>());
        auto        program  = folder / (hub ? L"KansHub.exe" : L"KansEditor.exe");
        auto        existing = Value(key, L"InstallLocation");
        const bool  foreign  = existing.empty() ? !Value(key, L"DisplayName").empty() :
                                                  existing != folder.wstring() &&
                                                      existing != fs::u8path(old.value("folder", "")).wstring();
        if (foreign && install && !restoring && !old.contains("setup"))
            throw Error(Code::Invalid, "An unrelated Installed apps entry already exists.");
        if (!foreign && install)
        {
            const auto args    = hub ? std::wstring() : L" /engine " + EditorProcess::QuoteArgument(version);
            auto       command = L"\"" + fs::u8path(next.at("setup").get<std::string>()).wstring() + L"\"" + args;
            const auto remove  = L"\"" + Uninstaller(next).wstring() + L"\"" + args + L" /uninstall";
            uint64_t bytes = 0;
            for (const auto& item : next.at("files"))
                bytes += item.at("size").get<uint64_t>();
            Key entry(key);
            entry.Set(L"InstallLocation", folder.wstring());
            entry.Set(L"DisplayName", name);
            entry.Set(L"DisplayVersion", version);
            entry.Set(L"DisplayIcon", L"\"" + program.wstring() + L"\",0");
            entry.Set(L"Publisher", L"Kans3D");
            entry.Set(L"UninstallString", remove);
            entry.Set(L"QuietUninstallString", remove + L" /quiet");
            entry.Set(L"ModifyPath", command + L" /change");
            entry.Set(L"RepairPath", command + L" /repair");
            entry.Size(DWORD((bytes + 1023) / 1024));
        }
        else if (!foreign && !existing.empty())
            Erase(key);
        if (!hub)
            return;
        const auto test     = TestRoot();
        auto       previous = fs::u8path(old.value("folder", "")) / L"KansHub.exe";
        // Shell links reject extended targets. The cached bootstrap can resolve
        // the current Hub from hub.json even after its generation changes.
        auto target = [](const fs::path& image, const Json& entry) {
            return image.native().size() >= MAX_PATH ? fs::u8path(entry.at("setup").get<std::string>()) : image;
        };
        const auto launcher  = target(program, row);
        const auto prior     = target(previous, old);
        const auto arguments = launcher == program ? L"" : L"/launchhub";
        Shortcut((test.empty() ? Known(FOLDERID_Programs) : test / L"Programs") / L"Kans Hub.lnk",
                 launcher,
                 prior,
                 install,
                 arguments);
        if (old.value("desktop", false) || next.value("desktop", false))
            Shortcut((test.empty() ? Known(FOLDERID_Desktop) : test / L"Desktop") / L"Kans Hub.lnk",
                     launcher,
                     prior,
                     install && next.value("desktop", false),
                     arguments);
        const auto     classes = root + L"Classes\\", ext = classes + L".kproj", type = classes + L"Kans3D.Project";
        const auto     command     = type + L"\\shell\\open\\command";
        constexpr auto progId      = L"Kans3D.Project";
        auto           association = [](const fs::path& image, const fs::path& targetPath) {
            return L"\"" + targetPath.wstring() + L"\"" + (image == targetPath ? L"" : L" /launchhub") +
                   L" --project \"%1\"";
        };
        const auto open = association(program, launcher);
        if (install)
        {
            const auto registered = Value(command);
            if (!registered.empty() && registered != association(previous, prior) && registered != open)
                return;
            Key(type).Set(L"", L"Kans3D project");
            Key(command).Set(L"", open);
            Key(type + L"\\DefaultIcon").Set(L"", L"\"" + program.wstring() + L"\",0");
            Key(ext + L"\\OpenWithProgids").Set(progId, L"");
            if (!OtherAssociation())
                Key(ext).Set(L"", progId);
        }
        else if (Value(command) == open)
        {
            if (Value(ext) == progId)
                Erase(ext, L"");
            Erase(ext + L"\\OpenWithProgids", progId);
            Erase(type);
            RemoveEmptyKey(ext + L"\\OpenWithProgids");
            RemoveEmptyKey(ext);
        }
        if (test.empty())
            SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    }
} // namespace Kans::Hub::Setup
