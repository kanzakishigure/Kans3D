#pragma once
#include <evntcons.h>
#include <evntrace.h>
#include <psapi.h>
#include <tdh.h>
#include <map>
#include <set>

namespace Kans::Player
{
    // Follow the player and its descendants. Snapshot imports that the loader mapped before WinMain.
    class FileTrace
    {
        static constexpr GUID Files {0xedd08927, 0x9cc4, 0x4e65, {0xb9, 0x70, 0xc2, 0x56, 0x0f, 0xb5, 0xc2, 0x89}};
        static constexpr GUID Images {0x22fb2cd6, 0x0e7b, 0x422b, {0xa0, 0xc7, 0x2f, 0xad, 0x1f, 0xd0, 0xe7, 0x16}};
        struct
        {
            EVENT_TRACE_PROPERTIES Info {};
            WCHAR                  Name[128] {};
        } Properties;
        TRACEHANDLE                      Session = 0, Reader = INVALID_PROCESSTRACE_HANDLE;
        std::thread                      Worker;
        ULONG                            Failure = 0, ReadFailure = 0;
        std::map<uint64_t, std::wstring> Opening;
        std::set<std::wstring>           Opened, Modules;
        std::set<std::filesystem::path>  Known;
        std::wstring                     Name    = L"KansPlayer-" + std::to_wstring(GetCurrentProcessId());
        bool                             SawFile = false;
        const char*                      Stage   = "read file events";
        static std::vector<BYTE>         Property(EVENT_RECORD* event, const wchar_t* name)
        {
            PROPERTY_DATA_DESCRIPTOR desc {};
            desc.PropertyName = reinterpret_cast<ULONGLONG>(name);
            desc.ArrayIndex   = ULONG_MAX;
            ULONG size        = 0;
            auto  status      = TdhGetPropertySize(event, 0, nullptr, 1, &desc, &size);
            if (status != ERROR_SUCCESS)
                throw status;
            std::vector<BYTE> bytes(size);
            status = TdhGetProperty(event, 0, nullptr, 1, &desc, size, bytes.data());
            if (status != ERROR_SUCCESS)
                throw status;
            return bytes;
        }
        static std::wstring Path(EVENT_RECORD* event, const wchar_t* name)
        {
            auto         bytes = Property(event, name);
            std::wstring path(bytes.size() / sizeof(wchar_t), L' ');
            memcpy(path.data(), bytes.data(), path.size() * sizeof(wchar_t));
            while (!path.empty() && !path.back())
                path.pop_back();
            return path;
        }
        std::set<DWORD> Processes {GetCurrentProcessId()};
        static DWORD    Process(EVENT_RECORD* event, const wchar_t* name)
        {
            auto  bytes = Property(event, name);
            DWORD pid;
            if (bytes.size() != sizeof(pid))
                throw ULONG(ERROR_INVALID_DATA);
            memcpy(&pid, bytes.data(), sizeof(pid));
            return pid;
        }
        static void WINAPI Record(EVENT_RECORD* event) noexcept
        {
            auto& header = event->EventHeader;
            auto& self   = *static_cast<FileTrace*>(event->UserContext);
            try
            {
                auto id = header.EventDescriptor.Id;
                if (header.ProviderId == Images)
                {
                    if (id == 1 && self.Processes.count(Process(event, L"ParentProcessID")))
                        self.Processes.insert(Process(event, L"ProcessID"));
                    if (id == 2)
                        self.Processes.erase(Process(event, L"ProcessID"));
                    if (id == 5 && self.Processes.count(Process(event, L"ProcessID")))
                        self.Modules.insert(Path(event, L"ImageName"));
                    return;
                }
                if (id == 12 && !self.Processes.count(header.ProcessId))
                    return;
                if (header.ProviderId != Files || (id != 12 && id != 24))
                    return;
                auto     irp   = Property(event, L"Irp");
                uint64_t token = 0;
                if (irp.size() > sizeof(token))
                    throw ULONG(ERROR_INVALID_DATA);
                memcpy(&token, irp.data(), irp.size());
                if (id == 12)
                {
                    self.SawFile        = true;
                    self.Opening[token] = Path(event, L"FileName");
                }
                else if (auto it = self.Opening.find(token); it != self.Opening.end())
                {
                    auto value = Property(event, L"Status");
                    LONG result;
                    if (value.size() != sizeof(result))
                        throw ULONG(ERROR_INVALID_DATA);
                    memcpy(&result, value.data(), sizeof(result));
                    if (result >= 0)
                        self.Opened.insert(it->second);
                    self.Opening.erase(it);
                }
            }
            catch (ULONG error)
            {
                self.ReadFailure = error;
            }
            catch (...)
            {
                self.ReadFailure = ERROR_INVALID_DATA;
            }
        }
        void Snapshot()
        {
            std::vector<HMODULE> modules(128);
            DWORD                size = 0;
            for (;;)
            {
                if (!EnumProcessModules(
                        GetCurrentProcess(), modules.data(), DWORD(modules.size() * sizeof(HMODULE)), &size))
                {
                    Failure = GetLastError();
                    return;
                }
                if (size <= modules.size() * sizeof(HMODULE))
                    break;
                modules.resize(size / sizeof(HMODULE));
            }
            modules.resize(size / sizeof(HMODULE));
            for (auto module : modules)
            {
                std::wstring path(32768, L' ');
                auto         length = GetModuleFileNameW(module, path.data(), DWORD(path.size()));
                if (!length || length == path.size())
                {
                    Failure = GetLastError();
                    continue;
                }
                path.resize(length);
                Known.insert(path);
            }
        }

