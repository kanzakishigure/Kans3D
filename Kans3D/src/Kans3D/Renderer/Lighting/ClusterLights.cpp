#include "kspch.h"
#include "Kans3D/Renderer/Lighting/ClusterLights.h"
#include "Kans3D/Renderer/RenderFrame.h"
#include "Kans3D/Renderer/Camera/CameraWork.h"
#include "Kans3D/Renderer/Shading/Library/InternalShader.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFamily.h"

namespace Kans
{
    using namespace RenderHardware;

    namespace
    {
        constexpr glm::uvec3 GridSize(16, 9, 24);
        constexpr size_t     ExtraPointCount = EnginePointLightLimit - EnginePointUniformLimit;
        struct GridHeader
        {
            glm::mat4  ViewProjection;
            glm::vec4  CameraDepth, Depth;
            glm::ivec4 Counts;
        };
        static_assert(sizeof(GridHeader) + ExtraPointCount * sizeof(ClusterPointLight) ==
                      EngineClusterLightHeaderBytes);

        struct LightBounds
        {
            glm::vec4 PositionRange, DirectionOuter;
        };

        constexpr auto BuildSource = R"(#version 450
#define KANS_CLUSTER_BUILD
#include <Kans3D/ClusterLights.glsl>
layout(local_size_x=4,local_size_y=3,local_size_z=2) in;
struct LightBounds { vec4 positionRange; vec4 directionOuter; };
layout(set=0,binding=0,std430) readonly buffer Input {
    mat4 viewProjection;
    vec4 cameraDepth;
    vec4 depth;
    ivec4 counts;
    mat4 inverseProjection;
    mat4 inverseView;
    vec4 fogPadding;
    KansExtraPoint extra[KANS_CLUSTER_EXTRA_POINTS];
    LightBounds bounds[];
} inputData;
struct Box { vec3 lower; vec3 upper; };
Box cellBounds(vec2 uvLower, vec2 uvUpper, vec2 depths)
{
    Box box = Box(vec3(3.4e38), vec3(-3.4e38));
    for (int corner=0; corner<4; ++corner) {
        vec2 xy = vec2((corner&1)==0 ? uvLower.x : uvUpper.x, (corner&2)==0 ? uvLower.y : uvUpper.y);
        vec4 a = inputData.inverseProjection * vec4(xy,0,1);
        vec4 b = inputData.inverseProjection * vec4(xy,1,1);
        vec3 front = a.xyz/a.w, back = b.xyz/b.w;
        for (int cap=0; cap<2; ++cap) {
            vec3 viewPoint = mix(front,back,(-depths[cap]-front.z)/(back.z-front.z));
            vec3 p = (inputData.inverseView * vec4(viewPoint,1)).xyz;
            box.lower = min(box.lower,p);
            box.upper = max(box.upper,p);
        }
    }
    return box;
}
bool touchesRange(vec4 light, Box box)
{
    if (light.w <= 0.0) return true;
    vec3 delta = light.xyz - clamp(light.xyz, box.lower, box.upper);
    float radius = light.w + 1e-4;
    return dot(delta,delta) <= radius*radius;
}
bool touchesSpot(LightBounds light, vec3 center, float radius)
{
    vec3 delta = center - light.positionRange.xyz;
    float axial = dot(delta,light.directionOuter.xyz);
    if (axial < -radius) return false;
    float cosine = light.directionOuter.w;
    float radial = length(delta - axial * light.directionOuter.xyz);
    return radial*cosine - axial*sqrt(max(0.0,1.0-cosine*cosine)) <= radius;
}
void main()
{
    ivec3 cell = ivec3(gl_GlobalInvocationID);
    int cluster = (cell.z*KANS_CLUSTER_SIZE.y+cell.y)*KANS_CLUSTER_SIZE.x+cell.x;
    ivec3 counts = inputData.counts.xyz;
    if (cluster == 0) {
        kans_ClusterLights.ViewProjection = inputData.viewProjection;
        kans_ClusterLights.CameraDepth = inputData.cameraDepth;
        kans_ClusterLights.Depth = inputData.depth;
        kans_ClusterLights.Counts = inputData.counts;
    }
    if (cluster < counts.x-KANS_CLUSTER_LEGACY_POINTS)
        kans_ClusterLights.Extra[cluster] = inputData.extra[cluster];
    if (inputData.depth.w == 0.0) return;

    vec2 uvLower = vec2(cell.xy)*2.0/vec2(KANS_CLUSTER_SIZE.xy)-1.0;
    vec2 uvUpper = vec2(cell.xy+1)*2.0/vec2(KANS_CLUSTER_SIZE.xy)-1.0;
    vec2 depths = inputData.depth.x + .1*(exp(vec2(cell.z, cell.z+1)*inputData.depth.y)-1.0);
    Box box = cellBounds(uvLower, uvUpper, depths);
    int start = cluster * (3 + counts.x + counts.y + counts.z);
    int pointCount = 0, spotCount = 0, areaCount = 0;
    for (int i=0; i<counts.x; ++i) {
        if (touchesRange(inputData.bounds[i].positionRange,box))
            kans_ClusterLights.Lists[start+3+pointCount++] = i;
    }
    if (counts.y > 0) {
        Box spotBox = box;
        vec4 padding = inputData.fogPadding;
        if (padding.z > 1.0) {
            // Fog supersamples each spot over its entire froxel. Pad for the largest
            // possible offset from the sample used to select the cluster.
            vec2 expanded = vec2((depths.x+.1)/padding.z, (depths.y+.1)*padding.z)-.1;
            expanded = vec2(min(expanded.x,depths.x),max(expanded.y,depths.y));
            spotBox = cellBounds(uvLower-padding.xy, uvUpper+padding.xy, expanded);
        }
        vec3 center = (spotBox.lower+spotBox.upper)*.5;
        float radius = length(spotBox.upper-center) + 1e-4;
        for (int i=0; i<counts.y; ++i) {
            LightBounds light = inputData.bounds[counts.x+i];
            if (touchesRange(light.positionRange,spotBox) && touchesSpot(light,center,radius))
                kans_ClusterLights.Lists[start+3+counts.x+spotCount++] = i;
        }
    }
    for (int i=0; i<counts.z; ++i) {
        if (touchesRange(inputData.bounds[counts.x+counts.y+i].positionRange,box))
            kans_ClusterLights.Lists[start+3+counts.x+counts.y+areaCount++] = i;
    }
    kans_ClusterLights.Lists[start] = pointCount;
    kans_ClusterLights.Lists[start+1] = spotCount;
    kans_ClusterLights.Lists[start+2] = areaCount;
}
)";
    } // namespace

    ClusterPointLight PackClusterPointLight(const PointLight& light)
    {
        const auto contact = light.ContactShadows.Validated();
        return {{light.Position, (std::max)(0.f, light.Range)},
                {LightRadiance(light, ToCandela(light.Intensity, light.Unit)), contact.Enabled ? contact.Length : 0.f},
                {glm::vec3(light.SpecularScale), contact.Enabled ? contact.Thickness : 0.f},
                {light.DiffuseScale, -1.f, float(light.RenderLayers & 65535u), float(light.RenderLayers >> 16)}};
    }

    Handle<RenderHardware::Buffer> CreateEmptyClusterLights(Device& device)
    {
        auto buffer = device.CreateBuffer({EngineClusterLightHeaderBytes, BufferUsage::Storage, MemoryUsage::Upload});
        const GridHeader empty {};
        buffer->Write(0, &empty, sizeof(empty));
        return buffer;
    }

    void BuildClusterLights(RenderGraph& graph, RenderFrame& frame, bool contactShadows)
    {
        const auto& scene    = frame.View.Scene;
        const auto  lighting = frame.View.LightingUniforms ? *frame.View.LightingUniforms : MakeLightingUniforms(scene);
        const auto  counts   = glm::ivec3(scene.pointLights.empty() ?
                                              int(lighting.LightingInfo.x) :
                                              int((std::min)(scene.pointLights.size(), size_t(EnginePointLightLimit))),
                                          int(lighting.LightingInfo.z),
                                          int(lighting.LightingInfo.w));
        const int   lightCount = counts.x + counts.y + counts.z;
        auto        device     = frame.GetDevice();
        const auto& plane      = frame.View.PlaneData;
        // Keep the published cluster header and the 3D grid intact. Counts.w is a
        // one-based offset into Lists, so old and empty buffers need no sentinel write.
        const size_t words = lightCount ? size_t(GridSize.x * GridSize.y * GridSize.z) * (3 + lightCount) : 0;
        if (plane)
        {
            const auto offset   = EngineClusterLightHeaderBytes + words * sizeof(int32_t);
            const auto size     = plane->size() * sizeof(int32_t);
            frame.ClusterLights = device->CreateBuffer({offset + size, BufferUsage::Storage, MemoryUsage::Upload});
            frame.ClusterLights->Write(offset, plane->data(), size);
            if (!lightCount)
            {
                GridHeader header {};
                header.Counts.w = 1;
                frame.ClusterLights->Write(0, &header, sizeof(header));
            }
        }
        if (lightCount == 0)
            return;
        auto&        storage = frame.Output.GetClusterLightStorage();
        const size_t bytes   = EngineClusterLightHeaderBytes +
                               size_t(GridSize.x * GridSize.y * GridSize.z) *
                                   (3 + EnginePointLightLimit + EngineSpotLightLimit + EngineAreaLightLimit) *
                                   sizeof(int32_t);
        if (!storage)
        {
            auto        fresh = std::make_shared<ClusterLightStorage>();
            const auto& data  = Shaders::Clusters().Product();
            if (const auto* error = std::get_if<AssetError>(&data))
                throw std::runtime_error(error->Message);
            auto layout =
                device->CreateBindGroupLayout({0,
                                               {{0, BindingType::ReadOnlyStorageBuffer},
                                                {uint32_t(EngineBinding::ClusterLights), BindingType::StorageBuffer}}});
            fresh->Build = device->CreateComputePipeline(
                {device->CreateShader(std::get<ShaderData>(data)), {layout}, 0, "Cluster light lists"});
            fresh->BufferResource = device->CreateBuffer(
                {bytes, BufferUsage::Storage | BufferUsage::CopyDestination, MemoryUsage::DeviceLocal});
            storage = std::move(fresh);
        }

        const auto fog  = frame.View.Environment.Fog.Validated();
        const auto view = scene.sceneCamera.viewMatrix;
        const auto projection =
            DeviceProjection(scene.sceneCamera.camera.GetProjectionMatrix(), device->GetCoordinateConventions());
        const auto  inverseProjection = glm::inverse(projection);
        const auto  front             = inverseProjection * glm::vec4(0, 0, 0, 1);
        const auto  back              = inverseProjection * glm::vec4(0, 0, 1, 1);
        const float depthStart        = (std::min)(0.f, -front.z / front.w);
        const float depthEnd          = (std::max)(-back.z / back.w, fog.Enabled ? fog.VolumetricFogDistance : 0.f);
        const float step              = std::log1p(10.f * (std::max)(.1f, depthEnd - depthStart)) / float(GridSize.z);
        struct Inputs
        {
            GridHeader Header;
            glm::mat4  InverseProjection, InverseView;
            glm::vec4  FogPadding;
        };
        Inputs inputs {{projection * view,
                        -glm::transpose(view)[2],
                        {depthStart, step, 1.f / step, frame.View.UseFlatLightListsForTesting ? 0.f : 1.f},
                        {counts, plane ? int(words + 1) : 0}},
                       inverseProjection,
                       glm::inverse(view),
                       {}};
        if (fog.Enabled)
        {
            const auto fogGrid = FogGridSize(frame.View.Viewport, fog);
            inputs.FogPadding  = {2.f / glm::vec2(fogGrid),
                                  std::exp(std::log1p(10.f * fog.VolumetricFogDistance) / float(fogGrid.z)),
                                  0.f};
        }
        std::array<LightBounds, EnginePointLightLimit + EngineSpotLightLimit + EngineAreaLightLimit> bounds;
        std::array<ClusterPointLight, ExtraPointCount>                                               extra;
        size_t                                                                                       extraCount = 0;
        for (int i = 0; i < counts.x; ++i)
        {
            if (i < int(EnginePointUniformLimit))
                bounds[i] = {{glm::vec3(lighting.PointPositions[i]), lighting.PointRanges[i / 4][i % 4]}, {}};
            else
            {
                auto light = PackClusterPointLight(scene.pointLights[i]);
                for (size_t slot = 0; slot < frame.ClusterPointShadowIndices.size(); ++slot)
                    if (frame.ClusterPointShadowIndices[slot] == uint32_t(i))
                        light.Scales.y = float(slot);
                if (!contactShadows)
                    light.Radiance.w = 0;
                bounds[i]           = {light.PositionRange, {}};
                extra[extraCount++] = light;
            }
        }
        for (int i = 0; i < counts.y; ++i)
            bounds[counts.x + i] = {lighting.SpotPositionRange[i], lighting.SpotDirectionOuter[i]};
        for (int i = 0; i < counts.z; ++i)
            bounds[counts.x + counts.y + i] = {lighting.AreaPositionRange[i], {}};

        const size_t boundsOffset = sizeof(inputs) + ExtraPointCount * sizeof(ClusterPointLight);
        const size_t boundsBytes  = size_t(lightCount) * sizeof(LightBounds);
        const size_t uploadBytes  = boundsOffset + boundsBytes;
        if (auto work = frame.View.SharedCameraWork; work && !plane)
        {
            // Compare only initialized inputs, including every extra light and its mask.
            std::vector<unsigned char> key(uploadBytes);
            std::memcpy(key.data(), &inputs, sizeof(inputs));
            if (extraCount)
                std::memcpy(key.data() + sizeof(inputs), extra.data(), extraCount * sizeof(ClusterPointLight));
            std::memcpy(key.data() + boundsOffset, bounds.data(), boundsBytes);
            auto [entry, inserted] = work->LightLists.try_emplace(std::move(key), storage->BufferResource);
            if (!inserted)
            {
                frame.ClusterLights = entry->second;
                return;
            }
        }
        // Recorded and in-flight commands hold the group until its upload is safe to rewrite.
        auto slot = std::find_if(storage->Uploads.begin(), storage->Uploads.end(), [](const auto& upload) {
            return upload.Group.use_count() <= 1;
        });
        if (slot == storage->Uploads.end())
        {
            storage->Uploads.emplace_back();
            slot = std::prev(storage->Uploads.end());
        }
        if (!plane)
            frame.ClusterLights = storage->BufferResource;
        ClusterLightStorage::UploadSlot transient;
        auto*                           upload = plane ? &transient : &*slot;
        if (!upload->Buffer || upload->Buffer->GetDesc().Bytes < uploadBytes)
        {
            auto buffer = device->CreateBuffer({uploadBytes, BufferUsage::Storage, MemoryUsage::Upload});
            auto group =
                device->CreateBindGroup({storage->Build->GetDesc().GroupLayouts.front(),
                                         {{0, buffer}, {uint32_t(EngineBinding::ClusterLights), frame.ClusterLights}}});
            *upload = {std::move(buffer), std::move(group)};
        }
        const auto& source = upload->Buffer;
        source->Write(0, &inputs, sizeof(inputs));
        if (extraCount)
            source->Write(sizeof(inputs), extra.data(), extraCount * sizeof(ClusterPointLight));
        source->Write(boundsOffset, bounds.data(), boundsBytes);
        graph.AddPass("Cluster light lists",
                      GraphPassKind::Compute,
                      {{graph.ImportBuffer("Cluster light bounds", source), GraphAccess::StorageRead},
                       {graph.ImportBuffer("Cluster light lists", frame.ClusterLights), GraphAccess::StorageWrite}},
                      [pipeline = storage->Build, group = upload->Group](auto& context) {
                          context.Commands.BindComputePipeline(pipeline);
                          context.Commands.BindGroup(group);
                          context.Commands.Dispatch(GridSize.x / 4, GridSize.y / 3, GridSize.z / 2);
                      });
    }

    void ReadClusterLights(RenderGraph& graph, const RenderFrame& frame, std::vector<GraphUse>& uses)
    {
        if (frame.ClusterLights)
            uses.push_back({graph.ImportBuffer("Cluster light lists", frame.ClusterLights), GraphAccess::StorageRead});
    }

#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::Clusters {
        1,
        [](unsigned) -> Shaders::Source {
            return {"Cluster light lists", {}, {}, BuildSource, &GetEngineShaderIncludes()};
        }};
#endif

} // namespace Kans
