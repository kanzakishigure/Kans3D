#pragma once
#include "UI/Fields/PropertyGrid.h"
#include "Kans3D/Renderer/View/RenderView.h"

namespace Kans
{
    inline void DrawShadowClusterStatistics(const SceneRenderStats& stats)
    {
        if (PropertyGrid::BeginGroup("Shadow clusters"))
        {
            PropertyGrid::Text("Counts", "Tested / frustum / cone / drawn");
            auto row = [](const char* label, const SceneRenderStats::ShadowWork& work) {
                const auto& counts = work.Counts;
                PropertyGrid::Text(label, std::to_string(counts.Tested) + " / " + std::to_string(counts.Frustum) +
                                          " / " + std::to_string(counts.Backface) + " / " + std::to_string(counts.Drawn));
            };
            row("Cascades", stats.Cascades);
            row("Spot atlas", stats.Spots);
            row("Point faces", stats.PointFaces);
            PropertyGrid::Text("Dispatches", std::to_string(stats.Cascades.Dispatches + stats.Spots.Dispatches +
                                                            stats.PointFaces.Dispatches));
            auto status = [](const char* label, const SceneRenderStats::ShadowWork& work, const char* policy) {
                std::string value = work.Runs ? std::to_string(work.Runs) + " ran" : "Inactive";
                if (work.Policy)
                    value = policy;
                PropertyGrid::Text(label, value);
                auto reason = [](const char* why, uint32_t number) {
                    if (number)
                        PropertyGrid::Text(why, std::to_string(number));
                };
                ImGui::PushID(label);
                reason("Cached", work.Cached);
                reason("Budget deferred", work.Deferred);
                reason("Below threshold", work.Sparse);
                reason("Low rejection", work.LowRejection);
                reason("Unsupported", work.Unsupported);
                ImGui::PopID();
            };
            status("Cascade runs", stats.Cascades, "Auto skips cascades");
            status("Spot runs", stats.Spots, "Auto skips spots");
            status("Point runs", stats.PointFaces, "");
            PropertyGrid::EndGroup();
        }
    }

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
