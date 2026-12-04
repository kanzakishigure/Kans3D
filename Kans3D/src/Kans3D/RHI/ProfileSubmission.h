#pragma once
#include "RHI.h"

namespace Kans
{
    class ParallelFor;
}

namespace Kans::RenderHardware
{
    inline constexpr unsigned MaxGraphRecordingWorkers = 8;

    // The device owner is parked until all callbacks finish. A worker may create and fill
    // its own command lists, read immutable resource descriptions, look up graphics pipelines,
    // and create regular bind groups over prepared resources. Graphics pipeline misses are
    // serialized. Retained objects must be safe to release on the worker if recording fails.
    // Prepare uniform/storage uploads on the owner before handing immutable ranges to workers.
    // CPU resource writes, readbacks, queries, submission,
    // presentation, and other device mutations belong to the owner.
    bool SupportsGraphRecording(const Device& device);
    void RecordGraphCommands(Device& device, unsigned worker, void* context, void (*record)(void*));

    // Keeps graph work ordered with regular submissions, deferring native submission inside a frame.
    void QueueGraphCommands(Device& device, const Handle<CommandList>& commands, const char* passName = nullptr);

    struct GraphCommandList
    {
        Handle<CommandList> Commands;
        const char*         Name;
        bool                EncodeOnWorker  = false;
        bool*               EncodedOnWorker = nullptr;
    };
    void QueueGraphCommands(Device& device, const std::vector<GraphCommandList>& passes, ParallelFor& workers);
}
