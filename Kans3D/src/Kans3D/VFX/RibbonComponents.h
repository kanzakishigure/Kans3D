#pragma once
#include <array>
#include <deque>
#include <tuple>
#include "Kans3D/Asset/Runtime/MeshData.h"

namespace Kans
{
    // Both component types have one order field, like SpriteRendererComponent.
    struct RibbonStop
    {
        float     At;
        glm::vec4 Color;
        bool      operator==(const RibbonStop& b) const { return At == b.At && Color == b.Color; }
    };

    struct RibbonStyle
    {
        AssetID                 Material;
        std::vector<glm::vec2>  WidthKeys;
        std::vector<RibbonStop> Stops;
        glm::vec4               Color {1}, EndColor {1};
        float                   Width = .1f, EndWidth = .1f;
        uint32_t                SortingLayer = 0;
        int                     MaskInteraction = 0;
        int                     SortingOrder = 0, TextureMode = 0;
        bool Emitting = true, WorldSpace = false, Flat = false, RoundCorners = false, RoundEnds = false;
        bool Lit = false, CastShadows = false;
        auto Fields() const
        {
            return std::tie(Material,
                            WidthKeys,
                            Stops,
                            Color,
                            EndColor,
                            Width,
                            EndWidth,
                            SortingLayer,
                            MaskInteraction,
                            SortingOrder,
                            TextureMode,
                            Emitting,
                            WorldSpace,
                            Flat,
                            RoundCorners,
                            RoundEnds,
                            Lit,
                            CastShadows);
        }
    };

    struct LineComponent : RibbonStyle
    {
        bool                   Closed = false;
        std::vector<glm::vec3> Points {{0, 0, 0}, {1, 0, 0}};
        bool                   operator==(const LineComponent& other) const
        {
            return Fields() == other.Fields() && Closed == other.Closed && Points == other.Points;
        }
        bool operator!=(const LineComponent& other) const { return !(*this == other); }
    };

    struct TrailComponent : RibbonStyle
    {
        float Lifetime = 1, MinimumDistance = .05f, BreakDistance = 5;
        struct Sample
        {
            glm::vec3 Position;
            double    Time;
        };
        std::deque<Sample> History;
        bool               Recording = false;
        TrailComponent()
        {
            WorldSpace = true;
            EndWidth   = 0;
            EndColor.a = 0;
        }
        void Advance(glm::vec3 position, double time, bool active);
        bool operator==(const TrailComponent& other) const
        {
            return Fields() == other.Fields() && Lifetime == other.Lifetime &&
                   MinimumDistance == other.MinimumDistance && BreakDistance == other.BreakDistance;
        }
        bool operator!=(const TrailComponent& other) const { return !(*this == other); }
    };

    namespace Vfx
    {
        // Indexed component strips and expanded particle strips use the same
        // winding, diagonal and edge numbering (bit zero is the side).
        inline constexpr std::array<uint32_t, 6> RibbonCorners {0, 2, 3, 0, 3, 1};
        MeshData                                 BuildRibbonMesh(const RibbonStyle&            style,
                                                                 const std::vector<glm::vec3>& points,
                                                                 bool                          closed,
                                                                 glm::vec3                     towardCamera,
                                                                 bool                          perspective = false);
    } // namespace Vfx
} // namespace Kans
