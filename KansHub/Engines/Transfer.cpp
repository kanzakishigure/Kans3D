#include <chrono>
#include <fstream>
#include "Internal.h"
#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#else
#include <curl/curl.h>
#endif

namespace Kans::Hub
{
    void Notify(const Callback& report, const Progress& progress)
    {
        if (!report)
            return;
        switch (report(progress))
        {
            case Action::Cancel:
                throw Error(Code::Cancelled, "Cancelled during " + progress.Stage);
            case Action::Pause:
                throw Error(Code::Paused, "Paused during " + progress.Stage);
            case Action::Continue:
                return;
        }
    }

    namespace
    {
        using Sink             = std::function<void(const char*, size_t)>;
        using Poll             = std::function<void()>;
        using Clock            = std::chrono::steady_clock;
        constexpr size_t Block = 64 * 1024;
        struct RangeUnsupported : Error
        {
            explicit RangeUnsupported(const std::string& url) : Error(Code::Network, "Cannot resume from " + url) {}
        };

#ifdef _WIN32
        using Http = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
        void Check(bool ok, const std::string& url)
        {
            if (!ok)
                throw Error(Code::Network, "WinHTTP error " + std::to_string(GetLastError()) + " for " + url);
        }

        // WinHTTP can still be writing to the read buffer after cancellation.
        // The final HANDLE_CLOSING callback owns its lifetime until then.
        struct Pending
        {
            HANDLE                  Ready   = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            DWORD                   Failure = 0, Count = 0;
            std::array<char, Block> Buffer;
            ~Pending()
            {
                if (Ready)
                    CloseHandle(Ready);
            }

            static void CALLBACK Complete(HINTERNET, DWORD_PTR context, DWORD status, void* info, DWORD length)
            {
                auto* state = reinterpret_cast<Pending*>(context);
                if (!state)
                    return;
                switch (status)
                {
                    case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
                        delete state;
                        return;
                    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
                        state->Failure = static_cast<WINHTTP_ASYNC_RESULT*>(info)->dwError;
                        break;
                    case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
                        state->Count = length;
                        break;
                    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
                    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
                        break;
                    default:
                        return;
                }
                SetEvent(state->Ready);
            }

            void Wait(const Poll& poll, const std::string& url)
            {
                DWORD status;
                while ((status = WaitForSingleObject(Ready, 100)) == WAIT_TIMEOUT)
                    poll();
                Check(status == WAIT_OBJECT_0, url);
                if (Failure)
                {
                    poll();
                    throw Error(Code::Network, "WinHTTP error " + std::to_string(Failure) + " for " + url);
                }
            }
        };

