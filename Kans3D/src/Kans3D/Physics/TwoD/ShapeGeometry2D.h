#pragma once
#include <optional>
#include "PhysicsComponents2D.h"
namespace Kans
{
    class SpriteAsset;
    // Last visible geometry in picture space, kept separately for each fitted shape.
    struct SpriteFits2D
    {
        glm::vec2              BoxCenter {}, BoxSize {};
        std::vector<glm::vec2> Polygon;
        glm::vec2              PolygonPivot {};
        bool                   Fit(Entity                            entity,
                                   AssetManager*                     assets,
                                   BoxCollider2DComponent&           shape,
                                   std::optional<const SpriteAsset*> displayed = {});
        bool                   Fit(Entity                            entity,
                                   AssetManager*                     assets,
                                   PolygonCollider2DComponent&       shape,
                                   std::optional<const SpriteAsset*> displayed = {});
    };

    template<class T>
    int ShapeAxis2D(const T& shape, bool xz)
    {
        if constexpr (std::is_same_v<T, BoxCollider2DComponent> || std::is_same_v<T, PolygonCollider2DComponent>)
            if (shape.PictureAxes || shape.PerFrame)
                return 1;
        return xz ? 2 : 1;
    }
    // Single polygons close implicitly. In a fitted list each ring repeats its first vertex.
    inline size_t ContourEnd2D(const std::vector<glm::vec2>& points, size_t first)
    {
        for (size_t i = first + 3; i < points.size(); ++i)
            if (points[i] == points[first])
                return i;
        return points.size();
    }
    // Distances along the axial and radial handles are measured in the simulation plane.
    struct RoundShape2D
    {
        glm::vec2 Axis, Side;
        float     Radius, HalfSegment, RadiusScale, HeightScale;
        RoundShape2D(glm::vec2 x, glm::vec2 y, float radius, float height = 0)
        {
            HeightScale = glm::length(y);
            float width = glm::length(x);
            RadiusScale = width > HeightScale ? width : HeightScale;
            Radius      = radius * RadiusScale;
            HalfSegment = height * HeightScale * .5f - Radius;
            if (HalfSegment < 0)
                HalfSegment = 0;
            Axis = HeightScale > 0 ? y / HeightScale : glm::vec2(0, 1);
            Side = {Axis.y, -Axis.x};
            if (glm::dot(Side, x) < 0)
                Side = -Side;
        }
        glm::vec2 Tip() const { return Axis * (HalfSegment + Radius); }
        template<class F>
        void Outline(F segment) const
        {
            for (float sign : {-1.f, 1.f})
            {
                const auto end    = Axis * HalfSegment;
                const auto offset = sign * Side * Radius;
                if (HalfSegment > 0)
                    segment(offset - end, offset + end);
                auto arc = [&](int index) {
                    float r = glm::radians(index * 11.25f);
                    return sign * (end + Radius * (Side * std::cos(r) + Axis * std::sin(r)));
                };
                for (int j = 0; j < 16; ++j)
                    segment(arc(j), arc(j + 1));
            }
        }
    };
} // namespace Kans