    public:
        void RecordModules() { Snapshot(); }
        void Note(const std::filesystem::path& path) { Known.insert(path); }
        void Start()
        {
            Snapshot();
            auto& info            = Properties.Info;
            info.Wnode.BufferSize = sizeof(Properties);
            info.Wnode.Flags      = WNODE_FLAG_TRACED_GUID;
            info.LoggerNameOffset = sizeof(info);
            info.LogFileMode      = EVENT_TRACE_REAL_TIME_MODE;
            info.FlushTimer       = 1;
            Stage                 = "start session";
            auto status           = StartTraceW(&Session, Name.c_str(), &info);
            if (status)
            {
                Session = 0;
                Failure = status;
                return;
            }
            ENABLE_TRACE_PARAMETERS params {};
            params.Version = ENABLE_TRACE_PARAMETERS_VERSION_2;
            auto enable    = [&](const GUID& provider, ULONGLONG keywords) {
                return EnableTraceEx2(Session,
                                      &provider,
                                      EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                                      TRACE_LEVEL_VERBOSE,
                                      keywords,
                                      0,
                                      0,
                                      &params);
            };
            Stage  = "enable process events";
            status = enable(Images, 0x40 | 0x10);
            if (!status)
            {
                Stage  = "enable file events";
                status = enable(Files, 0x80 | 0x40);
            }
            if (status)
            {
                Failure = status;
                return;
            }
            EVENT_TRACE_LOGFILEW source {};
            source.LoggerName          = Name.data();
            source.ProcessTraceMode    = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
            source.EventRecordCallback = Record;
            source.Context             = this;
            Stage                      = "open reader";
            Reader                     = OpenTraceW(&source);
            if (Reader == INVALID_PROCESSTRACE_HANDLE)
            {
                Failure = GetLastError();
                return;
            }
            Stage  = "read file events";
            Worker = std::thread([this] {
                auto result = ProcessTrace(&Reader, 1, nullptr, nullptr);
                if (result != ERROR_SUCCESS)
                    ReadFailure = result;
            });
        }
        void Stop()
        {
            if (Session)
            {
                auto status = ControlTraceW(Session, nullptr, &Properties.Info, EVENT_TRACE_CONTROL_STOP);
                if (status)
                {
                    Stage   = "stop session";
                    Failure = status;
                    if (Reader != INVALID_PROCESSTRACE_HANDLE)
                        CloseTrace(Reader);
                }
                if (Worker.joinable())
                    Worker.join();
                if (!status && Reader != INVALID_PROCESSTRACE_HANDLE)
                    CloseTrace(Reader);
                Session = 0;
            }
        }
        ~FileTrace() { Stop(); }
        void Finish()
        {
            Snapshot();
            Stop();
            std::map<std::wstring, std::wstring> drives;
            for (wchar_t drive = L'A'; drive <= L'Z'; ++drive)
            {
                std::wstring letter {drive, L':'};
                wchar_t      device[32768];
                if (QueryDosDeviceW(letter.c_str(), device, 32768))
                    drives[device] = letter;
            }
            for (const auto& item : Opening)
                Opened.insert(item.second);
            Opened.insert(Modules.begin(), Modules.end());
            for (auto& path : Opened)
            {

                bool mapped = false;
                for (auto& [device, drive] : drives)
                {
                    if (path.compare(0, device.size(), device) == 0 && path.size() > device.size() &&
                        path[device.size()] == L'\\')
                    {
                        Known.insert(drive + path.substr(device.size()));
                        mapped = true;
                        break;
                    }
                }
                if (!mapped)
                {
                    if (std::filesystem::path(path).is_absolute())
                        Known.insert(path);
                    else
                    {
                        Failure = ERROR_BAD_PATHNAME;
                        CORE_ERROR("Cannot resolve traced path {}", std::filesystem::path(path).u8string());
                    }
                }
            }
            for (const auto& file : Known)
                CORE_INFO("Player file {}", nlohmann::json(file.u8string()).dump());
            if (Processes.size() > 1)
                Failure = ERROR_BUSY;
            if (Failure || ReadFailure || !SawFile || Properties.Info.EventsLost || Properties.Info.RealTimeBuffersLost)
                CORE_ERROR("Incomplete Windows file trace at {} (error {}, lost {} events)",
                           Stage,
                           Failure ? Failure : ReadFailure,
                           Properties.Info.EventsLost);
            else
                CORE_INFO("Player file trace complete");
        }
    };
} // namespace Kans::Player
