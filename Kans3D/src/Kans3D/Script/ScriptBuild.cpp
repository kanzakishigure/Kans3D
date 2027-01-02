#include "kspch.h"
#include "ScriptBuild.h"
#include <algorithm>
#include <charconv>
#include <fstream>
#include <regex>
#include <set>
#include "Kans3D/Core/Engine.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#if defined(_WIN32)
#include <Windows.h>
#else
#include <signal.h>
#include <spawn.h>
#include <unistd.h>
#include <cerrno>
#include <thread>
#include <sys/wait.h>
extern char** environ;
#endif

namespace Kans
{
    namespace
    {
        // .NET tools localise their output; English keeps it ASCII for the editor console.
        constexpr std::pair<const char*, const char*> DotnetEnvironment[] = {
            {"DOTNET_CLI_UI_LANGUAGE", "en"},
            {"VSLANG", "1033"},
            {"DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE", "true"},
            {"DOTNET_NOLOGO", "1"}};

#if defined(_WIN32)
        // The current environment block with DotnetEnvironment replacing any inherited values.
        std::wstring ChildEnvironment(const std::filesystem::path& host)
        {
            std::wstring block;
            std::map<std::string, std::string> variables(std::begin(DotnetEnvironment), std::end(DotnetEnvironment));
            if (host.parent_path() == EngineInstallation().Root / "dotnet")
            {
                const auto root               = host.parent_path().u8string();
                variables["DOTNET_ROOT"]      = root;
                variables["DOTNET_ROOT_X64"]  = root;
                variables["DOTNET_HOST_PATH"] = host.u8string();
                const auto* path              = _wgetenv(L"PATH");
                variables["PATH"]             = root + ";" + (path ? std::filesystem::path(path).u8string() : "");
            }
            if (auto* inherited = GetEnvironmentStringsW())
            {
                for (const wchar_t* entry = inherited; *entry; entry += wcslen(entry) + 1)
                {
                    std::wstring_view variable(entry);
                    bool              overridden = false;
                    for (const auto& [name, value] : variables)
                    {
                        const auto prefix = std::filesystem::u8path(std::string(name) + "=").wstring();
                        overridden |= variable.size() >= prefix.size() && CompareStringOrdinal(variable.data(),
                                                                                               int(prefix.size()),
                                                                                               prefix.data(),
                                                                                               int(prefix.size()),
                                                                                               TRUE) == CSTR_EQUAL;
                    }
                    if (!overridden)
                        block.append(variable).push_back(L'\0');
                }
                FreeEnvironmentStringsW(inherited);
            }
            for (const auto& [name, value] : variables)
                block.append(std::filesystem::u8path(std::string(name) + "=" + value).wstring()).push_back(L'\0');
            block.push_back(L'\0');
            return block;
        }

