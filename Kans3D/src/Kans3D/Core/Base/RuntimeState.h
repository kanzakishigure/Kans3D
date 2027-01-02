#pragma once
#include <map>
#include <memory>
#include <thread>
#include "Kans3D/Core/ParallelFor.h"
#include "Api.h"

namespace Kans
{
    // One per host executable. Its destructor runs before the profiler shuts down.
    struct RuntimeWorkerLifetime
    {
        KANS_API RuntimeWorkerLifetime();
        KANS_API ~RuntimeWorkerLifetime();
    };

    struct RuntimeWorkers
    {
        KANS_PROFILE_LOCKABLE(std::mutex, ModelImport, "Model importer");
        std::mutex                   Dispatch;
        std::unique_ptr<ParallelFor> Imports;
        std::mutex                                              RecordingMutex;
        std::map<std::thread::id, std::unique_ptr<ParallelFor>> Recording;
    };

    RuntimeWorkers&               SharedWorkers();
    std::unique_ptr<ParallelFor>& RecordingWorkers();
} // namespace Kans
