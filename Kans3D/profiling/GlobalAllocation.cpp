#include "kspch.h"
#include "GlobalAllocation.h"
#include "Kans3D/Core/Debug/Profiler.h"

namespace Kans::Profiling
{
    // Tracy identifies a named pool by its address, including frees from a different module.
    static constexpr char CppPool[] = "C++";

    void ReportAllocation(void* ptr, size_t size)
    {
        if (!ProfilerMemoryPaused())
            KANS_PROFILE_ALLOC(ptr, size, CppPool);
    }

    void ReportDelete(void* ptr)
    {
        if (ptr && !ProfilerMemoryPaused())
            KANS_PROFILE_FREE(ptr, CppPool);
    }
} // namespace Kans::Profiling
