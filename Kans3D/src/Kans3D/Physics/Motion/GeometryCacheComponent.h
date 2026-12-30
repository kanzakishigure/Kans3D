#pragma once
#include "Kans3D/Asset/Asset.h"
namespace Kans
{
    struct GeometryCache;
    struct GeometryPlayback;
    struct GeometrySettings
    {
        AssetID                  Asset;
        Ref<const GeometryCache> Product;
        double                   Start = 0, End = 0, Offset = 0, Rate = 1;
        bool                     Timeline = true, Loop = false, Nearest = false;
        bool                     operator==(const GeometrySettings& b) const
        {
            return Asset == b.Asset && Product == b.Product && Start == b.Start && End == b.End && Offset == b.Offset &&
                   Rate == b.Rate && Timeline == b.Timeline && Loop == b.Loop && Nearest == b.Nearest;
        }
        bool operator!=(const GeometrySettings& b) const { return !(*this == b); }
    };
    struct GeometryCacheComponent : GeometrySettings
    {
        Ref<GeometryPlayback> Runtime;
        GeometryCacheComponent() = default;
        GeometryCacheComponent(const GeometryCacheComponent& c) : GeometrySettings(c) {}
        GeometryCacheComponent& operator=(const GeometryCacheComponent& c)
        {
            if (this != &c)
            {
                GeometrySettings::operator=(c);
                Runtime.reset();
            }
            return *this;
        }
        GeometryCacheComponent(GeometryCacheComponent&&) noexcept            = default;
        GeometryCacheComponent& operator=(GeometryCacheComponent&&) noexcept = default;
    };
} // namespace Kans
