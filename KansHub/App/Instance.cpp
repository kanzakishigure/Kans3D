#include "Instance.h"
#include <sddl.h>
#include "Engines/Internal.h"
#include "Engines/Paths.h"
#include "Setup/Registration.h"

namespace Kans::Hub
{
    namespace
    {
        std::wstring Owner(HANDLE process)
        {
            HANDLE token;
            if (!OpenProcessToken(process, TOKEN_QUERY, &token))
                return {};
            alignas(TOKEN_USER) BYTE buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
            DWORD                    size = sizeof(buffer);
            bool                     ok   = GetTokenInformation(token, TokenUser, buffer, size, &size);
            CloseHandle(token);
            LPWSTR sid = nullptr;
            if (!ok || !ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer)->User.Sid, &sid))
                return {};
            std::wstring result(sid);
            LocalFree(sid);
            return result;
        }

        fs::path Identity(const fs::path& file)
        {
            auto path = fs::weakly_canonical(Absolute(file)).wstring();
            if (path.rfind(L"\\\\?\\UNC\\", 0) == 0)
                path = L"\\\\" + path.substr(8);
            else if (path.rfind(L"\\\\?\\", 0) == 0)
                path.erase(0, 4);
            CharUpperBuffW(path.data(), DWORD(path.size()));
            return path;
        }
    } // namespace

    Instance::Instance(const fs::path& program) : Program(Identity(program)), User(Owner(GetCurrentProcess()))
    {
        if (User.empty())
            throw Error(Code::Io, "Cannot identify the Hub user.");
        auto test = Setup::TestRoot();
        auto name = User + L"|" + Program.native() + L"|" + (test.empty() ? L"" : Identity(test).native());
        Property = L"KansHub." + fs::u8path(ComputeContentDigest(name.data(), name.size() * sizeof(wchar_t))).wstring();
        Gate.reset(CreateMutexW(nullptr, FALSE, (L"Local\\" + Property).c_str()));
        if (!Gate)
            throw Error(Code::Io, "Cannot check for a running Hub.");
    }

    Instance::~Instance()
    {
        if (Owned)
            ReleaseMutex(Gate.get());
    }

    bool Instance::Activate(const Names& args) { return Send(Launch, Json(args).dump()) == Accepted; }
    bool Instance::Stop(bool pause) { return Send(pause ? PauseAndStop : StopIdle) != Downloading; }

    int Instance::Send(Request request, std::string payload)
    {
        // A concurrent launch may own the mutex before GLFW has created its window.
        const auto deadline = GetTickCount64() + 15000;
        do
        {
            auto result = WaitForSingleObject(Gate.get(), 0);
            if (result == WAIT_OBJECT_0 || result == WAIT_ABANDONED)
            {
                Owned = true;
                return 0;
            }
            for (HWND window = FindWindowExW(nullptr, nullptr, nullptr, L"Kans Hub"); window;
                 window      = FindWindowExW(nullptr, window, nullptr, L"Kans Hub"))
            {
                if (!GetPropW(window, Property.c_str()))
                    continue;
                DWORD pid = 0;
                GetWindowThreadProcessId(window, &pid);
                Handle  process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid), CloseHandle);
                wchar_t path[32768];
                DWORD   size = 32768;
                if (!process || !QueryFullProcessImageNameW(process.get(), 0, path, &size) ||
                    Owner(process.get()) != User || Identity(path) != Program)
                    continue;
                if (request == Launch)
                    AllowSetForegroundWindow(pid);
                COPYDATASTRUCT data {ULONG_PTR(request), DWORD(payload.size()), payload.data()};
                DWORD_PTR      reply = 0;
                if (SendMessageTimeoutW(
                        window, WM_COPYDATA, 0, LPARAM(&data), SMTO_ABORTIFHUNG | SMTO_BLOCK, 5000, &reply) &&
                    reply)
                {
                    if (request != Launch && reply == Accepted &&
                        WaitForSingleObject(process.get(), 30000) != WAIT_OBJECT_0)
                        throw Error(Code::Busy, "Waiting for Kans Hub to finish. Try again shortly.");
                    return int(reply);
                }
            }
            Sleep(40);
        } while (GetTickCount64() < deadline);
        throw Error(Code::Busy, "The running Kans Hub did not respond.");
    }
} // namespace Kans::Hub
