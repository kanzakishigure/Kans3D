#pragma once
#include "Kans3D/Renderer/Graph/RenderGraph.h"

namespace Kans
{
    struct PointLight;
    struct RenderFrame;

    struct ClusterLightStorage
    {
        struct UploadSlot
        {
            RenderHardware::Handle<RenderHardware::Buffer>    Buffer;
            RenderHardware::Handle<RenderHardware::BindGroup> Group;
        };
        RenderHardware::Handle<RenderHardware::Buffer>          BufferResource;
        RenderHardware::Handle<RenderHardware::ComputePipeline> Build;
        std::vector<UploadSlot>                                 Uploads;
    };

    struct ClusterPointLight
    {
        glm::vec4 PositionRange, Radiance, Specular, Scales;
    };

    ClusterPointLight                              PackClusterPointLight(const PointLight& light);
    RenderHardware::Handle<RenderHardware::Buffer> CreateEmptyClusterLights(RenderHardware::Device& device);
    void BuildClusterLights(RenderGraph& graph, RenderFrame& frame, bool contactShadows);
    void ReadClusterLights(RenderGraph& graph, const RenderFrame& frame, std::vector<GraphUse>& uses);
} // namespace Kans
