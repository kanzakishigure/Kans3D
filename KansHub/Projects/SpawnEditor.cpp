#include <cerrno>
#include <cstring>
#include <future>
#include <thread>
#include "KansEditorCore/Launcher/EditorProcess.h"
#if defined(_WIN32)
#include <windows.h>

#include <shellapi.h>
#else
#include <fcntl.h>
#include <spawn.h>
#include <unistd.h>
#include <cerrno>
#include <sys/wait.h>
extern char** environ;
#endif

namespace Kans::EditorProcess
{
#if defined(_WIN32)
    // One argument for CommandLineToArgvW and the CRT: quoted when needed, with the
    // backslashes before a quote (or the closing quote) doubled.
    std::wstring QuoteArgument(const std::wstring& argument)
    {
        if (!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring::npos)
            return argument;
        std::wstring quoted = L"\"";
        for (size_t i = 0;; ++i)
        {
            size_t backslashes = 0;
            while (i < argument.size() && argument[i] == L'\\')
            {
                ++i;
                ++backslashes;
            }
            if (i == argument.size())
            {
                quoted.append(backslashes * 2, L'\\');
                break;
            }
            quoted.append(argument[i] == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
            quoted.push_back(argument[i]);
        }
        quoted.push_back(L'"');
        return quoted;
    }
#endif
    std::optional<std::string> SpawnEditor(const std::filesystem::path&                executable,
                                           const std::optional<std::filesystem::path>& project,
                                           ExitPoll*                                   poll)
    {
#if defined(_WIN32)
        std::wstring command = QuoteArgument(executable.wstring());
        if (project)
            command += L" --project " + QuoteArgument(project->wstring());
        STARTUPINFOW        startup {sizeof(startup)};
        PROCESS_INFORMATION process {};
        // Console children can inherit redirected streams even with handle inheritance off.
        const auto redirected = [](DWORD stream) {
            const auto type = GetFileType(GetStdHandle(stream));
            return type == FILE_TYPE_PIPE || type == FILE_TYPE_DISK;
        };
        const bool captured = redirected(STD_OUTPUT_HANDLE) || redirected(STD_ERROR_HANDLE);
        if (!CreateProcessW(executable.c_str(),
                            command.data(),
                            nullptr,
                            nullptr,
                            FALSE,
                            captured ? CREATE_NO_WINDOW : 0,
                            nullptr,
                            executable.native().size() >= MAX_PATH ? nullptr : executable.parent_path().c_str(),
                            &startup,
                            &process))
            return "Cannot start the editor (error " + std::to_string(GetLastError()) + ")";
        // This process closes right after: let the new window come to the front.
        AllowSetForegroundWindow(process.dwProcessId);
        CloseHandle(process.hThread);
        if (poll)
        {
            std::shared_ptr<void> handle(process.hProcess, CloseHandle);
            *poll = [handle]() -> std::optional<int> {
                if (WaitForSingleObject(handle.get(), 0) == WAIT_TIMEOUT)
                    return std::nullopt;
                DWORD code;
                return GetExitCodeProcess(handle.get(), &code) ? int(code) : -1;
            };
        }
        else
            CloseHandle(process.hProcess);
#else
        const auto  program = executable.string();
        const auto  path    = project ? project->string() : std::string();
        const char* argv[]  = {program.c_str(), project ? "--project" : nullptr, path.c_str(), nullptr};
        pid_t       child   = 0;
        // A script capturing Hub output must see EOF when Hub exits.
        posix_spawn_file_actions_t streams;
        int                        status = posix_spawn_file_actions_init(&streams);
        if (status)
            return "Cannot prepare editor streams: " + std::string(std::strerror(status));
        for (int fd : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO})
        {
            status = posix_spawn_file_actions_addopen(
                &streams, fd, "/dev/null", fd == STDIN_FILENO ? O_RDONLY : O_WRONLY, 0);
            if (status)
                break;
        }
        if (!status)
            status = posix_spawn(&child, program.c_str(), &streams, nullptr, const_cast<char**>(argv), environ);
        posix_spawn_file_actions_destroy(&streams);
        if (status)
            return "Cannot start the editor: " + std::string(std::strerror(status));
        if (poll)
            *poll = [child]() -> std::optional<int> {
                int  exitStatus = 0;
                auto result     = waitpid(child, &exitStatus, WNOHANG);
                if (!result || (result < 0 && errno == EINTR))
                    return std::nullopt;
                if (result < 0)
                    return -1;
                return WIFEXITED(exitStatus) ? WEXITSTATUS(exitStatus) : 128 + WTERMSIG(exitStatus);
            };
#endif
        return std::nullopt;
    }
    std::optional<std::string> OpenInFileManager(const std::filesystem::path& folder)
    {
        if (folder.empty())
            return "Cannot open an empty folder path";
        std::error_code error;
        const auto      absolute = std::filesystem::absolute(folder, error);
        if (error)
            return "Cannot resolve folder path: " + error.message();
#if defined(_WIN32)
        const auto result = reinterpret_cast<INT_PTR>(
            ShellExecuteW(nullptr, L"open", absolute.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
        if (result <= 32)
            return "Cannot open folder in the file manager (ShellExecuteW error " + std::to_string(result) + ")";
#else
        auto              target = absolute.u8string();
        std::promise<int> launched;
        auto              status = launched.get_future();
        try
        {
            // The worker owns the child from launch through waitpid.
            std::thread([target = std::move(target), launched = std::move(launched)]() mutable {
#ifdef __APPLE__
                const char* program = "open";
#else
                const char* program = "xdg-open";
#endif
                char*     argv[] = {const_cast<char*>(program), target.data(), nullptr};
                pid_t     child  = 0;
                const int result = posix_spawnp(&child, program, nullptr, nullptr, argv, environ);
                launched.set_value(result);
                if (result == 0)
                    while (waitpid(child, nullptr, 0) == -1 && errno == EINTR)
                    {
                    }
            }).detach();
        }
        catch (const std::system_error& exception)
        {
            return "Cannot start file manager worker: " + std::string(exception.what());
        }
        if (const int result = status.get())
            return "Cannot start file manager: " + std::error_code(result, std::generic_category()).message();
#endif
        return std::nullopt;
    }

} // namespace Kans::EditorProcess
