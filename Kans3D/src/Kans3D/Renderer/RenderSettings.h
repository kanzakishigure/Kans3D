#pragma once
#include <glm/glm.hpp>
#include "Kans3D/Core/UUID.h"
#include "Kans3D/RHI/RHI.h"
#include "Kans3D/Renderer/Lighting/ShadowSettings.h"
#include "Kans3D/Scene/Components.h"
namespace Kans
{
    enum class ScalabilityTier : uint8_t
    {
        Low,
        Medium,
        High,
        Epic
    };
    inline constexpr const char* ScalabilityTierNames[] = {"Low", "Medium", "High", "Epic"};

    struct DirLight : DirLightComponent
    {
        glm::vec3 Dirction {0};
        UUID      EntityID = 0;
        DirLight() { Color = glm::vec3(0); }
    };
    struct PointLight : PointLightComponent
    {
        glm::vec3 Position {0};
        UUID      EntityID = 0;
        PointLight()
        {
            Color = glm::vec3(0);
            Range = 0;
        }
    };
    struct SpotLight : SpotLightComponent
    {
        glm::vec3 Position {0}, Direction {0, 0, -1}, Up {0, 1, 0};
        UUID      EntityID = 0;
    };

    struct AreaLight : AreaLightComponent
    {
        glm::vec3 Position {0}, Right {1, 0, 0}, Up {0, 1, 0};
        UUID      EntityID = 0;
        // Takes any sampled 2D RHI texture, including a per-frame render target with mips.
        // Overrides SourceTexture; caller owns mip generation before the lighting pass.
        RenderHardware::Handle<RenderHardware::Texture> SourceTextureHandle;
    };

    struct PipLineState
    {
        bool EnableOutline       = false;
        bool EnableStencil       = false;
        bool EnableDebugNormal   = false;
        bool EnableDefaultShader = true;
        bool EnableGridShader    = true;
    };

    struct DynamicGISettings
    {
        bool Enabled = true, CameraVolume = true, Bounces = true, ReuseShadowMaps = false;
        float CameraVolumeSpacing = 1, Hysteresis = .97f, MaxRayDistance = 0;
        glm::ivec3 CameraVolumeProbes {32, 16, 32};
        uint32_t RaysPerProbe = 192, ProbeUpdateBudget = 4096, MaxHitLights = 8;
    };
    struct IrradianceVolumeSettings
    {
        bool Enabled = true;
        uint32_t MaxProbesPerVolume = 32768, MaxVisibleVolumes = 8, BakeProbesPerFrame = 32;
    };
    struct ReflectionProbeSettings
    {
        bool Enabled = true;
        uint32_t AtlasResolution = 256, MaxProbes = 64, MaxVisibleProbes = 32, MaxRealtimeFacesPerFrame = 6;
    };

    struct RayTracedShadowSettings
    {
        bool Enabled = true;
        uint32_t MaxLights = 8, SamplesPerPixel = 1;
        bool Denoise = true;
        float MaxRayDistance = 0; // Zero selects local range or 200 m for the sun.
    };

    struct RayTracingSettings
    {
        bool Enabled = true;
        uint64_t TriangleBudget = 2000000;
        uint64_t DeformableTriangleBudget = 1000000;
        uint32_t DeformableRebuildInterval = 60;
    };

    struct RenderResource
    {
        PointLight   pointLight;
        DirLight     dirLight;
        PipLineState Piplinestate;
        DynamicGISettings DynamicGI;
        RayTracingSettings RayTracing;
        RayTracedShadowSettings RayTracedShadows;
        ReflectionProbeSettings ReflectionProbes;
        IrradianceVolumeSettings IrradianceVolumes;
    };

} // namespace Kans
