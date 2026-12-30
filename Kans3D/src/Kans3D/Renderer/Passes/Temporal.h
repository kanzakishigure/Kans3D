#pragma once
#include <map>
#include <tuple>
#include <variant>
#include "GtaoSettings.h"
#include "HiZ.h"
#include "Kans3D/Renderer/View/RenderView.h"

namespace Kans
{
    // FSR phase count: ceil(8 * (displayWidth/renderWidth)^2). Invalid sizes throw.
    uint32_t  JitterPhaseCount(uint32_t displayWidth, uint32_t renderWidth);
    glm::vec2 JitterOffset(uint64_t frameIndex, uint32_t phaseCount);
    glm::mat4 JitterProjection(const glm::mat4& projection, glm::vec2 clipOffset);

    // Debug velocity: hue = atan2(y,x)/(2*pi), value = clamp(length(velocity)*32,0,1).
    // Normal debug: world normal * .5 + .5; upper-right quarter shows roughness in grayscale.
    // Uncovered custom normals (validity != 1) are black. Custom masked/deformed vertices
    // have no reusable material surface function: velocity does not reproduce their clipping/deformation.
    // Per-target history and cached temporal GPU state. Never shared between viewports.
    struct TemporalState
    {
        UUID SourceCamera = 0;
        std::shared_ptr<struct ReflectionStorage> RayReflections;
        std::shared_ptr<struct PendingRayMaterials> PendingReflections, PendingAO;
        uint64_t ReflectionMaterials = 0, AOMaterials = 0;
        ReflectionSettings PreviousReflections;
        RenderHardware::Handle<RenderHardware::Texture> ReflectionSource;
        std::shared_ptr<struct DynamicGIStorage> DynamicGI;
        HiZState                                                HiZ;
        RenderHardware::Handle<RenderHardware::Texture>         ProxyDepth, ProxyNormals, ReflectionRaw, ReflectionSurface, ReflectionRay,
            ReflectionFiltered, ReflectionHistory[2], ReflectionColor, ReflectionDepth, ReflectionNormal;
        RenderHardware::Handle<RenderHardware::BindGroupLayout> ReflectionResolveLayout;
        RenderHardware::Handle<RenderHardware::ComputePipeline> ReflectionResolvePipeline[3];
        ScreenSpaceReflectionSettings                           ReflectionSettings;
        glm::mat4                                               ReflectionPreviousViewProjection {1};
        glm::mat4                                               ReflectionPreviousInverseProjection {1};
        glm::vec2                                               ReflectionPreviousJitter {0};
        bool                                                    ReflectionValid = false;
        RenderHardware::Handle<RenderHardware::BindGroupLayout> ReflectionLayout;
        RenderHardware::Handle<RenderHardware::ComputePipeline> ReflectionPipeline;
        RenderHardware::Handle<RenderHardware::Sampler>         ReflectionSampler;
        uint64_t                                                ReflectionFrame = 0;
        RenderHardware::Handle<RenderHardware::Texture>         AORaw, AOHistory[2];
        RenderHardware::Handle<RenderHardware::BindGroupLayout> AOLayout;
        RenderHardware::Handle<RenderHardware::ComputePipeline> AOPipeline[2];
        RenderHardware::Handle<RenderHardware::Sampler>         AOSampler;
        RenderHardware::Handle<RenderHardware::Texture> AOFiltered;
        RenderHardware::Handle<RenderHardware::ComputePipeline> RayAO[3];
        glm::vec2 AOPreviousJitter {0};
        bool AOTracing = false, AOAlpha = false;
        GtaoSettings                                            AOSettings;
        uint64_t                                                AOFrame = 0;
        glm::mat4                                               AOPreviousView {1};
        bool                                                    AOValid = false;
        struct Object
        {
            glm::mat4                                      Transform {1};
            bool                                           Deformed = false;
            uint64_t                                       LastSeen = 0, Identity = 0;
            RenderHardware::Handle<RenderHardware::Buffer> StreamVertices;
            std::weak_ptr<const void>                      Geometry;
            std::vector<glm::mat4>                         Palette;
            RenderHardware::Handle<RenderHardware::Buffer> PreviousPalette, CurrentPalette;
        };
        // Runtime meshes are immutable. Keep their identity without extending the upload lifetime.
        using GeometryKey = std::variant<MeshKey, uint64_t>;
        using Key = std::tuple<uint64_t, uint64_t, GeometryKey, uint32_t>;
        static Key ObjectKey(const ViewShaderDraw& draw)
        {
            return {uint64_t(draw.EntityID),
                    uint64_t(draw.InstanceRoot),
                    draw.Mesh.Runtime ? GeometryKey(draw.Mesh.Runtime->Identity) : GeometryKey(draw.Mesh),
                    draw.Sprite ? draw.Sprite->Piece : draw.Section};
        }
        struct VelocityObject
        {
            Object                                         Current;
            const Object*                                  Previous = nullptr;
            RenderHardware::Handle<RenderHardware::Buffer> SkinPalette;
            bool Reset = true, Moving = false, UploadedPrevious = false, UploadedCurrent = false;
        };
        struct ObjectHistory
        {
            Object         Completed;
            VelocityObject Pending;
            uint64_t       StationaryFrame = 0;
        };
        struct DrawHistory
        {
            const Key*     KeyInHistory = nullptr;
            ObjectHistory* History      = nullptr;
        };
        std::map<Key, ObjectHistory> Objects;
        std::vector<DrawHistory>     DrawObjects;
        void                         PruneObjects(uint64_t frame)
        {
            for (auto it = Objects.begin(); it != Objects.end();)
                if (frame - it->second.Completed.LastSeen >= 4)
                {
                    DrawObjects.clear();
                    it = Objects.erase(it);
                }
                else
                    ++it;
        }
        glm::vec3 SpriteCamera {0};
        uint64_t SpriteFrame = 0, SpriteWorld = 0;
        uint64_t                                                World = 0;
        glm::mat4                                               Projection {1}, Current {1}, Previous {1};
        glm::vec4                                               Jitter {0};
        uint64_t                                                Frame = 0;
        bool                                                    Valid = false, Reset = true;
        RenderHardware::Handle<RenderHardware::BindGroupLayout> FullscreenLayout, ObjectLayout, SkinLayout,
            EmptyMaterialLayout;
        RenderHardware::Handle<RenderHardware::Sampler> PointSampler;
    };
} // namespace Kans
