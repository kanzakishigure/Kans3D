#pragma once
#include <cfloat>
#include <cmath>
#include "Kans3D/Renderer/Lighting/LightUnits.h"
namespace Kans
{
    struct LightField
    {
        const char* Name;
        float LightEmission::* Member;
        float                  Lower, Upper;
        const char*            Unit;
        const char*            Comment;
        bool Accepts(double value) const { return std::isfinite(value) && value >= Lower && value <= Upper; }
    };
    inline constexpr float      FloatLimit       = FLT_MAX;
    inline constexpr LightField EmissionFields[] = {
        {"Intensity",
         &LightEmission::Intensity,
         0,
         FloatLimit,
         "light unit",
         "Lux for directional lights, otherwise the selected light unit."},
        {"Temperature",
         &LightEmission::Temperature,
         1000,
         40000,
         "K",
         "Replaces color when UseTemperature is enabled."},
        {"DiffuseScale", &LightEmission::DiffuseScale, 0, 1, "ratio", "Fraction of diffuse illumination."},
        {"SpecularScale",
         &LightEmission::SpecularScale,
         0,
         FloatLimit,
         "ratio",
         "Multiplier for specular illumination."},
        {"VolumetricScattering",
         &LightEmission::VolumetricScattering,
         0,
         FloatLimit,
         "ratio",
         "Multiplier for volumetric scattering."}};
} // namespace Kans
