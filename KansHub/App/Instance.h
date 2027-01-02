#pragma once
#include <windows.h>
#include <memory>
#include "Engines/Hub.h"

namespace Kans::Hub
{
    class Instance
    {
    public:
        explicit Instance(const fs::path& program);
        ~Instance();
        bool         Activate(const Names& args);
        bool         Stop(bool pause);
        std::wstring Property;
        enum Request
        {
            Launch = 0x4b480101,
            StopIdle,
            PauseAndStop
        };
        enum Reply
        {
            Accepted = 1,
            Downloading
        };

    private:
        using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
        Handle       Gate {nullptr, CloseHandle};
        bool         Owned = false;
        fs::path     Program;
        std::wstring User;
        int          Send(Request request, std::string payload = {});
    };
} // namespace Kans::Hub
