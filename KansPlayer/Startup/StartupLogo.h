#pragma once
#include <atomic>
#include <chrono>
#include <thread>
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Platform/Windows/WindowsSplash.h"

namespace Kans::Player
{
    // Only this worker paints while the logo runs. Leave GLFW and message
    // dispatch on the window thread, including cancellation and the handoff.
    class StartupLogo
    {
        using Clock = std::chrono::steady_clock;
        std::thread       Worker;
        std::atomic<bool> Stop {false}, Done {false}, Repaint {false};
        Clock::time_point First {};
        Clock::duration   Longest {};
        int               LongestAfter = 0;
        WindowsSplash     Frame;
        std::string       Failure;

        // Default Sleep granularity can cost a whole frame on Windows. Request
        // precision only for this worker, leaving the system timer unchanged.
        struct FrameTimer
        {
            HANDLE Timer = CreateWaitableTimerExW(nullptr,
                                                  nullptr,
                                                  CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                  TIMER_MODIFY_STATE | SYNCHRONIZE);

            ~FrameTimer()
            {
                if (Timer)
                    CloseHandle(Timer);
            }

            void Wait(Clock::time_point deadline) const
            {
                if (!Timer)
                {
                    // Windows releases before 1803 do not offer high-resolution timers.
                    std::this_thread::sleep_until(deadline);
                    return;
                }
                LARGE_INTEGER due {};
                due.QuadPart =
                    std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - deadline).count() / 100;
                if (due.QuadPart < 0 && (!SetWaitableTimer(Timer, &due, 0, nullptr, nullptr, FALSE) ||
                                         WaitForSingleObject(Timer, INFINITE) != WAIT_OBJECT_0))
                    throw std::system_error(GetLastError(), std::system_category(), "Waiting for the next logo frame");
            }
        };

        void Animate(HWND window)
        {
            FrameTimer        timer;
            Clock::time_point previous {};
            int               displayed    = 0;
            int               previousTick = 0;
            if (!SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL))
                CORE_WARN("Cannot raise logo presentation priority (Windows error {})", GetLastError());
            while (!Stop)
            {
                RECT client {};
                if (!GetClientRect(window, &client))
                    throw std::system_error(GetLastError(), std::system_category(), "Reading the game window size");
                if (IsIconic(window) || !client.right || !client.bottom)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(12));
                    continue;
                }
                const auto now     = Clock::now();
                const auto elapsed = First == Clock::time_point {} ? Clock::duration {} : now - First;
                const auto size    = glm::ivec2(client.right, client.bottom);
                Frame.Scale        = GetDpiForWindow(window) / 96.f;
                using Tick         = std::chrono::duration<int, std::ratio<1, 60>>;
                const int tick     = std::chrono::round<Tick>(elapsed).count();
                const int number   = (std::min)(80, tick + 1);
                // Frame 80 and later are identical. Keep the last DIB on screen
                // until the picture handoff, repainting only on exposure or resize.
                const bool changed = displayed != number || Frame.Size != size;
                if (Repaint.exchange(false) || changed)
                {
                    if (changed)
                        Frame.RenderLogo(size, float(number));
                    if (Stop)
                        return;
                    auto dc = GetDC(window);
                    if (!dc)
                        throw std::system_error(GetLastError(), std::system_category(), "Drawing the engine logo");
                    Frame.Paint(dc);
                    GdiFlush();
                    ReleaseDC(window, dc);
                    const auto painted = Clock::now();
                    if (First == Clock::time_point {})
                        First = painted;
                    else if (changed && painted - previous > Longest)
                    {
                        Longest      = painted - previous;
                        LongestAfter = previousTick;
                    }
                    previousTick = tick;
                    previous     = painted;
                    displayed    = number;
                }
                if (elapsed >= std::chrono::seconds(2))
                    return;
                // Use absolute deadlines so that drawing never adds to the two seconds.
                timer.Wait(First + std::chrono::duration_cast<Clock::duration>(Tick(tick + 1)));
            }
        }

    public:
        ~StartupLogo() { Cancel(); }

        void Start(HWND window)
        {
            Worker = std::thread([this, window] {
                try
                {
                    Animate(window);
                }
                catch (const std::exception& error)
                {
                    Failure = error.what();
                }
                Done = true;
                if (!Stop)
                    InvalidateRect(window, nullptr, FALSE);
            });
        }

        bool Active() const { return Worker.joinable(); }

        void RequestPaint() { Repaint = true; }

        void RequestStop() { Stop = true; }

        void Cancel()
        {
            Stop = true;
            if (Active())
                Worker.join();
        }

        bool Complete(WindowsSplash& splash, Clock::time_point start)
        {
            if (!Active() || !Done)
                return false;
            Worker.join();
            if (Stop)
                return false;
            if (!Failure.empty())
            {
                CORE_WARN("Cannot show the engine logo. {}", Failure);
                splash.Settings.EngineLogo = false;
            }
            else
            {
                CORE_INFO("Engine logo first frame in {} ms, longest gap {} ms after frame {}",
                          std::chrono::duration<double, std::milli>(First - start).count(),
                          std::chrono::duration<double, std::milli>(Longest).count(),
                          LongestAfter + 1);
                if (splash.Picture.Pixels.empty())
                {
                    splash.Size   = Frame.Size;
                    splash.Scale  = Frame.Scale;
                    splash.Pixels = std::move(Frame.Pixels);
                    splash.Logo   = std::move(Frame.Logo);
                }
            }
            Frame = {};
            return true;
        }
    };
} // namespace Kans::Player
