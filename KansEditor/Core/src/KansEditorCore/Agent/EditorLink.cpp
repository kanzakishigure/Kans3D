#include "EditorLink.h"
#include <algorithm>
#include <fstream>
#include <list>
#include <random>
#include <stdexcept>
#include <thread>
#include "Kans3D/Core/Engine.h"
#ifdef _WIN32
#include <Windows.h>
#include <sddl.h>
#else
#include <fcntl.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#endif

namespace Kans
{
    namespace
    {
        using Json             = nlohmann::json;
        using Clock            = EditorLink::Clock;
        namespace fs           = std::filesystem;
        constexpr size_t Limit = 1024 * 1024;
        fs::path         File(const fs::path& root) { return root / "Cache" / "editor-link.json"; }
        std::string      Secret()
        {
            std::random_device rng;
            std::string        value;
            for (int i = 0; i < 48; ++i)
                value += "0123456789abcdef"[rng() % 16];
            return value;
        }
#ifdef _WIN32
        using Handle         = HANDLE;
        const Handle Invalid = INVALID_HANDLE_VALUE;
        void         Close(Handle h)
        {
            if (h != Invalid)
                CloseHandle(h);
        }
        struct Security
        {
            SECURITY_ATTRIBUTES Attr {sizeof(SECURITY_ATTRIBUTES), nullptr, FALSE};
            Security()
            {
                HANDLE token;
                if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
                    throw std::runtime_error("Cannot identify editor user");
                DWORD size = 0;
                GetTokenInformation(token, TokenUser, nullptr, 0, &size);
                std::vector<unsigned char> buf(size);
                bool                       ok = GetTokenInformation(token, TokenUser, buf.data(), size, &size) != 0;
                CloseHandle(token);
                LPSTR sid = nullptr;
                if (!ok || !ConvertSidToStringSidA(reinterpret_cast<TOKEN_USER*>(buf.data())->User.Sid, &sid))
                    throw std::runtime_error("Cannot read editor SID");
                auto acl = std::string("D:P(A;;GA;;;") + sid + ")";
                LocalFree(sid);
                if (!ConvertStringSecurityDescriptorToSecurityDescriptorA(
                        acl.c_str(), SDDL_REVISION_1, &Attr.lpSecurityDescriptor, nullptr))
                    throw std::runtime_error("Cannot secure editor link");
            }
            ~Security() { LocalFree(Attr.lpSecurityDescriptor); }
        };
        Handle Listen(const std::string& address)
        {
            Security sec;
            return CreateNamedPipeA(address.c_str(),
                                    PIPE_ACCESS_DUPLEX,
                                    PIPE_TYPE_BYTE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                    32,
                                    65536,
                                    65536,
                                    0,
                                    &sec.Attr);
        }
        Handle Connect(const std::string& address)
        {
            if (address.rfind(R"(\\.\pipe\Kans-)", 0) != 0)
                return Invalid;
            auto h = CreateFileA(address.c_str(),
                                 GENERIC_READ | GENERIC_WRITE,
                                 0,
                                 nullptr,
                                 OPEN_EXISTING,
                                 FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                                 nullptr);
            if (h == Invalid && GetLastError() == ERROR_PIPE_BUSY)
            {
                WaitNamedPipeA(address.c_str(), 2000);
                h = CreateFileA(address.c_str(),
                                GENERIC_READ | GENERIC_WRITE,
                                0,
                                nullptr,
                                OPEN_EXISTING,
                                FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                                nullptr);
                if (h == Invalid)
                    throw std::runtime_error("Editor busy");
            }
            if (h == Invalid && GetLastError() != ERROR_FILE_NOT_FOUND)
                throw std::runtime_error("Cannot open editor pipe (Windows error " + std::to_string(GetLastError()) +
                                         ")");
            DWORD mode = PIPE_WAIT;
            if (h != Invalid && !SetNamedPipeHandleState(h, &mode, nullptr, nullptr))
            {
                Close(h);
                throw std::runtime_error("Cannot enable bounded editor calls");
            }
            return h;
        }
        int Transfer(Handle h, char* data, size_t length, bool writing)
        {
            DWORD count = 0;
            if (writing ? WriteFile(h, data, DWORD(length), &count, nullptr) :
                          ReadFile(h, data, DWORD(length), &count, nullptr))
                return int(count);
            return !writing && GetLastError() == ERROR_NO_DATA ? 0 : -1;
        }
        void Publish(const fs::path& path, const std::string& value)
        {
            Security sec;
            auto     temp = path;
            temp += Secret();
            auto h = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, &sec.Attr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == Invalid)
                throw std::runtime_error("Cannot create editor discovery file");
            int n = Transfer(h, const_cast<char*>(value.data()), value.size(), true);
            Close(h);
            if (n != int(value.size()) || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
                throw std::runtime_error("Cannot publish editor link");
        }
#else
        using Handle             = int;
        constexpr Handle Invalid = -1;
        void             Close(int h)
        {
            if (h >= 0)
                close(h);
        }
        Handle Socket(const std::string& address, bool server)
        {
            sockaddr_un addr {};
            addr.sun_family = AF_UNIX;
            if (address.size() >= sizeof(addr.sun_path))
                return -1;
            address.copy(addr.sun_path, address.size());
            int h = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
            if (h < 0)
                return -1;
            auto p = reinterpret_cast<sockaddr*>(&addr);
            if (server ? (bind(h, p, sizeof(addr)) || chmod(address.c_str(), 0600) || listen(h, 32)) :
                         connect(h, p, sizeof(addr)))
            {
                const int code = errno;
                Close(h);
                if (!server && code != ENOENT && code != ECONNREFUSED)
                    throw std::runtime_error("Cannot open editor socket (errno " + std::to_string(code) + ")");
                return -1;
            }
            return h;
        }
        Handle Listen(const std::string& address) { return Socket(address, true); }
        Handle Connect(const std::string& address) { return Socket(address, false); }
        int    Transfer(int h, char* data, size_t length, bool writing)
        {
            auto count = writing ? send(h, data, length, MSG_NOSIGNAL) : recv(h, data, length, 0);
            if (count < 0 && (errno == EAGAIN || errno == EINTR))
                return 0;
            return count > 0 ? int(count) : -1;
        }
        void Publish(const fs::path& path, const std::string& value)
        {
            auto temp = path;
            temp += Secret();
            int h = open(temp.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
            if (h < 0)
                throw std::runtime_error("Cannot create discovery file");
            auto n = write(h, value.data(), value.size());
            Close(h);
            if (n != ssize_t(value.size()))
                throw std::runtime_error("Cannot publish editor link");
            fs::rename(temp, path);
        }
#endif
        Json Discover(const fs::path& file)
        {
            std::ifstream stream(file);
            std::string   data(4096, 0);
            stream.read(data.data(), data.size());
            data.resize(size_t(stream.gcount()));
            return Json::parse(data, nullptr, false);
        }
    } // namespace
    struct EditorLink::Impl
    {
        struct Peer
        {
            Handle                    Pipe = Invalid;
            Client                    User;
            std::string               In, Out;
            Clock::time_point         Since = Clock::now();
            uint64_t                  Order = 0;
            Json                      Request;
            std::function<void(Json)> Complete;
            ~Peer() { Close(Pipe); }
        };
        std::list<Peer> Peers;
        fs::path        Path;
        std::string     Token    = Secret(), Address;
        Handle          Listener = Invalid;
        uint64_t        Sequence = 0;
        ~Impl()
        {
            Close(Listener);
            std::error_code ec;
            auto            record = Discover(Path);
            if (record.is_object() && record["token"] == Token)
                fs::remove(Path, ec);
#ifndef _WIN32
            if (Listener != Invalid)
                unlink(Address.c_str());
#endif
        }
    };
    EditorLink::EditorLink(const fs::path& root, const fs::path& project) : Data(new Impl)
    {
        auto& d = *Data;
        d.Path  = File(root);
        fs::create_directories(d.Path.parent_path());
#ifdef _WIN32
        d.Address = R"(\\.\pipe\Kans-)" + Secret();
#else
        d.Address = "/tmp/Kans-" + Secret();
#endif
        d.Listener = Listen(d.Address);
        if (d.Listener == Invalid)
            throw std::runtime_error("Cannot listen for local tools");
        Json record = {{"address", d.Address}, {"token", d.Token}, {"engineVersion", EngineVersion}};
        if (!project.empty())
            record["project"] = fs::canonical(project).generic_u8string();
        Publish(d.Path, record.dump());
    }
    EditorLink::~EditorLink()
    {
        for (auto& peer : Data->Peers)
            if (peer.Complete)
                try
                {
                    peer.Complete({{"error", "Editor closed with a pending request"}});
                }
                catch (...)
                {}
    }
    std::vector<EditorLink::Client*> EditorLink::Clients()
    {
        std::vector<Client*> result;
        for (auto& p : Data->Peers)
            if (!p.User.Name.empty())
                result.push_back(&p.User);
        return result;
    }

