#pragma once
#include <deque>
#include "Kans3D/Renderer/Renderer.h"

namespace Kans
{
    struct VolumeRecord
    {
        glm::mat4  Basis, Inverse;
        glm::vec4  ExtentSpacing, Sampling;
        glm::ivec4 GridOrder, SlotPriority;
    };
    static_assert(sizeof(VolumeRecord) == 192);

    struct DynamicGIStorage
    {
        using Buffer = RenderHardware::Handle<RenderHardware::Buffer>;
        struct Header
        {
            glm::ivec4   Counts {};
            VolumeRecord Volumes[12] {};
        } Data;
        struct Grid
        {
            UUID           Id;
            IrradianceGrid Lattice;
            int            Slot;
            glm::ivec3 Scroll {};
        };
        std::vector<FrameStatistics::GIStats::Grid> VolumeStats;
        std::vector<Grid>                                       Grids;
        std::vector<glm::ivec4>                                 Probes;
        std::vector<uint8_t>                                    Inactive;
        struct Transfers
        {
            Buffer HeaderUpload, Lights, Jobs, Maps, States;
        };
        std::vector<Transfers> Ring;
        size_t NextTransfer = 0;
        std::deque<std::pair<Buffer, size_t>> Readbacks;

        struct SkyLighting
        {
            RenderHardware::Handle<RenderHardware::Texture> Radiance;
            float DiffuseIntensity = 0, Rotation = 0;
            bool RequiresReset(const SkyLighting& other) const
            {
                const float scale = std::max(DiffuseIntensity, other.DiffuseIntensity);
                return Radiance != other.Radiance || (DiffuseIntensity == 0) != (other.DiffuseIntensity == 0) ||
                       std::abs(DiffuseIntensity - other.DiffuseIntensity) > .1f * std::max(1.f, scale) ||
                       std::abs(std::remainder(Rotation - other.Rotation, 360.f)) > 5.f;
            }
            bool operator!=(const SkyLighting& other) const
            {
                return Radiance != other.Radiance || DiffuseIntensity != other.DiffuseIntensity ||
                       Rotation != other.Rotation;
            }
        };
        std::shared_ptr<struct PendingRayMaterials> PendingMaterials;
        bool AdaptingSky = false;
        SkyLighting Sky;
        // Each plane starts with the shared component probes. Sky is optional.
        static constexpr size_t StateBytes = 16, LightBytes = 10 * 10 * 8, MomentBytes = 18 * 18 * 4;
        struct Components
        {
            std::shared_ptr<struct PendingRayMaterials> PendingMaterials;
            SkyLighting Sky;
            Buffer Atlas;
            uint32_t Total = 0, Count = 0, Cursor = 0;
            std::optional<uint64_t> Frame;
            std::vector<Grid> Grids;
            std::vector<uint8_t> Inactive;
        };
        std::shared_ptr<Components> Shared;
        uint64_t WorldFrame = 0;
        Buffer                                                  Atlas, Rays;
        std::weak_ptr<RenderHardware::Device>                   Owner;
        RenderHardware::Handle<RenderHardware::ComputePipeline> Pipelines[10];
        RenderHardware::Handle<RenderHardware::Sampler>         Sampler;
        uint32_t Cursor = 0, Frame = 0;
        uint32_t CascadeCursor[4] {};
        struct GeometryState
        {
            glm::mat4 Transform;
            Bounds Box;
            uint64_t Pose, Stream;
            const void* Mesh;
        };
        uint64_t AtlasBytes = 0;
        size_t CoverBytes = 0;
        std::shared_ptr<const void> UploadedCover;
        uint64_t CoverRevision = 0;
        size_t                                                  Capacity = 0;
        bool                                                    Reset = true, ShowSamples = false;
        std::vector<uint8_t>                                    DebugAtlas;
        glm::ivec3                                              Scroll {};
        std::vector<GeometryState> Geometry;
        std::vector<Bounds> Changes;
        std::vector<glm::ivec4> Cells;
        std::vector<glm::vec3> Positions;
        void CollectClears(bool updateComponents, std::vector<uint32_t>& clear);
        static auto PrepareGrids(Buffer source, Buffer atlas, std::vector<RenderHardware::CommandList::CopyRegion> regions)
        {
            return [source, atlas, regions = std::move(regions)](auto& context) {
                context.Commands.CopyBufferRegions(source, atlas, regions);
            };
        }
        static std::vector<RenderHardware::CommandList::CopyRegion> ClearRegions(std::vector<uint32_t>& clear,
                                                                                 uint32_t resetCount);
    };
} // namespace Kans
