#pragma once
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#endif
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <thread>
#include "Hub.h"

namespace Kans::Hub
{
    class Server
    {
#ifdef _WIN32
        using Socket                  = SOCKET;
        static constexpr auto Invalid = INVALID_SOCKET;
        static void           Close(Socket handle) { closesocket(handle); }
#else
        using Socket                  = int;
        static constexpr auto Invalid = -1;
        static void           Close(Socket handle) { close(handle); }
#endif
        Socket                             Listener = Invalid;
        std::thread                        Worker;
        std::mutex                         Mutex;
        std::map<std::string, std::string> Files;
        std::atomic<bool>                  Stop {false};

        static void Send(Socket socket, const std::string& bytes)
        {
            size_t sent = 0;
            while (sent < bytes.size())
            {
#ifdef _WIN32
                auto count = send(socket, bytes.data() + sent, int(bytes.size() - sent), 0);
#else
                auto count = send(socket, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
#endif
                if (count <= 0)
                    return;
                sent += count;
            }
        }

        void Hold(int point)
        {
            if (Stall.load() != point)
                return;
            Waiting = true;
            while (Stall.load() == point && !Stop)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            Waiting = false;
        }

        void Serve(Socket socket)
        {
            std::string request;
            char        buffer[4096];
            while (request.find("\r\n\r\n") == std::string::npos)
            {
                auto count = recv(socket, buffer, sizeof(buffer), 0);
                if (count <= 0)
                    return;
                request.append(buffer, count);
            }
            std::lock_guard<std::mutex> lock(Mutex);
            const auto                  file = request.substr(5, request.find(' ', 5) - 5);
            if (!Files.count(file))
            {
                Send(socket, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                return;
            }
            const auto& body   = Files.at(file);
            size_t      offset = 0;
            auto        range  = request.find("bytes=");
            std::string header = "HTTP/1.1 200 OK\r\n";
            if (range != std::string::npos)
            {
                ++Ranges;
                offset = std::stoull(request.substr(range + 6));
                if (offset >= body.size())
                    return;
                header = "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes " + std::to_string(offset) + "-" +
                         std::to_string(body.size() - 1) + "/" + std::to_string(body.size()) + "\r\n";
            }
            auto length = body.size() - offset;
            if (file == "core.zip")
                Hold(1);
            Send(socket, header + "Connection: close\r\nContent-Length: " + std::to_string(length) + "\r\n\r\n");
            if (file.find(".zip") != std::string::npos)
            {
                ++Parts;
                if (BreakOnce.exchange(false))
                    length /= 2;
            }
            if (file == "core.zip" && Stall.load() == 2 && length > 65536)
            {
                Send(socket, body.substr(offset, 65536));
                Hold(2);
                offset += 65536;
                length -= 65536;
            }
            if (file == "core.zip" && Paced)
            {
                constexpr size_t chunk = 64 * 1024;
                while (length > chunk && !Stop)
                {
                    Send(socket, body.substr(offset, chunk));
                    offset += chunk;
                    length -= chunk;
                    std::this_thread::sleep_for(std::chrono::milliseconds(60));
                }
                // Also force a wait callback on WinHTTP, which polls only after 100 ms of silence.
                std::this_thread::sleep_for(std::chrono::milliseconds(350));
            }
            Send(socket, body.substr(offset, length));
        }

    public:
        std::string       Base;
        std::atomic<int>  Ranges {0}, Parts {0};
        std::atomic<bool> BreakOnce {false};
        std::atomic<bool> Paced {false};

        std::atomic<int>  Stall {0};
        std::atomic<bool> Waiting {false};
        Server()
        {
#ifdef _WIN32
            WSADATA state {};
            if (WSAStartup(MAKEWORD(2, 2), &state))
                throw std::runtime_error("Cannot start Winsock");
#endif
            Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            sockaddr_in address {};
            address.sin_family      = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
#ifdef _WIN32
            int size = sizeof(address);
#else
            socklen_t size = sizeof(address);
#endif
            auto* endpoint = reinterpret_cast<sockaddr*>(&address);
            if (Listener == Invalid || bind(Listener, endpoint, size) != 0 ||
                getsockname(Listener, endpoint, &size) != 0 || listen(Listener, 8) != 0)
                throw std::runtime_error("Cannot listen on loopback");
            Base   = "http://127.0.0.1:" + std::to_string(ntohs(address.sin_port));
            Worker = std::thread([this] {
                while (!Stop)
                {
                    Socket client = accept(Listener, nullptr, nullptr);
                    if (client == Invalid)
                        return;
                    Serve(client);
                    Close(client);
                }
            });
        }

        void Set(const std::string& name, const std::string& data)
        {
            std::lock_guard<std::mutex> lock(Mutex);
            Files[name] = data;
        }

        ~Server()
        {
            Stop = true;
            shutdown(Listener, 2);
            Close(Listener);
            Worker.join();
#ifdef _WIN32
            WSACleanup();
#endif
        }
    };
} // namespace Kans::Hub
