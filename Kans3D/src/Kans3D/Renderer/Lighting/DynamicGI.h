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
            VolumeRecord Volumes[9] {};
        } Data;
        struct Grid
        {
            UUID           Id;
            IrradianceGrid Lattice;
            int            Slot;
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
            bool operator!=(const SkyLighting& other) const
            {
                return Radiance != other.Radiance || DiffuseIntensity != other.DiffuseIntensity ||
                       Rotation != other.Rotation;
            }
        };
        SkyLighting Sky;
        // Component probes occupy the prefix of each of the three atlas planes.
        struct Components
        {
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
        uint32_t                                                Cursor = 0, Frame = 0;
        struct GeometryState
        {
            glm::mat4 Transform;
            Bounds Box;
            uint64_t Pose, Stream;
            const void* Mesh;
        };
        uint64_t AtlasBytes = 0;
        size_t                                                  Capacity = 0;
        bool                                                    Reset = true, ShowSamples = false;
        std::vector<uint8_t>                                    DebugAtlas;
        glm::ivec3                                              Scroll {};
        std::vector<GeometryState> Geometry;
        std::vector<Bounds> Changes;
    };
} // namespace Kans