        void Request(const std::string& url, uint64_t offset, const Poll& poll, const Sink& sink)
        {
            auto           wide = fs::u8path(url).wstring();
            URL_COMPONENTS parts {};
            parts.dwStructSize     = sizeof(parts);
            parts.dwHostNameLength = parts.dwUrlPathLength = DWORD(-1);
            Check(WinHttpCrackUrl(wide.c_str(), 0, 0, &parts) != 0, url);
            std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
            std::wstring target(parts.lpszUrlPath, parts.dwUrlPathLength);
            Http         session(
                WinHttpOpen(L"KansHub/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, WINHTTP_FLAG_ASYNC),
                WinHttpCloseHandle);
            Check(bool(session), url);
            Http connection(WinHttpConnect(session.get(), host.c_str(), parts.nPort, 0), WinHttpCloseHandle);
            Check(bool(connection), url);
            Http request(WinHttpOpenRequest(connection.get(),
                                            L"GET",
                                            target.c_str(),
                                            nullptr,
                                            nullptr,
                                            nullptr,
                                            parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0),
                         WinHttpCloseHandle);
            Check(bool(request), url);
            auto state = std::make_unique<Pending>();
            Check(state->Ready != nullptr, url);
            auto context = reinterpret_cast<DWORD_PTR>(state.get());
            Check(WinHttpSetOption(request.get(), WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)) != 0, url);
            Check(WinHttpSetStatusCallback(request.get(),
                                           Pending::Complete,
                                           WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES,
                                           0) != WINHTTP_INVALID_STATUS_CALLBACK,
                  url);
            auto*      pending = state.release();
            const auto range   = L"Range: bytes=" + std::to_wstring(offset) + L"-\r\n";
            Check(WinHttpSendRequest(request.get(),
                                     offset ? range.c_str() : nullptr,
                                     offset ? DWORD(range.size()) : 0,
                                     nullptr,
                                     0,
                                     0,
                                     context) != 0,
                  url);
            pending->Wait(poll, url);
            Check(WinHttpReceiveResponse(request.get(), nullptr) != 0, url);
            pending->Wait(poll, url);
            DWORD status = 0, length = sizeof(status);
            Check(WinHttpQueryHeaders(request.get(),
                                      WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                      nullptr,
                                      &status,
                                      &length,
                                      nullptr) != 0,
                  url);
            if (offset && (status == 200 || status == 416))
                throw RangeUnsupported(url);
            if (status != (offset ? 206u : 200u))
                throw Error(Code::Network, "HTTP " + std::to_string(status) + " for " + url);
            if (offset)
            {
                wchar_t value[128] {};
                length = sizeof(value);
                Check(WinHttpQueryHeaders(
                          request.get(), WINHTTP_QUERY_CONTENT_RANGE, nullptr, value, &length, nullptr) != 0,
                      url);
                if (std::wstring(value).rfind(L"bytes " + std::to_wstring(offset) + L"-", 0) != 0)
                    throw Error(Code::Network, "Wrong byte range from " + url);
            }
            for (;;)
            {
                Check(WinHttpReadData(request.get(), pending->Buffer.data(), DWORD(Block), nullptr) != 0, url);
                pending->Wait(poll, url);
                if (!pending->Count)
                    return;
                sink(pending->Buffer.data(), pending->Count);
            }
        }
#else
        void Request(const std::string& url, uint64_t offset, const Poll& poll, const Sink& sink)
        {
            static const auto                                   init = curl_global_init(CURL_GLOBAL_DEFAULT);
            std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle(curl_easy_init(), curl_easy_cleanup);
            if (init != CURLE_OK || !handle)
                throw Error(Code::Network, "Cannot start curl");
            struct Context
            {
                const Sink&        Write;
                std::exception_ptr Failure;
            } context {sink, {}};
            auto set = [&](CURLoption option, auto value) {
                auto code = curl_easy_setopt(handle.get(), option, value);
                if (code != CURLE_OK)
                    throw Error(Code::Network, curl_easy_strerror(code));
            };
            set(CURLOPT_URL, url.c_str());
            set(CURLOPT_FOLLOWLOCATION, 1L);
            set(CURLOPT_REDIR_PROTOCOLS, long(CURLPROTO_HTTPS));
            set(CURLOPT_FAILONERROR, 1L);
            set(CURLOPT_NOSIGNAL, 1L);
            set(CURLOPT_LOW_SPEED_LIMIT, 1L);
            set(CURLOPT_LOW_SPEED_TIME, 60L);
            set(CURLOPT_RESUME_FROM_LARGE, curl_off_t(offset));
            set(CURLOPT_WRITEDATA, &context);
            set(
                CURLOPT_WRITEFUNCTION, +[](char* bytes, size_t size, size_t count, void* opaque) -> size_t {
                    auto& state = *static_cast<Context*>(opaque);
                    try
                    {
                        state.Write(bytes, size * count);
                        return size * count;
                    }
                    catch (...)
                    {
                        state.Failure = std::current_exception();
                        return 0;
                    }
                });
            std::unique_ptr<CURLM, decltype(&curl_multi_cleanup)> multi(curl_multi_init(), curl_multi_cleanup);
            if (!multi)
                throw Error(Code::Network, "Cannot start curl transfer");
            auto check = [](CURLMcode code) {
                if (code != CURLM_OK)
                    throw Error(Code::Network, curl_multi_strerror(code));
            };
            check(curl_multi_add_handle(multi.get(), handle.get()));
            struct Detach
            {
                CURLM* Multi;
                CURL*  Easy;
                ~Detach() { curl_multi_remove_handle(Multi, Easy); }
            } detach {multi.get(), handle.get()};
            int running = 0;
            check(curl_multi_perform(multi.get(), &running));
            while (running)
            {
                check(curl_multi_poll(multi.get(), nullptr, 0, 100, nullptr));
                poll();
                check(curl_multi_perform(multi.get(), &running));
            }
            int   remaining = 0;
            auto* message   = curl_multi_info_read(multi.get(), &remaining);
            if (!message || message->msg != CURLMSG_DONE)
                throw Error(Code::Network, "Missing transfer result for " + url);
            auto result = message->data.result;
            if (context.Failure)
                std::rethrow_exception(context.Failure);
            long status = 0;
            curl_easy_getinfo(handle.get(), CURLINFO_RESPONSE_CODE, &status);
            if (offset && (result == CURLE_RANGE_ERROR || status == 200 || status == 416))
                throw RangeUnsupported(url);
            if (result != CURLE_OK || status != (offset ? 206 : 200))
                throw Error(Code::Network, url + ": HTTP " + std::to_string(status) + " " + curl_easy_strerror(result));
        }
#endif
        void HashPrefix(ContentHasher& hash, const fs::path& file, uint64_t size, const Callback& report)
        {
            std::ifstream input(file, std::ios::binary);
            if (!input)
                throw Error(Code::Io, "Cannot open " + file.u8string());
            std::array<char, Block> buffer;
            uint64_t                done = 0;
            while (done < size)
            {
                const size_t count = size - done < Block ? size_t(size - done) : Block;
                if (!input.read(buffer.data(), count))
                    throw Error(Code::Io, "Cannot read " + file.u8string());
                hash.Update(buffer.data(), count);
                done += count;
                Notify(report, {"verify", file.u8string(), done, size});
            }
        }
    } // namespace

