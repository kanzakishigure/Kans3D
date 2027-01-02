#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <mutex>
#include "Kans3D/Core/ParallelFor.h"

namespace Kans
{
    inline constexpr unsigned ImportWorkerCount = 12;

    // Sidecars, picture builds and block compression share the same workers.
    // A nested job runs on the caller so it never waits for its own pool.
    KANS_API void RunImportJobs(size_t count, void* context, void (*job)(void*, size_t));
} // namespace Kans
