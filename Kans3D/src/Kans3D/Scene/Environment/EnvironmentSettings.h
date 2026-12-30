#pragma once
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <stdexcept>
#include <glm/vec3.hpp>
#include "Kans3D/Renderer/Lighting/FogSettings.h"
#include "Kans3D/Renderer/Passes/GtaoSettings.h"
#include "Kans3D/Renderer/Passes/ScreenSpaceReflections.h"

namespace Kans
{
    enum class GlobalIlluminationMethod { None, RayTraced };
    struct GlobalIlluminationSettings
    {
        GlobalIlluminationMethod Method = GlobalIlluminationMethod::RayTraced;
        bool CameraVolume = true, Bounces = true;
        float CameraVolumeSpacing = 1, Hysteresis = .97f;
        glm::ivec3 CameraVolumeProbes {32, 16, 32};
        uint32_t CameraCascades = 1;
        uint32_t RaysPerProbe = 192, ProbeUpdateBudget = 4096, MaxHitLights = 8;

        GlobalIlluminationSettings Validated() const
        {
            auto s = *this;
            if (s.Method != GlobalIlluminationMethod::None)
                s.Method = GlobalIlluminationMethod::RayTraced;
            s.CameraCascades = std::clamp(CameraCascades, 1u, 4u);
            s.CameraVolumeSpacing = std::isfinite(CameraVolumeSpacing) ? std::clamp(CameraVolumeSpacing, .001f, 1000.f) : 1.f;
            s.CameraVolumeProbes = glm::clamp(CameraVolumeProbes, glm::ivec3(1), glm::ivec3(2048));
            // Bound the atlas as well as each axis. Keep thin, elongated grids possible.
            auto& axes = s.CameraVolumeProbes;
            while (int64_t(axes.x) * axes.y * axes.z > 32768)
            {
                int axis = axes.x >= axes.y ? 0 : 1;
                if (axes.z > axes[axis])
                    axis = 2;
                axes[axis] /= 2;
            }
            s.Hysteresis = std::isfinite(Hysteresis) ? std::clamp(Hysteresis, 0.f, 1.f) : .97f;
            s.RaysPerProbe = std::clamp(RaysPerProbe, 64u, 512u);
            s.ProbeUpdateBudget = std::min(ProbeUpdateBudget, 32768u);
            s.MaxHitLights = std::min(MaxHitLights, 64u);
            return s;
        }
        bool operator==(const GlobalIlluminationSettings& b) const
        {
            return Method == b.Method &&
                   CameraCascades == b.CameraCascades && CameraVolume == b.CameraVolume &&
                   CameraVolumeSpacing == b.CameraVolumeSpacing &&
                   CameraVolumeProbes == b.CameraVolumeProbes &&
                   RaysPerProbe == b.RaysPerProbe &&
                   ProbeUpdateBudget == b.ProbeUpdateBudget &&
                   Hysteresis == b.Hysteresis &&
                   Bounces == b.Bounces &&
                   MaxHitLights == b.MaxHitLights;
        }
    };

    struct EnvironmentSettings
    {
        std::filesystem::path Map; // Relative to RenderWorld::EnvironmentRoot (the project directory).
        float                 DiffuseIntensity  = 1;
        float                 SpecularIntensity = 1;
        float Rotation        = 0; // Degrees around +Y; positive rotation moves the environment in world space.
        float SkyboxIntensity = 1;
        bool  ShowSkybox      = true;
        glm::vec3 BackgroundColor {0, 0, 0}; // Scene-linear radiance behind geometry when no skybox is drawn.

        FogSettings Fog;
        GtaoSettings AmbientOcclusion;
        GlobalIlluminationSettings GlobalIllumination;
        ReflectionSettings Reflections;
        ScreenSpaceReflectionSettings ScreenSpaceReflections;
        float SurfaceWetness = 0;

        // One normalization boundary for scene edits and deserialization.
        void Validate()
        {
            Fog               = Fog.Validated();
            GlobalIllumination = GlobalIllumination.Validated();
            AmbientOcclusion  = AmbientOcclusion.Validated();
            Reflections = Reflections.Validated();
        ScreenSpaceReflections = ScreenSpaceReflections.Validated();
            auto intensity    = [](float value) { return std::isfinite(value) ? std::max(0.0f, value) : 1.0f; };
            DiffuseIntensity  = intensity(DiffuseIntensity);
            SpecularIntensity = intensity(SpecularIntensity);
            SurfaceWetness = std::isfinite(SurfaceWetness) ? std::clamp(SurfaceWetness, 0.f, 1.f) : 0.f;
            SkyboxIntensity   = intensity(SkyboxIntensity);
            for (int i = 0; i < 3; ++i)
                if (!std::isfinite(BackgroundColor[i]) || BackgroundColor[i] < 0)
                    BackgroundColor[i] = 0;
            Rotation          = std::isfinite(Rotation) ? std::fmod(Rotation, 360.0f) : 0.0f;
            if (Rotation < 0)
                Rotation += 360;
            if (!Map.empty())
            {
                Map = Map.lexically_normal();
                if (Map.is_absolute() || Map.has_root_name() || Map.has_root_directory() || *Map.begin() == "..")
                    throw std::invalid_argument("Environment Map must be project-relative");
            }
        }
    };

    inline bool operator==(const EnvironmentSettings& a, const EnvironmentSettings& b)
    {
        return a.Map == b.Map && a.DiffuseIntensity == b.DiffuseIntensity &&
               a.SpecularIntensity == b.SpecularIntensity && a.Rotation == b.Rotation &&
               a.SurfaceWetness == b.SurfaceWetness && a.SkyboxIntensity == b.SkyboxIntensity && a.ShowSkybox == b.ShowSkybox &&
               a.BackgroundColor == b.BackgroundColor && a.GlobalIllumination == b.GlobalIllumination && a.Fog == b.Fog && a.AmbientOcclusion == b.AmbientOcclusion &&
               a.Reflections == b.Reflections && a.ScreenSpaceReflections == b.ScreenSpaceReflections;
    }
    inline bool operator!=(const EnvironmentSettings& a, const EnvironmentSettings& b) { return !(a == b); }
} // namespace Kans