        // CommandLineToArgvW/CRT escaping, including quotes and trailing backslashes.
        std::wstring Quote(const std::wstring& argument)
        {
            std::wstring result  = L"\"";
            size_t       slashes = 0;
            for (wchar_t ch : argument)
            {
                if (ch == L'\\')
                {
                    ++slashes;
                    continue;
                }
                result.append(slashes * (ch == L'"' ? 2 : 1), L'\\');
                slashes = 0;
                if (ch == L'"')
                    result += L'\\';
                result += ch;
            }
            result.append(slashes * 2, L'\\');
            return result + L'"';
        }
#else
        std::vector<std::string> ChildEnvironment()
        {
            std::vector<std::string> variables;
            for (char** entry = environ; *entry; ++entry)
            {
                std::string_view variable(*entry);
                bool             overridden = false;
                for (const auto& [name, value] : DotnetEnvironment)
                    overridden |= variable.rfind(std::string(name) + "=", 0) == 0;
                if (!overridden)
                    variables.emplace_back(variable);
            }
            for (const auto& [name, value] : DotnetEnvironment)
                variables.push_back(std::string(name) + "=" + value);
            return variables;
        }
#endif
    } // namespace
    bool ScriptBuild::LaunchEditor(std::vector<std::string> args)
    {
        if (args.empty() || args.front().empty())
            return false;
#if defined(_WIN32)
        auto exe = std::filesystem::u8path(args.front());
        if (!exe.has_extension())
            exe += L".exe";
        if (!exe.has_parent_path())
        {
            std::vector<std::filesystem::path> dirs;
            if (auto path = _wgetenv(L"PATH"))
            {
                std::wistringstream paths(path);
                std::wstring        part;
                while (std::getline(paths, part, L';'))
                    if (!part.empty())
                    {
                        dirs.emplace_back(part);
                        if (args.front() == "code")
                            dirs.push_back(dirs.back().parent_path());
                    }
            }
            for (auto name : {L"LOCALAPPDATA", L"ProgramFiles", L"ProgramFiles(x86)"})
                if (auto base = _wgetenv(name))
                {
                    dirs.push_back(std::filesystem::path(base) / "Programs/Microsoft VS Code");
                    dirs.push_back(std::filesystem::path(base) / "Microsoft VS Code");
                    dirs.push_back(std::filesystem::path(base) / "JetBrains/Toolbox/scripts");
                    for (auto year : {"18", "2022", "2026"})
                        for (auto edition : {"Community", "Professional", "Enterprise"})
                            dirs.push_back(std::filesystem::path(base) / "Microsoft Visual Studio" / year / edition /
                                           "Common7/IDE");
                }
            for (auto& dir : dirs)
            {
                std::error_code ec;
                if (std::filesystem::is_regular_file(dir / exe, ec))
                {
                    exe = dir / exe;
                    break;
                }
            }
            if (!exe.has_parent_path())
                return false;
        }
        args.front() = exe.u8string();
        std::wstring command;
        for (auto& arg : args)
            command += (command.empty() ? L"" : L" ") + Quote(std::filesystem::u8path(arg).wstring());
        STARTUPINFOW start {};
        start.cb = sizeof(start);
        PROCESS_INFORMATION info {};
        // IDE tasks launched from an installed editor also need to find the private SDK.
        const auto      host = EngineInstallation().Root / "dotnet/dotnet.exe";
        std::error_code error;
        auto environment = std::filesystem::is_regular_file(host, error) ? ChildEnvironment(host) : std::wstring {};
        if (!CreateProcessW(exe.c_str(),
                            command.data(),
                            nullptr,
                            nullptr,
                            FALSE,
                            CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                            environment.empty() ? nullptr : environment.data(),
                            nullptr,
                            &start,
                            &info))
            return false;
        CloseHandle(info.hProcess);
        CloseHandle(info.hThread);
#else
        std::vector<char*> argv;
        for (auto& arg : args)
            argv.push_back(arg.data());
        argv.push_back(nullptr);
        pid_t pid;
        if (posix_spawnp(&pid, argv.front(), nullptr, nullptr, argv.data(), environ))
        {
            if (args.front() != "code")
                return false;
            bool started = false;
            for (auto file : {"/usr/bin/code",
                              "/usr/local/bin/code",
                              "/snap/bin/code",
                              "/usr/share/code/bin/code",
                              "/opt/visual-studio-code/bin/code"})
            {
                argv.front() = const_cast<char*>(file);
                if (!posix_spawn(&pid, file, nullptr, nullptr, argv.data(), environ))
                {
                    started = true;
                    break;
                }
            }
            if (!started)
                return false;
        }
        std::thread([pid] {
            while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR)
            {
            }
        }).detach();
#endif
        return true;
    }

    std::filesystem::path ScriptBuild::FindSdk(const std::filesystem::path&              directory,
                                               const std::map<std::string, std::string>& environment,
                                               const std::vector<std::filesystem::path>& defaults,
                                               unsigned                                  major,
                                               std::string&                              error)
    {
        namespace fs = std::filesystem;
#ifdef _WIN32
        constexpr char separator = ';';
        const auto     host      = "dotnet.exe";
#else
        constexpr char separator = ':';
        const auto     host      = "dotnet";
#endif
        std::vector<fs::path> roots {directory / "dotnet", directory};
        if (const auto root = environment.find("DOTNET_ROOT"); root != environment.end())
            roots.push_back(fs::u8path(root->second));
        if (const auto path = environment.find("PATH"); path != environment.end())
        {
            std::istringstream list(path->second);
            std::string        part;
            while (std::getline(list, part, separator))
            {
                if (part.size() >= 2 && part.front() == '"' && part.back() == '"')
                    part = part.substr(1, part.size() - 2);
                if (!part.empty())
                    roots.push_back(fs::u8path(part));
            }
        }
        roots.insert(roots.end(), defaults.begin(), defaults.end());
        // A distribution must never succeed by borrowing an SDK from the developer's machine.
        const bool installed = fs::exists(directory / "version");
        if (installed)
            roots.resize(1);
        std::set<fs::path> visited;
        error.clear();
        std::string checked;
        for (const auto& root : roots)
        {
            if (root.empty() || !visited.insert(root).second)
                continue;
            checked += (checked.empty() ? "" : ", ") + root.u8string();
            std::error_code ec;
            const auto      executable = fs::canonical(root / host, ec);
            if (ec || !fs::is_regular_file(executable, ec))
                continue;
#ifndef _WIN32
            if (access(executable.c_str(), X_OK))
                continue;
#endif
            for (fs::directory_iterator it(executable.parent_path() / "sdk", ec), end; !ec && it != end;
                 it.increment(ec))
            {
                const auto sdk     = it->path();
                const auto name    = sdk.filename().u8string();
                unsigned   version = 0;
                const auto parsed  = std::from_chars(name.data(), name.data() + name.size(), version);
                if (parsed.ec != std::errc() || parsed.ptr == name.data() + name.size() || *parsed.ptr != '.' ||
                    version < major)
                    continue;
                std::error_code check;
                if (fs::is_regular_file(sdk / "dotnet.dll", check) && fs::is_regular_file(sdk / "MSBuild.dll", check) &&
                    fs::is_regular_file(sdk / "Sdks/Microsoft.NET.Sdk/Sdk/Sdk.props", check))
                    return executable;
            }
        }
        if (installed)
        {
            error = "The bundled .NET SDK " + std::to_string(major) +
                    " is missing or incomplete. Restore the dotnet folder in " + directory.u8string();
            return {};
        }
        error = ".NET SDK " + std::to_string(major) +
                "+ missing. Install and retry. Checked editor, DOTNET_ROOT, PATH and system folders: " + checked;
        return {};
    }

    static std::filesystem::path ProjectSdk(const std::filesystem::path& project, std::string& error)
    {
        namespace fs                  = std::filesystem;
        unsigned                major = 10; // ScriptCore and newly created projects.
        std::ifstream           input(project);
        const std::string       text((std::istreambuf_iterator<char>(input)), {});
        static const std::regex framework(R"(<TargetFrameworks?>\s*([^<]+))", std::regex::icase);
        static const std::regex target(R"(net([0-9]+)\.)", std::regex::icase);
        for (std::sregex_iterator group(text.begin(), text.end(), framework), end; group != end; ++group)
        {
            const auto values = (*group)[1].str();
            for (std::sregex_iterator match(values.begin(), values.end(), target); match != end; ++match)
            {
                const auto number  = (*match)[1].str();
                unsigned   version = 0;
                if (std::from_chars(number.data(), number.data() + number.size(), version).ec == std::errc() &&
                    version > major)
                    major = version;
            }
        }
        const auto& engine = EngineInstallation();
        if (!engine.Source)
            return ScriptBuild::FindSdk(engine.Root, {}, {}, major, error);
        std::map<std::string, std::string> environment;
        std::vector<fs::path>              defaults;
#ifdef _WIN32
        if (const auto* root = _wgetenv(L"DOTNET_ROOT"))
            environment["DOTNET_ROOT"] = fs::path(root).u8string();
        if (const auto* path = _wgetenv(L"PATH"))
            environment["PATH"] = fs::path(path).u8string();
        for (const auto* key : {L"ProgramW6432", L"ProgramFiles", L"ProgramFiles(x86)"})
            if (const auto* dir = _wgetenv(key))
                defaults.push_back(fs::path(dir) / "dotnet");
        if (const auto* home = _wgetenv(L"USERPROFILE"))
            defaults.push_back(fs::path(home) / ".dotnet");
#else
        for (const auto* key : {"DOTNET_ROOT", "PATH"})
            if (const auto* value = std::getenv(key))
                environment[key] = value;
        if (const auto* home = std::getenv("HOME"))
            defaults.push_back(fs::path(home) / ".dotnet");
        for (const auto* dir : {"/usr/share/dotnet",
                                "/usr/local/share/dotnet",
                                "/usr/lib/dotnet",
                                "/opt/dotnet",
                                "/snap/dotnet-sdk/current"})
            defaults.emplace_back(dir);
#endif
        defaults.push_back(EngineInstallation().Dotnet);
        return ScriptBuild::FindSdk(KansFileSystem::GetExecutableDirectory(), environment, defaults, major, error);
    }

    static std::vector<std::string> BuildArguments(const std::filesystem::path& csproj,
                                                   ScriptBuild::Config          config,
                                                   const std::filesystem::path& scriptCoreDir,
                                                   std::string&                 error,
                                                   bool                         native = false)
    {
        const auto sdk = ProjectSdk(csproj, error);
        if (sdk.empty())
            return {};
        std::vector<std::string> args {sdk.u8string(),
                                       "build",
                                       std::filesystem::absolute(csproj).u8string(),
                                       "-c",
                                       config == ScriptBuild::Config::Debug ? "Debug" : "Release",
                                       "-m:1",
                                       "-nr:false",
                                       "--nologo",
                                       "-p:UseSharedCompilation=false",
                                       "-p:NuGetAudit=false"};
        // A normal script build must not restore the optional NativeAOT linker pack.
        if (!native && sdk.parent_path() == EngineInstallation().Root / "dotnet")
            args.push_back("-p:IsAotCompatible=false");
        if (!scriptCoreDir.empty())
            args.push_back("-p:KansScriptCoreDir=" + std::filesystem::absolute(scriptCoreDir).generic_u8string());
        return args;
    }

    std::vector<std::string> ScriptBuild::Arguments(const std::filesystem::path& csproj,
                                                    Config                       config,
                                                    const std::filesystem::path& scriptCoreDir)
    {
        std::string error;
        return BuildArguments(csproj, config, scriptCoreDir, error);
    }

    ScriptBuild::Step ScriptBuild::StepForLine(std::string_view line, Step previous)
    {
        if (previous == Step::Done)
            return previous;
        if (line.find("Build succeeded.") != line.npos || line.find("Build FAILED.") != line.npos)
            return Step::Done;
        if (line.find("Determining projects to restore") != line.npos || line.find("Restored ") != line.npos ||
            line.find("for restore.") != line.npos || line.find("Restoring packages for ") != line.npos)
            return Step::Restoring;
        if (line.find("Copying file from ") != line.npos || line.find(" -> ") != line.npos ||
            line.find("CopyFilesToOutputDirectory:") != line.npos || line.find("Linking ") != line.npos)
            return Step::LinkingCopying;
        if (line.find("CoreCompile:") != line.npos || line.find("csc.dll") != line.npos ||
            line.find(": warning CS") != line.npos || line.find(": error CS") != line.npos)
            return Step::Compiling;
        return previous;
    }

    ScriptBuild::Result ScriptBuild::Build(const std::filesystem::path& csproj,
                                           Config                       config,
                                           const std::filesystem::path& scriptCoreDir,
                                           LineCallback                 onLine,
                                           Cancellation*                cancel,
                                           const Publication*           publication)
    {
        Result result;
        auto   args = BuildArguments(
            csproj, config, scriptCoreDir, result.Output, publication && !publication->NativeProject.empty());
        if (args.empty())
        {
            result.ErrorCount = 1;
            result.Diagnostics.push_back({csproj, 1, 1, "error", "SDK", result.Output});
            if (onLine)
                onLine(result.Output);
            return result;
        }
        std::filesystem::path working;
        if (publication)
        {
            namespace fs = std::filesystem;
            working      = fs::absolute(publication->Directory);
            args[1]      = "publish";
            // Imported after each project body, before MSBuild derives TargetPath and compiler outputs.
            auto          props = working / "Export.props";
            std::ofstream paths(props);
            paths << R"xml(<Project>
  <PropertyGroup>
    <BaseIntermediateOutputPath>$(KansExportRoot)/restore/$(MSBuildProjectName)/</BaseIntermediateOutputPath>
    <MSBuildProjectExtensionsPath>$(BaseIntermediateOutputPath)</MSBuildProjectExtensionsPath>
    <RestoreOutputPath>$(BaseIntermediateOutputPath)</RestoreOutputPath>
  </PropertyGroup>
</Project>)xml";
            paths.close();
            if (!paths)
                throw std::runtime_error("Cannot write " + props.u8string());
            args.push_back("-p:CustomAfterDirectoryBuildProps=" + props.u8string());
            auto          targets = working / "Export.targets";
            std::ofstream out(targets);
            out << R"xml(<Project>
  <PropertyGroup>
    <KansOutput>$(KansExportRoot)/isolated/$(MSBuildProjectName)/$(TargetFramework)/$(RuntimeIdentifier)/</KansOutput>
    <OutputPath>$(KansOutput)bin/</OutputPath>
    <OutDir>$(OutputPath)</OutDir>
    <IntermediateOutputPath>$(KansOutput)obj/</IntermediateOutputPath>
    <BaseIntermediateOutputPath>$(MSBuildProjectExtensionsPath)</BaseIntermediateOutputPath>
    <DefaultItemExcludes>$(DefaultItemExcludes);bin/**;obj/**</DefaultItemExcludes>
  </PropertyGroup>
  <Target Name="RecordExportInputs" BeforeTargets="CoreCompile">
    <ItemGroup>
      <KansInput Include="$(MSBuildProjectFullPath);$(DirectoryBuildPropsPath);$(DirectoryBuildTargetsPath);$(MSBuildAllProjects);@(Compile);@(AdditionalFiles);@(EmbeddedResource);@(Analyzer);@(ReferencePath)" />
    </ItemGroup>
    <WriteLinesToFile File="$(KansOutput)inputs.list" Lines="@(KansInput->'%(FullPath)')" Overwrite="true" />
  </Target>
  <Target Name="CheckExportPaths" BeforeTargets="PrepareForBuild">
    <Error Condition="'$(OutDir)' != '$(KansOutput)bin/' Or '$(IntermediateOutputPath)' != '$(KansOutput)obj/'"
           Text="Conflicting export output paths in $(MSBuildProjectFullPath)" />
  </Target>
</Project>)xml";
            out.close();
            if (!out)
                throw std::runtime_error("Cannot write " + targets.u8string());
            args.push_back("-p:CustomBeforeMicrosoftCommonTargets=" + targets.u8string());
            args.insert(args.end(),
                        {"-r",
                         "win-x64",
                         "-p:KansGame=true",
                         "-p:KansExportRoot=" + (working / "artifacts").u8string(),
                         "--output",
                         (working / "publish").u8string(),
                         "-p:Optimize=true",
                         "-p:EmitCompilerGeneratedFiles=false",
                         "-p:DebugType=None",
                         "-p:DebugSymbols=false",
                         "-p:PublishReadyToRun=false"});
            if (!publication->NativeProject.empty())
            {
                // The compiler project has only SDK dependencies. Keep the game's own NuGet sources intact.
                auto packages = fs::u8path(args.front()).parent_path() / "nativeaot";
                if (fs::is_directory(packages))
                {
                    args.push_back("-p:RestorePackagesPath=" + packages.u8string());
                    args.push_back("-p:RestoreSources=" + packages.u8string());
                }
                args.push_back("-p:KansImages=" + (working.parent_path() / "images").u8string());
                args[2] = fs::absolute(publication->NativeProject).u8string();
            }
            else
                args.push_back("--no-self-contained");
        }
        if (config == Config::Debug)
        {
            // Command-line properties flow through ProjectReference. Scope compiler settings
            // to the entry point and remove stale emissions even with a custom intermediate path.
            const auto project = std::filesystem::absolute(csproj).lexically_normal();
            const auto folder = project.parent_path() / "obj/KansSources";
            std::error_code ec;
            std::filesystem::create_directories(folder, ec);
            const auto targets = folder / "Kans.Debug.targets";
            constexpr auto settings = R"xml(<Project>
  <PropertyGroup Condition="'$(MSBuildProjectFullPath)' == '$(KansScriptEntry)'">
    <DebugType>embedded</DebugType>
    <EmitCompilerGeneratedFiles>true</EmitCompilerGeneratedFiles>
    <CompilerGeneratedFilesOutputPath>obj/KansSources</CompilerGeneratedFilesOutputPath>
  </PropertyGroup>
  <ItemGroup>
    <Compile Remove="$(MSBuildProjectDirectory)/obj/KansSources/**/*.cs" />
  </ItemGroup>
</Project>)xml";
            std::ofstream output(targets, std::ios::binary);
            output << settings;
            output.close();
            if (!output)
            {
                result.Output = "Cannot write " + targets.u8string();
                return result;
            }
            args.push_back("-p:KansScriptEntry=" + project.u8string());
            args.push_back("-p:CustomBeforeMicrosoftCommonTargets=" + targets.u8string());
        }
        if (cancel && !publication)
            args.push_back("--no-incremental");
        result = RunProcess(std::move(args), working, std::move(onLine), cancel);
        ParseDiagnostics(csproj, result);
        return result;
    }

    ScriptBuild::Result ScriptBuild::RunProcess(std::vector<std::string> args, const std::filesystem::path& working,
                                                 LineCallback onLine, Cancellation* cancel)
    {
        Result result;
        if (args.empty())
            return result;
        auto arm = [&](std::function<void()> kill) {
            if (!cancel)
                return;
            std::lock_guard<std::mutex> guard(cancel->Lock);
            cancel->Kill = std::move(kill);
            if (cancel->Requested && cancel->Kill)
                cancel->Kill();
        };
        std::string pending;
        const auto  capture = [&](const char* data, size_t size) {
            result.Output.append(data, size);
            if (!onLine)
                return;
            pending.append(data, size);
            size_t start = 0, end;
            while ((end = pending.find('\n', start)) != std::string::npos)
            {
                size_t length = end - start;
                if (length && pending[end - 1] == '\r')
                    --length;
                onLine(std::string_view(pending).substr(start, length));
                start = end + 1;
            }
            pending.erase(0, start);
        };
#if defined(_WIN32)
        SECURITY_ATTRIBUTES security {sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        HANDLE              read = nullptr, write = nullptr;
        if (!CreatePipe(&read, &write, &security, 0))
            return result;
        SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
        std::wstring command;
        for (const auto& argument : args)
        {
            if (!command.empty())
                command += L' ';
            command += Quote(std::filesystem::u8path(argument).wstring());
        }
        STARTUPINFOW startup {};
        startup.cb         = sizeof(startup);
        startup.dwFlags    = STARTF_USESTDHANDLES;
        startup.hStdOutput = write;
        startup.hStdError  = write;
        startup.hStdInput  = GetStdHandle(STD_INPUT_HANDLE);
        PROCESS_INFORMATION process {};
        auto                executable  = std::filesystem::u8path(args[0]).wstring();
        auto                environment = ChildEnvironment(executable);
        bool                started     = CreateProcessW(executable.c_str(),
                                      command.data(),
                                      nullptr,
                                      nullptr,
                                      TRUE,
                                      CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                                      environment.data(),
                                      working.empty() ? nullptr : working.c_str(),
                                      &startup,
                                      &process);
        CloseHandle(write);
        if (!started)
        {
            CloseHandle(read);
            result.Output = "CreateProcessW failed: " + std::to_string(GetLastError());
            return result;
        }
        HANDLE job = CreateJobObjectW(nullptr, nullptr);
        if (!job || !AssignProcessToJobObject(job, process.hProcess))
            TerminateProcess(process.hProcess, 1);
        else
        {
            arm([job] { TerminateJobObject(job, 1); });
            if (ResumeThread(process.hThread) == DWORD(-1))
                TerminateJobObject(job, 1);
        }
        char  buffer[4096];
        DWORD count;
        while (ReadFile(read, buffer, sizeof(buffer), &count, nullptr) && count)
            capture(buffer, count);
        CloseHandle(read);
        WaitForSingleObject(process.hProcess, INFINITE);
        DWORD code;
        GetExitCodeProcess(process.hProcess, &code);
        result.ExitCode = int(code);
        arm({});
        if (job)
            CloseHandle(job);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
#else
        int pipeFD[2];
        if (pipe(pipeFD) != 0)
            return result;
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, pipeFD[1], STDOUT_FILENO);
        posix_spawn_file_actions_adddup2(&actions, pipeFD[1], STDERR_FILENO);
        posix_spawn_file_actions_addclose(&actions, pipeFD[0]);
        posix_spawn_file_actions_addclose(&actions, pipeFD[1]);
        std::vector<char*> argv;
        for (auto& arg : args)
            argv.push_back(arg.data());
        argv.push_back(nullptr);
        auto               variables = ChildEnvironment();
        std::vector<char*> envp;
        for (auto& variable : variables)
            envp.push_back(variable.data());
        envp.push_back(nullptr);
        pid_t             process;
        posix_spawnattr_t attr;
        posix_spawnattr_init(&attr);
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
        posix_spawnattr_setpgroup(&attr, 0);
        int status = posix_spawnp(&process, argv[0], &actions, &attr, argv.data(), envp.data());
        posix_spawnattr_destroy(&attr);
        posix_spawn_file_actions_destroy(&actions);
        close(pipeFD[1]);
        if (status != 0)
        {
            close(pipeFD[0]);
            result.Output = std::strerror(status);
            return result;
        }
        arm([process] { kill(-process, SIGKILL); });
        char buffer[4096];
        for (;;)
        {
            auto count = read(pipeFD[0], buffer, sizeof(buffer));
            if (count > 0)
                capture(buffer, size_t(count));
            else if (count < 0 && errno == EINTR)
                continue;
            else
                break;
        }
        close(pipeFD[0]);
        int code;
        while (waitpid(process, &code, 0) < 0)
        {
            if (errno != EINTR)
            {
                arm({});
                return result;
            }
        }
        arm({});
        result.ExitCode = WIFEXITED(code) ? WEXITSTATUS(code) : -1;
#endif
        if (onLine && !pending.empty())
        {
            if (pending.back() == '\r')
                pending.pop_back();
            onLine(pending);
        }
        result.Success = result.ExitCode == 0;
        return result;
    }

    void ScriptBuild::ParseDiagnostics(const std::filesystem::path& csproj, Result& result)
    {
        const std::regex   general(R"(^\s*(.+?)\s*:\s*(error|warning) ([A-Z]+\d+): (.*)$)");
        const std::regex   pattern(R"(^(.+)\((\d+),(\d+)(?:,\d+,\d+)?\): (error|warning) ([A-Z]+\d+): (.*)$)");
        std::istringstream lines(result.Output);
        std::string        line;
        std::unordered_set<std::string> seen, errors;
        const std::regex                errorLine(R"(:\s*error [A-Z]+\d+:)");
        while (std::getline(lines, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            std::smatch match;
            if (std::regex_search(line, errorLine))
                errors.insert(line.substr(line.find_first_not_of(" \t")));
            static const std::regex errorSummary(R"(^\s*(\d+) Error\(s\)\s*$)");
            if (std::regex_match(line, match, errorSummary))
                result.ErrorCount = unsigned(std::stoul(match[1]));
            if (line.find("error ") == line.npos && line.find("warning ") == line.npos)
                continue;
            line.erase(0, line.find_first_not_of(" \t"));
            if (!seen.insert(line).second)
                continue;
            if (!std::regex_match(line, match, pattern))
            {
                if (std::regex_match(line, match, general))
                {
                    auto file = std::filesystem::u8path(match[1].str());
                    if (!file.has_extension())
                        file = std::filesystem::absolute(csproj);
                    else if (file.is_relative())
                        file = std::filesystem::absolute(csproj).parent_path() / file;
                    result.Diagnostics.push_back({file, 1, 1, match[2], match[3], match[4]});
                }
                continue;
            }
            auto file = std::filesystem::u8path(match[1].str());
            if (file.is_relative())
                file = std::filesystem::absolute(csproj).parent_path() / file;
            result.Diagnostics.push_back({file,
                                          std::stoi(match[2]),
                                          std::stoi(match[3]),
                                          match[4],
                                          match[5],
                                          match[6]});
        }
        std::stable_partition(result.Diagnostics.begin(), result.Diagnostics.end(),
                              [](const Diagnostic& diagnostic) { return diagnostic.Severity == "error"; });
        result.ErrorCount = std::max(result.ErrorCount, unsigned(errors.size()));
    }
} // namespace Kans