    std::string HashFile(const fs::path& file, const Callback& report)
    {
        ContentHasher hash;
        HashPrefix(hash, file, fs::file_size(file), report);
        return hash.Finish();
    }

    std::string Fetch(const std::string& url, const Callback& report)
    {
        for (int attempt = 0;; ++attempt)
        {
            try
            {
                std::string data;
                Notify(report, {"catalog", url});
                Request(
                    url,
                    0,
                    [&] { Notify(report, {"catalog", url, data.size()}); },
                    [&](const char* bytes, size_t count) {
                        if (data.size() + count > 64 * 1024 * 1024)
                            throw Error(Code::Invalid, "Catalog exceeds 64 MiB");
                        data.append(bytes, count);
                        Notify(report, {"catalog", url, data.size()});
                    });
                return data;
            }
            catch (const Error& error)
            {
                if (error.Reason != Code::Network || attempt >= 2)
                    throw;
            }
        }
    }

    void Download(const Json& part, const std::string& url, const fs::path& path, const Callback& report)
    {
        const auto size     = part.at("size").get<uint64_t>();
        const auto expected = part.at("sha256").get<std::string>();
        for (int attempt = 0;; ++attempt)
        {
            auto offset = fs::exists(path) ? fs::file_size(path) : 0;
            if (offset > size)
            {
                fs::remove(path);
                offset = 0;
            }
            ContentHasher hash;
            if (offset)
                HashPrefix(hash, path, offset, report);
            auto done = offset;
            if (done < size)
            {
                Notify(report, {"download", url, done, size});
                try
                {
                    std::ofstream output(path, std::ios::binary | std::ios::app);
                    if (!output)
                        throw Error(Code::Io, "Cannot write " + path.u8string());
                    const auto start       = Clock::now();
                    const auto reportSpeed = [&] {
                        const auto elapsed = std::chrono::duration<double>(Clock::now() - start).count();
                        const auto speed   = elapsed > 0 ? uint64_t((done - offset) / elapsed) : 0;
                        Notify(report, {"download", url, done, size, speed});
                    };
                    Request(url, offset, reportSpeed, [&](const char* bytes, size_t count) {
                        if (count > size - done)
                            throw Error(Code::Network, "File exceeds signed size at " + url);
                        if (!output.write(bytes, count))
                            throw Error(Code::Io, "Cannot write " + path.u8string());
                        hash.Update(bytes, count);
                        done += count;
                        reportSpeed();
                    });
                    output.close();
                    if (!output)
                        throw Error(Code::Io, "Cannot finish " + path.u8string());
                    if (done != size)
                        throw Error(Code::Network, "Incomplete response from " + url);
                }
                catch (const Error& error)
                {
                    if (error.Reason != Code::Network || attempt >= 2)
                        throw;
                    if (dynamic_cast<const RangeUnsupported*>(&error))
                        fs::remove(path);
                    continue;
                }
            }
            Notify(report, {"verify", url, done, size});
            if (hash.Finish() == expected)
                return;
            fs::remove(path);
            if (attempt >= 2)
                throw Error(Code::Invalid, "SHA-256 mismatch for " + url);
        }
    }
} // namespace Kans::Hub
