#pragma once

#include "Kans3D/Core/Base/Api.h"

#include <cstdlib>
#include <new>

namespace Kans::Profiling
{
    KANS_API void ReportAllocation(void* ptr, size_t size);
    KANS_API void ReportDelete(void* ptr);

    template<class Allocate>
    void* ReplaceNew(size_t size, Allocate allocate)
    {
        const size_t bytes = size ? size : 1;
        for (;;)
        {
            if (void* ptr = allocate(bytes))
            {
                ReportAllocation(ptr, size);
                return ptr;
            }
            const auto handler = std::get_new_handler();
            if (!handler)
                throw std::bad_alloc();
            handler();
        }
    }
} // namespace Kans::Profiling
