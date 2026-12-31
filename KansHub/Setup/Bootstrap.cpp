// The only process that starts before the app-local Visual C++ runtime is available.
#include <windows.h>

#include <bcrypt.h>
#include <shellapi.h>
#include <array>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#define MINIZ_NO_DEFLATE_APIS
#define MINIZ_NO_STDIO
#include <miniz.h>
#include "../Engines/Paths.h"
#include "Bundle.h"

namespace
{
    namespace fs = std::filesystem;
    // The trial starts before the VC runtime is installed. Own the entire tree
    // before any tool can create children or pass on its output handles.
    int RunTrialTool(PWSTR command)
    {
        auto            root = _wgetenv(L"KANS_SETUP_TEST_ROOT");
        std::error_code error;
        if (!root || !fs::is_regular_file(fs::path(root) / L".setup-test", error))
            return 125;
        HANDLE job = CreateJobObjectW(nullptr, nullptr);
        if (!job)
            return 125;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits {};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        STARTUPINFOW start {sizeof(start)};
        start.dwFlags    = STARTF_USESTDHANDLES;
        start.hStdInput  = GetStdHandle(STD_INPUT_HANDLE);
        start.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        start.hStdError  = GetStdHandle(STD_ERROR_HANDLE);
        PROCESS_INFORMATION child {};
        DWORD               code = 125;
        if (SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) &&
            CreateProcessW(nullptr,
                           command,
                           nullptr,
                           nullptr,
                           TRUE,
                           CREATE_SUSPENDED | CREATE_NO_WINDOW,
                           nullptr,
                           nullptr,
                           &start,
                           &child))
        {
            if (!AssignProcessToJobObject(job, child.hProcess) || ResumeThread(child.hThread) == DWORD(-1))
                TerminateProcess(child.hProcess, code);
            else if (WaitForSingleObject(child.hProcess, INFINITE) == WAIT_OBJECT_0)
            {
                JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info {};
                // The process handle can signal before job accounting catches up.
                const auto deadline = GetTickCount64() + 2000;
                while (
                    QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &info, sizeof(info), nullptr))
                {
                    if (!info.ActiveProcesses)
                    {
                        GetExitCodeProcess(child.hProcess, &code);
                        break;
                    }
                    if (GetTickCount64() >= deadline)
                    {
                        code = 126;
                        break;
                    }
                    Sleep(20);
                }
            }
            CloseHandle(child.hThread);
            CloseHandle(child.hProcess);
        }
        CloseHandle(job);
        return int(code);
    }

    struct Damaged : std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };
    Kans::Hub::Bundle::Trailer Header(std::ifstream& input, const fs::path& path)
    {
        if (!input)
            throw std::runtime_error("Cannot open " + path.u8string());
        try
        {
            return Kans::Hub::Bundle::ReadTrailer(input);
        }
        catch (const std::runtime_error& e)
        {
            throw Damaged(e.what());
        }
    }

    void Expand(const fs::path& source, const fs::path& folder)
    {
        std::ifstream                 input(source, std::ios::binary);
        auto                          header = Header(input, source);
        std::vector<unsigned char>    data(size_t(header.Size));
        std::array<unsigned char, 32> digest {};
        if (!input.read(reinterpret_cast<char*>(data.data()), data.size()) ||
            BCryptHash(BCRYPT_SHA256_ALG_HANDLE,
                       nullptr,
                       0,
                       data.data(),
                       ULONG(data.size()),
                       digest.data(),
                       ULONG(digest.size())) < 0 ||
            digest != header.Digest)
            throw Damaged("The Hub package is damaged. Download setup again.");
        mz_zip_archive archive {};
        if (!mz_zip_reader_init_mem(&archive, data.data(), data.size(), 0))
            throw Damaged("Cannot read the Hub package.");
        struct Reader
        {
            mz_zip_archive* Zip;
            ~Reader() { mz_zip_reader_end(Zip); }
        } guard {&archive};
        for (mz_uint index = 0; index < mz_zip_reader_get_num_files(&archive); ++index)
        {
            mz_zip_archive_file_stat stat {};
            if (!mz_zip_reader_file_stat(&archive, index, &stat) || stat.m_is_directory ||
                stat.m_uncomp_size >= (1ULL << 31))
                throw Damaged("Invalid Hub file.");
            auto name = fs::u8path(stat.m_filename);
            if (name.empty() || name.has_root_path() || name.native().find(L':') != std::wstring::npos)
                throw Damaged("Invalid Hub file name.");
            for (auto& part : name)
                if (part.empty() || part == L".." || part == L"." || part.native().back() == L' ' ||
                    part.native().back() == L'.')
                    throw Damaged("Invalid Hub folder.");
            auto path = Kans::Hub::Absolute(folder / name);
            fs::create_directories(path.parent_path());
            if (fs::exists(path))
                throw Damaged("Duplicate Hub file.");
            std::vector<char> bytes(size_t(stat.m_uncomp_size));
            if (!mz_zip_reader_extract_to_mem(&archive, index, bytes.data(), bytes.size(), 0))
                throw Damaged("A Hub file is damaged.");
            std::ofstream output(path, std::ios::binary);
            output.exceptions(std::ios::failbit | std::ios::badbit);
            output.write(bytes.data(), bytes.size());
            output.close();
        }
    }
} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR args, int)
{
    constexpr wchar_t trial[] = L"--trial-run ";
    if (wcsncmp(args, trial, std::size(trial) - 1) == 0)
        return RunTrialTool(args + std::size(trial) - 1);
    bool     quiet = false;
    fs::path folder;
    fs::path log;
    int      result = 4;
    try
    {
        int  count = 0;
        auto argv  = CommandLineToArgvW(GetCommandLineW(), &count);
        if (!argv)
            throw std::runtime_error("Cannot read setup arguments.");
        for (int i = 1; i < count; i++)
        {
            quiet |= _wcsicmp(argv[i], L"/quiet") == 0;
            if (_wcsicmp(argv[i], L"/log") == 0 && i + 1 < count)
                log = argv[i + 1];
        }
        LocalFree(argv);
        std::wstring path(32768, 0);
        auto         length = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
        if (!length || length >= path.size())
            throw std::runtime_error("Cannot find setup.");
        path.resize(length);
        GUID    id {};
        wchar_t token[40] {};
        if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, token, 40))
            throw std::runtime_error("Cannot create a setup ID.");
        std::error_code error;
        auto            temp = fs::temp_directory_path(error) / (std::wstring(L"Kans-") + token);
        if (error || !fs::create_directory(temp, error))
            throw std::runtime_error("Cannot create the temporary setup folder (Windows error " +
                                     std::to_string(error.value()) + ").");
        folder = temp;
        // The Installed apps entry starts a cached copy of this bootstrap. Keeping the
        // large payload out of its process image lets uninstall remove it immediately.
        path = Kans::Hub::Absolute(path).wstring();
        std::ifstream image(path, std::ios::binary);
        auto          trailer = Header(image, path);
        if (!trailer.Size)
        {
            path = (fs::path(path).parent_path() / L"Payload.bin").wstring();
            std::ifstream payload(path, std::ios::binary);
            if (Header(payload, path).Digest != trailer.Digest)
                throw Damaged("The repair package is damaged. Run the original setup again.");
        }
        image.close();
        Expand(path, folder);
        auto                hub     = folder / L"KansHub.exe";
        std::wstring        command = L"\"" + hub.wstring() + L"\" /bundle \"" + path + L"\" " + args;
        STARTUPINFOW        startup {sizeof(startup)};
        PROCESS_INFORMATION process {};
        if (!CreateProcessW(
                hub.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process))
            throw std::runtime_error("Cannot start Kans Hub setup. Windows error " + std::to_string(GetLastError()));
        AllowSetForegroundWindow(process.dwProcessId);
        CloseHandle(process.hThread);
        DWORD code = 4;
        if (WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0)
            GetExitCodeProcess(process.hProcess, &code);
        CloseHandle(process.hProcess);
        result = int(code);
    }
    catch (const std::exception& e)
    {
        if (dynamic_cast<const Damaged*>(&e))
            result = 3;
        if (!log.empty())
        {
            std::ofstream output(Kans::Hub::Absolute(log), std::ios::app);
            output << e.what() << "\nExit " << result << std::endl;
            output.close();
            if (!output)
                result = 4;
        }
        if (!quiet)
            MessageBoxW(nullptr, fs::u8path(e.what()).c_str(), L"Kans Hub Setup", MB_ICONERROR);
    }
    if (!folder.empty())
    {
        std::error_code error;
        fs::remove_all(Kans::Hub::Absolute(folder, true), error);
        if (error && !quiet)
            MessageBoxW(nullptr, (L"Cannot clear " + folder.wstring()).c_str(), L"Kans Hub Setup", MB_ICONWARNING);
    }
    return result;
}
