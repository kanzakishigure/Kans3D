#pragma once
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Renderer/Features/RenderFeature.h"
#include "Kans3D/Renderer/Features/GameFeatures.h"

namespace Kans
{
    inline void ConfigureWorldView(RenderView& view, glm::uvec2 size, const std::shared_ptr<RenderAssetCache>& assets,
                                   RenderFeatureSet& features, ScalabilityTier quality,
                                   const DynamicResolutionSettings& resolution, const EnvironmentLighting& lighting,
                                   const std::filesystem::path& source, bool projectShadows = true)
    {
        view.Viewport = size;
        view.Assets = assets;
        view.Features = &features;
        view.Quality = quality;
        if (projectShadows)
            ApplyProjectSpotShadows(view);
        view.DynamicResolution = resolution;
        view.ExtractWorld = true;
        view.DrawEnvironment = true;
        view.UseWorldEnvironment = true;
        view.EnvironmentMaps = {lighting.Maps.IrradianceMap, lighting.Maps.RadianceMap, source,
                                lighting.Skybox, lighting.ProbeSky};
        view.BrdfLUT = lighting.BrdfLUT;
    }

    inline std::optional<RenderView> PlayerView(Scene& scene, glm::uvec2 size, float seconds,
                                 const std::shared_ptr<RenderAssetCache>& assets, RenderFeatureSet& features,
                                 const EnvironmentLighting& lighting, const std::filesystem::path& source)
    {
        auto view = MakeRuntimeView(scene, size);
        if (!view)
            return std::nullopt;
        ConfigureWorldView(*view, size, assets, features, ScalabilityTier::High, {}, lighting, source);
        view->Time = seconds;
        return view;
    }
}
