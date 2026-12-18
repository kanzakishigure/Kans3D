#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Kans
{
    enum class ReflectionMethod { ScreenSpace, RayTraced, None };
    struct ReflectionSettings
    {
        ReflectionMethod Method = ReflectionMethod::RayTraced;
        float MaxRoughness = .6f;
        bool HalfResolution = true;
        float MaxRayDistance = 200;
        int SamplesPerPixel = 1;
        bool ScreenSpaceFirst = true;

        ReflectionSettings Validated() const
        {
            auto s = *this;
            if (Method < ReflectionMethod::ScreenSpace || Method > ReflectionMethod::None)
                s.Method = ReflectionMethod::RayTraced;
            s.MaxRoughness = std::isfinite(MaxRoughness) ? std::clamp(MaxRoughness, 0.f, 1.f) : .6f;
            s.MaxRayDistance = std::isfinite(MaxRayDistance) ? std::clamp(MaxRayDistance, .01f, 100000.f) : 200.f;
            s.SamplesPerPixel = std::clamp(SamplesPerPixel, 1, 4);
            return s;
        }
        bool operator==(const ReflectionSettings& b) const
        {
            return Method == b.Method && MaxRoughness == b.MaxRoughness && HalfResolution == b.HalfResolution &&
                   MaxRayDistance == b.MaxRayDistance && SamplesPerPixel == b.SamplesPerPixel &&
                   ScreenSpaceFirst == b.ScreenSpaceFirst;
        }
    };

    struct ScreenSpaceReflectionSettings
    {
        bool                          Enabled = false, HalfResolution = true;
        uint32_t                      MaxSteps     = 128;
        float                         MaxRoughness = .6f, Thickness = .15f, Intensity = 1;
        ScreenSpaceReflectionSettings Validated() const
        {
            auto s      = *this;
            s.MaxSteps  = std::clamp(s.MaxSteps, 8u, 512u);
            auto finite = [](float x, float fallback, float lo, float hi) {
                return std::isfinite(x) ? std::clamp(x, lo, hi) : fallback;
            };
            s.MaxRoughness = finite(s.MaxRoughness, .6f, 0, 1);
            s.Thickness    = finite(s.Thickness, .15f, .001f, 10);
            s.Intensity    = finite(s.Intensity, 1, 0, 4);
            return s;
        }
        bool operator==(const ScreenSpaceReflectionSettings& b) const
        {
            return Enabled == b.Enabled && HalfResolution == b.HalfResolution && MaxSteps == b.MaxSteps &&
                   MaxRoughness == b.MaxRoughness && Thickness == b.Thickness && Intensity == b.Intensity;
        }
        bool operator!=(const ScreenSpaceReflectionSettings& b) const { return !(*this == b); }
    };
} // namespace Kans
