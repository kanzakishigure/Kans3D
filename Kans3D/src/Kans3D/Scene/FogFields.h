#pragma once
#include "Kans3D/Renderer/Lighting/FogSettings.h"
namespace Kans
{
    template<class Visitor>
    void VisitFogFields(Visitor visit)
    {
        visit("Enabled", &FogSettings::Enabled, "");
        visit("Density", &FogSettings::Density, "");
        visit("HeightFalloff", &FogSettings::HeightFalloff, "1/m");
        visit("BaseHeight", &FogSettings::BaseHeight, "m");
        visit("Albedo", &FogSettings::Albedo, "linear RGB");
        visit("Extinction", &FogSettings::Extinction, "");
        visit("Anisotropy", &FogSettings::Anisotropy, "");
        visit("StartDistance", &FogSettings::StartDistance, "m");
        visit("VolumetricFogDistance", &FogSettings::VolumetricFogDistance, "m");
        visit("GridPixelSize", &FogSettings::GridPixelSize, "px");
        visit("DepthSlices", &FogSettings::DepthSlices, "");
        visit("HistoryWeight", &FogSettings::HistoryWeight, "ratio");
        visit("Noise", &FogSettings::Noise, "");
        visit("NoiseScale", &FogSettings::NoiseScale, "");
        visit("NoiseAmount", &FogSettings::NoiseAmount, "ratio");
        visit("NoiseScroll", &FogSettings::NoiseScroll, "m/s");
        visit("FollowWind", &FogSettings::FollowWind, "");
    }
} // namespace Kans
