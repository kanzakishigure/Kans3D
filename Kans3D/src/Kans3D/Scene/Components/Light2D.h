#pragma once
#include "Kans3D/Asset/Asset.h"
#include <glm/glm.hpp>
#include <tuple>
#include <vector>

namespace Kans
{
    enum class SpriteLighting
    {
        Material,
        Plane,
        Both
    };
    enum class LightShape2D
    {
        Point,
        Global,
        Polygon,
        Sprite
    };
    enum class ShadowShape2D
    {
        Outline,
        Polygon,
        Colliders
    };
    using Polygon2D = std::vector<glm::vec2>;

    struct Light2DComponent
    {
        LightShape2D          Shape = LightShape2D::Point;
        glm::vec3             Color {1};
        float                 Strength = 1, Height = 1;
        float                 InnerRadius = 0, Radius = 4, InnerAngle = 360, Angle = 360, Falloff = 1;
        bool                  Multiply = false;
        AssetID               Sprite;
        Polygon2D             Points {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
        std::vector<uint32_t> Layers, ShadowLayers; // Empty means all sorting layers.
        float                 ShadowStrength = 0, Softness = 0, Glow = 0;
        uint32_t              GlowLayer = 0;
        auto                  Values() const
        {
            return std::tie(Shape,
                            Color,
                            Strength,
                            Height,
                            InnerRadius,
                            Radius,
                            InnerAngle,
                            Angle,
                            Falloff,
                            Multiply,
                            Sprite,
                            Points,
                            Layers,
                            ShadowLayers,
                            ShadowStrength,
                            Softness,
                            Glow,
                            GlowLayer);
        }
        bool operator==(const Light2DComponent& other) const { return Values() == other.Values(); }
    };

    struct ShadowCaster2DComponent
    {
        ShadowShape2D Shape      = ShadowShape2D::Outline;
        bool          SelfShadow = false;
        Polygon2D     Points {{-.5f, -.5f}, {.5f, -.5f}, {.5f, .5f}, {-.5f, .5f}};
        bool          operator==(const ShadowCaster2DComponent& other) const
        {
            return Shape == other.Shape && SelfShadow == other.SelfShadow && Points == other.Points;
        }
    };
} // namespace Kans
