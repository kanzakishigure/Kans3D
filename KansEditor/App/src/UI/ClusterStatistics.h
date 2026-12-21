#pragma once
#include "PropertyGrid.h"
#include "Kans3D/Renderer/RenderStatistics.h"

namespace Kans
{
    inline void DrawClusterStatistics(const ClusterStatistics& clusters)
    {
        if (PropertyGrid::BeginGroup("Cluster culling"))
        {
            PropertyGrid::Text("Clusters tested", std::to_string(clusters.Tested));
            PropertyGrid::Text("Frustum culled", std::to_string(clusters.Frustum));
            PropertyGrid::Text("Backface culled", std::to_string(clusters.Backface));
            PropertyGrid::Text("Clusters occluded", std::to_string(clusters.Occluded));
            PropertyGrid::Text("Clusters drawn", std::to_string(clusters.Drawn));
            PropertyGrid::Text("Cluster triangles", std::to_string(clusters.Triangles));
            PropertyGrid::Text("Cluster overflow", std::to_string(clusters.Overflow));
            PropertyGrid::EndGroup();
        }
    }
}
