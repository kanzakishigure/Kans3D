#pragma once
#include "Kans3D/RHI/RHI.h"

namespace Kans
{
    class ViewTarget;
    // Borrowed GPU data for offline capture. No automatic readback or synchronization.
    struct ClusterInspection
    {
        RenderHardware::Handle<RenderHardware::Buffer> Commands, Indices;
        size_t Jobs = 0;
    };
    ClusterInspection InspectClusters(const ViewTarget&);
    void ResumeClusterHistory(ViewTarget&);
}
