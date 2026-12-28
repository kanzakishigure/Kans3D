#pragma once
#include <mutex>
#include "Kans3D/Core/ParallelFor.h"

namespace Kans
{
    inline constexpr unsigned ImportWorkerCount = 12;

    // Sidecars, picture builds and block compression share the same workers.
    // A nested job runs on the caller so it never waits for its own pool.
    inline void RunImportJobs(size_t count, void* context, void (*job)(void*, size_t))
    {
        if (count < 2)
        {
            if (count)
                job(context, 0);
            return;
        }
        static ParallelFor workers(ImportWorkerCount);
        static std::mutex  dispatch;
        std::unique_lock   lock(dispatch, std::try_to_lock);
        if (lock)
            workers.Run(count, context, job);
        else
            for (size_t i = 0; i < count; ++i)
                job(context, i);
    }
} // namespace Kans
