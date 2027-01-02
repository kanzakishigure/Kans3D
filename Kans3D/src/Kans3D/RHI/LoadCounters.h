#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <atomic>
#include <cstdint>

namespace Kans::RenderHardware
{
    struct LoadCounters
    {
        static KANS_API std::atomic<uint64_t> Queued, Finished, Uploaded;
    };
}
