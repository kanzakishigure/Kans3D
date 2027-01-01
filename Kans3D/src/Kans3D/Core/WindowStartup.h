#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <chrono>
#include <future>
#include "Window.h"

namespace Kans
{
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
