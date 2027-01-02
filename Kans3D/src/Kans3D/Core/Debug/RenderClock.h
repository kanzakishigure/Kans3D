#pragma once
#include <chrono>

namespace Kans
{
    inline double RenderClockMilliseconds()
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
} // namespace Kans
