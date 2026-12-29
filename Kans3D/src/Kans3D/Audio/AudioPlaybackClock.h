#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>

namespace Kans
{
    struct AudioPlaybackClock
    {
        using Clock = std::chrono::steady_clock;
        std::atomic<uint64_t> Sequence {0}, MixedFrame {0}, FrameCount {0};
        std::atomic<int64_t>  Ticks {0};
        double                PlaybackFrames = 0;

        void Publish(uint64_t mixed, uint64_t count)
        {
            ++Sequence;
            MixedFrame.store(mixed);
            FrameCount.store(count);
            Ticks.store(Clock::now().time_since_epoch().count());
            ++Sequence;
        }

        double Read(uint64_t latency, uint32_t rate)
        {
            // The main thread reads this before it pumps window events. A preempted
            // mixer must never hold up the frame or expose a partial timestamp.
            const auto sequence = Sequence.load();
            if (sequence % 2)
                return PlaybackFrames;
            const auto mixed = MixedFrame.load();
            const auto count = FrameCount.load();
            const auto ticks = Ticks.load();
            if (sequence != Sequence.load())
                return PlaybackFrames;
            const auto   last    = Clock::time_point(Clock::duration(ticks));
            const double elapsed = std::chrono::duration<double>(Clock::now() - last).count() * rate;
            const auto   heard   = static_cast<double>(mixed) - latency + std::clamp(elapsed, 0.0, double(count));
            PlaybackFrames       = std::clamp(heard, PlaybackFrames, static_cast<double>(mixed));
            return PlaybackFrames;
        }

        void Reset()
        {
            Sequence.store(0);
            MixedFrame.store(0);
            FrameCount.store(0);
            Ticks.store(0);
            PlaybackFrames = 0;
        }
    };
} // namespace Kans
