#pragma once
#include <atomic>
#include <cstdint>

namespace Kans::RenderHardware
{
    struct LoadCounters
    {
        inline static std::atomic<uint64_t> Queued {}, Finished {}, Uploaded {};
    };
}
