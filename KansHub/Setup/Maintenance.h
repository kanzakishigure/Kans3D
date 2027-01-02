#pragma once
#include <atomic>
#include <fstream>
#include <future>
#include <mutex>
#include "Engines/Hub.h"
namespace Kans::Hub::Setup
{
    struct Maintenance
    {
        BundleInstall       Bundle;
        uint64_t            StubSize = 0;
        fs::path            Home, Source, Folder;
        std::string         Engine, Mode, Previous;
        bool                Existing = false;
        bool                Quiet = false, ManageHub = false, Older = false, AllowOlder = false, Online = false;
        Names               Components;
        std::optional<bool> Desktop;
        std::ofstream       Log;
        std::atomic<bool>   Cancel {false};
        std::mutex          Guard;
        Progress            Status;
        int                 Result     = int(Code::Cancelled);
        bool                Confirming = false, Foreign = false;
        bool                ConfirmPause = false, AllowPause = false;
        std::future<void>   Work; // Join before destroying the progress and cancellation state.
        bool                CanCancel() const { return Status.Stage != "commit" && Status.Stage != "remove"; }
        int                 ExitCode()
        {
            if (Log.is_open())
                Log.close();
            return Log.fail() ? int(Code::Io) : Result;
        }
        void Finish();
        void Parse(const Names& args);
        void Prepare(const fs::path& setup, const fs::path& resources);
        void Run(const Callback& report = {});
        void WriteLog(const std::string& text)
        {
            if (Log.is_open())
                Log << text << std::endl;
        }
    };
    int  Start(const fs::path& setup, const fs::path& resources, const Names& args);
    void Launch(const fs::path& program, const std::wstring& args);
} // namespace Kans::Hub::Setup
