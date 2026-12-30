#pragma once
#include "Kans3D/Renderer/View/RenderView.h"
namespace Kans
{
    struct HitLight
    {
        glm::vec4 Position, Direction, Energy, Shadow {-1, 0, 0, 0};
    };

    inline std::vector<HitLight> HitLights(const RenderView& view)
    {
        std::vector<HitLight> candidates;
        for (auto& l : view.Scene.pointLights)
        {
            candidates.push_back(
                {{l.Position, l.Range}, {}, {LightRadiance(l, ToCandela(l.Intensity, l.Unit)) * l.DiffuseScale, 0}});
            candidates.back().Shadow.w = glm::uintBitsToFloat(l.RenderLayers);
        }
        for (auto& l : view.Scene.spotLights)
        {
            float intensity = ToCandela(l.Intensity, l.Unit, SpotSolidAngle(l.InnerConeAngle, l.OuterConeAngle));
            candidates.push_back(
                {{l.Position, l.Range},
                 {glm::normalize(l.Direction), glm::cos(glm::radians(l.OuterConeAngle))},
                 {LightRadiance(l, intensity) * l.DiffuseScale, glm::cos(glm::radians(l.InnerConeAngle))}});
            candidates.back().Shadow.w = glm::uintBitsToFloat(l.RenderLayers);
        }
        for (auto& l : view.Scene.areaLights)
        {
            float area     = AreaLightArea(l.Shape, l.Width, l.Height, l.Radius);
            auto  radiance = LightRadiance(l, AreaLightRadiance(l.Intensity, l.Unit, area, l.TwoSided));
            candidates.push_back({{l.Position, l.Range},
                                  {glm::cross(l.Right, l.Up), -1},
                                  {radiance * l.DiffuseScale * area, float(l.TwoSided)}});
            candidates.back().Shadow.w = glm::uintBitsToFloat(l.RenderLayers);
        }
        return candidates;
    }
} // namespace Kans
