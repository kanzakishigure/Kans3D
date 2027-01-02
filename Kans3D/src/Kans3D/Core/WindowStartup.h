#pragma once
#include <chrono>
#include <future>
#include "Kans3D/Core/Base/Api.h"
#include "Window.h"

namespace Kans
{
    struct OpeningCancelled
    {};

    // Device operations stay on the window thread. Yield between first-frame stages,
    // including nested camera passes, only while the player is preparing its scene.
    class StartupEvents
    {
        static KANS_API Window*& Active();
        Window*                  Previous = Active();

    public:
        explicit StartupEvents(Window* window) { Active() = window; }
        ~StartupEvents() { Active() = Previous; }
        StartupEvents(const StartupEvents&)            = delete;
        StartupEvents& operator=(const StartupEvents&) = delete;

        static Window* Current() { return Active(); }
        static void    Poll()
        {
            if (Active())
                Active()->ProcessEvents();
        }
    };

    // A renderer-owned splash needs a full application frame between polls.
    // The first poll launches the CPU work. Only the window thread consumes it.
    template<class Result>
    class StartupTask
    {
        std::future<Result>      Work;
        std::shared_future<void> Prerequisite;

    public:
        StartupTask() = default;
        explicit StartupTask(std::shared_future<void> prerequisite) : Prerequisite(std::move(prerequisite)) {}

        bool   Pending() const { return Work.valid(); }
        Result Finish() { return Work.get(); }

        template<class Function>
        bool Poll(Function start, Result& result)
        {
            if (!Pending())
                Work = std::async(std::launch::async,
                                  [ready = std::move(Prerequisite), start = std::move(start)]() mutable {
                                      if (ready.valid())
                                          ready.get();
                                      return start();
                                  });
            if (Work.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return false;
            result = Finish();
            return true;
        }
    };

    // Only the window thread may dispatch events. The worker completes (including
    // on close) before anything captured by the task can be released.
    template<class Work>
    auto RunStartupWork(Window* window, Work work)
    {
        if (!window)
            return work();
        auto pending = std::async(std::launch::async, std::move(work));
        while (pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            window->WaitEvents(.008);
        window->ProcessEvents();
        return pending.get();
    }
} // namespace Kans