    void EditorLink::SubmitLocal(std::string client, std::string op, Json args, std::function<void(Json)> complete)
    {
        auto& peers = Data->Peers;
        auto  it    = std::find_if(peers.begin(), peers.end(), [&](const auto& peer) {
            return peer.Pipe == Invalid && peer.User.Name == client;
        });
        if (it == peers.end())
            it = peers.emplace(peers.end());
        if (it->Order)
            throw std::runtime_error("Client already has a pending request");
        it->User.Name = std::move(client);
        it->Request   = {{"op", std::move(op)}, {"args", std::move(args)}, {"readOnly", false}};
        it->Complete  = std::move(complete);
        it->Since     = Clock::now();
        it->Order     = ++Data->Sequence;
    }

    std::string EditorLink::EncodeResult(const Json& result)
    {
        auto encoded = Json {{"result", result}}.dump();
        if (encoded.size() >= Limit)
            throw std::runtime_error("Editor response exceeds 1 MiB");
        return encoded;
    }

    void EditorLink::Pump(const Handler& handler)
    {
        auto& d   = *Data;
        auto  end = Clock::now() + std::chrono::milliseconds(2);
        if (d.Peers.size() < 24)
        {
#ifdef _WIN32
            if (d.Listener == Invalid)
                d.Listener = Listen(d.Address);
            if (d.Listener != Invalid)
                ConnectNamedPipe(d.Listener, nullptr);
            DWORD available = 0;
            if (d.Listener != Invalid && PeekNamedPipe(d.Listener, nullptr, 0, nullptr, &available, nullptr))
            {
                d.Peers.emplace_back().Pipe = d.Listener;
                d.Listener                  = Listen(d.Address);
            }
            else if (GetLastError() == ERROR_NO_DATA)
                DisconnectNamedPipe(d.Listener);
#else
            int next = accept4(d.Listener, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (next >= 0)
                d.Peers.emplace_back().Pipe = next;
#endif
        }
        auto poll = [&](Impl::Peer& p) {
            if (p.Pipe == Invalid)
                return true;
            if (!p.Out.empty())
            {
                int n = Transfer(p.Pipe, p.Out.data(), (std::min)(size_t(16384), p.Out.size()), true);
                if (n < 0)
                    return false;
                p.Out.erase(0, n);
                return true;
            }
            if (p.Order)
            {
#ifdef _WIN32
                DWORD remaining = 0;
                return PeekNamedPipe(p.Pipe, nullptr, 0, nullptr, &remaining, nullptr) != 0;
#else
                char probe;
                auto received = recv(p.Pipe, &probe, 1, MSG_PEEK);
                return received > 0 || (received < 0 && (errno == EAGAIN || errno == EINTR));
#endif
            }
            char buf[16384];
            int  n = Transfer(p.Pipe, buf, sizeof(buf), false);
            if (n < 0)
                return false;
            if (!n)
                return !p.User.Name.empty() || Clock::now() - p.Since < std::chrono::seconds(10);
            p.In.append(buf, n);
            if (p.In.size() > Limit)
                return false;
            if (p.In.back() != '\n')
                return true;
            auto request = Json::parse(
                p.In,
                [](int depth, Json::parse_event_t, const Json&) {
                    if (depth > 64)
                        throw std::runtime_error("Too deep");
                    return true;
                },
                false);
            p.In.clear();
            if (!request.is_object() || request["token"] != d.Token || !request["op"].is_string() ||
                !request["args"].is_object() || !request["name"].is_string() || !request["readOnly"].is_boolean())
                return false;
            if (p.User.Name.empty())
            {
                p.User.Name = request["name"].get<std::string>();
                if (p.User.Name.size() > 80 || p.User.Name.find_first_of("\n\r#") != std::string::npos ||
                    p.User.Name.find('\0') != std::string::npos)
                    p.User.Name = "Client";
            }
            if (p.User.Name.empty())
                p.User.Name = "Client";
            p.Order   = ++d.Sequence;
            p.Since   = Clock::now();
            p.Request = std::move(request);
            return true;
        };
        uint64_t deferred   = 0;
        auto     retryUntil = Clock::time_point {};
        while (Clock::now() < end)
        {
            d.Peers.remove_if([&](auto& p) {
                try
                {
                    return Clock::now() < end && !poll(p);
                }
                catch (...)
                {
                    return true;
                }
            });
            Impl::Peer* first = nullptr;
            for (auto& p : d.Peers)
                if (p.Order > deferred && (!first || first->Order > p.Order))
                    first = &p;
            if (!first)
            {
                if (Clock::now() >= retryUntil)
                    break;
                continue;
            }
            if (Clock::now() >= end)
                break;
            auto& p = *first;
            try
            {
                if (Stopped)
                    throw std::runtime_error("Editor tools stopped");
                auto& r        = p.Request;
                p.User.Request = p.Order;
                if (!p.User.Pending)
                    p.User.Pending = std::make_shared<Json>(Json::object());
                Client user    = p.User;
                if (r["readOnly"] == true)
                    user.Access = 0;
                user.FullAccess = user.Access && r.value("fullAccess", false);
                auto result     = r["op"] == "identify" ?
                                      Json::object() :
                                      handler(user, r["op"].get<std::string>(), r["args"], Clock::now() - p.Since);
                if (result.is_discarded())
                {
                    deferred = p.Order;
                    continue;
                }
                // A project inventory can exceed the interactive tools' reply budget.
                p.Out = r["op"] == "export_plan" ? Json {{"result", std::move(result)}}.dump() : EncodeResult(result);
            }
            catch (const std::exception& e)
            {
                p.Out = Json {{"error", std::string(e.what()).substr(0, 1024)}}.dump(
                    -1, ' ', false, Json::error_handler_t::replace);
            }
            p.Out += '\n';
            if (p.Complete)
            {
                auto done = std::move(p.Complete);
                done(Json::parse(p.Out));
                p.Out.clear();
            }
            p.Order        = 0;
            p.Request      = nullptr;
            p.User.Pending.reset();
            p.User.Request = 0;
            if (p.Pipe != Invalid)
            {
                if (!poll(p))
                    d.Peers.remove_if([first](auto& item) { return &item == first; });
                retryUntil = Clock::now() + std::chrono::microseconds(350);
            }
        }
    }
    struct EditorConnection::Impl
    {
        Handle      Pipe = Invalid;
        std::string Token;
        ~Impl() { Close(Pipe); }
    };
    EditorConnection::~EditorConnection() = default;
    EditorConnection::EditorConnection(const fs::path& root, bool required, const fs::path& project) : Data(new Impl)
    {
        auto record = Discover(File(root));
        if (record.is_discarded() && fs::exists(File(root)))
            throw std::runtime_error("Cannot read editor discovery file");
        if (record.is_object() && record["address"].is_string() && record["token"].is_string())
        {
            if (record.contains("engineVersion") && record.at("engineVersion") != EngineVersion)
                throw std::runtime_error("Use the KansCLI version that matches the open editor.");
            Data->Token = record["token"].get<std::string>();
            Data->Pipe  = Connect(record["address"].get<std::string>());
            if (Connected() && !project.empty() &&
                (!record.contains("project") ||
                 fs::u8path(record.at("project").get<std::string>()) != fs::canonical(project)))
                throw std::runtime_error("The editor has a different project open. Reopen " + project.u8string());
        }
        if (required && !Connected())
            throw std::runtime_error("Editor unavailable or stale discovery file");
    }
    bool EditorConnection::Connected() const { return Data->Pipe != Invalid; }
    Json
    EditorConnection::Call(std::string op, Json args, bool readOnly, bool fullAccess, const std::atomic<bool>* cancel)
    {
        std::string request = Json {{"name", Name},
                                    {"token", Data->Token},
                                    {"op", op},
                                    {"args", args},
                                    {"readOnly", readOnly},
                                    {"fullAccess", fullAccess}}
                                  .dump() +
                              "\n";
        if (request.size() > Limit)
            throw std::runtime_error("Editor request exceeds 1 MiB");
        // Asset requests can wait for imports to publish. Create and save also start an import.
        const bool exporting = op == "export" || op == "export_run";
        const int  seconds   = (op == "test_run" || op == "export_plan")                             ? 3600 :
                               op == "cs_run"                                                        ? 240 :
                               op.rfind("project.", 0) == 0                                          ? 180 :
                               (args.contains("asset") || (op == "create" && args.contains("path"))) ? 180 :
                               op == "assets_import" || op == "assets_list" || op == "place" || op == "render_frame" ||
                                    op == "script_build" ?
                                                                                                       180 :
                               op == "open" || op == "save" || op == "delete" || op == "batch" ? 65 :
                               op == "wait" || op == "watch"                                   ? 40 :
                               op == "capture" || op == "play_start"                           ? 30 :
                                                                                                 10;
        const auto deadline = Clock::now() + std::chrono::seconds(seconds);
        auto       transfer = [&](char* ptr, size_t length, bool writing) {
#ifndef _WIN32
            auto spinUntil = Clock::now() + std::chrono::microseconds(400);
#endif
            while ((exporting || Clock::now() < deadline) && !(cancel && *cancel))
            {
#ifdef _WIN32
                // One outstanding operation per connection. Wake on the reply instead of sleeping
                // through the editor's short window for processing a second request this frame.
                OVERLAPPED operation {};
                DWORD      count = 0;
                bool       done  = writing ? WriteFile(Data->Pipe, ptr, DWORD(length), &count, &operation) != 0 :
                                             ReadFile(Data->Pipe, ptr, DWORD(length), &count, &operation) != 0;
                if (!done && GetLastError() == ERROR_IO_PENDING)
                {
                    DWORD wait;
                    do
                    {
                        auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
                        wait           = !exporting && remaining <= 0 ?
                                             WAIT_TIMEOUT :
                                             WaitForSingleObject(Data->Pipe, exporting ? 50 : DWORD(remaining));
                    } while (exporting && wait == WAIT_TIMEOUT && !(cancel && *cancel));
                    if (wait != WAIT_OBJECT_0)
                    {
                        // The kernel must release the stack buffer before we leave this scope.
                        CancelIoEx(Data->Pipe, &operation);
                        GetOverlappedResult(Data->Pipe, &operation, &count, TRUE);
                        if (wait == WAIT_TIMEOUT)
                            break;
                    }
                    else
                        done = GetOverlappedResult(Data->Pipe, &operation, &count, FALSE) != 0;
                }
                int n = done && count ? int(count) : -1;
#else
                int n = Transfer(Data->Pipe, ptr, length, writing);
#endif
                if (n > 0)
                    return size_t(n);
                if (n < 0)
                {
                    Close(Data->Pipe);
                    Data->Pipe = Invalid;
                    throw std::runtime_error("Editor closed or rejected " + op);
                }
#ifndef _WIN32
                if (Clock::now() >= spinUntil)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                else
                    std::this_thread::yield();
#endif
            }
            Close(Data->Pipe);
            Data->Pipe = Invalid;
            if (cancel && *cancel)
                throw std::runtime_error("Export cancelled");
            throw std::runtime_error("Editor unresponsive during " + op + " after " + std::to_string(seconds) +
                                     " seconds. Check for a paused debugger or busy editor and reconnect.");
        };
        for (size_t offset = 0; offset < request.size();)
            offset += transfer(request.data() + offset, request.size() - offset, true);
        std::string response;
        while (response.empty() || response.back() != '\n')
        {
            char buf[16384];
            response.append(buf, transfer(buf, sizeof(buf), false));
            if (op != "export_plan" && response.size() > Limit)
                throw std::runtime_error("Editor response too large");
        }
        auto row = Json::parse(response);
        if (row.contains("error"))
            throw std::runtime_error(row.at("error").get<std::string>());
        return row.at("result");
    }
} // namespace Kans
