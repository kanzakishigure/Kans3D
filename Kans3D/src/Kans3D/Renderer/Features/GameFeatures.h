#pragma once

#include "BloomFeature.h"
#include "DepthOfFieldFeature.h"
#include "MaterialPassFeature.h"

namespace Kans
{
    inline void RegisterGameFeatures(RenderFeatureSet& features, void (*overlays)(RenderFeatureSet&) = nullptr)
    {
        features.Register("MaterialOutline", std::make_unique<MaterialPassFeature>("Outline"));
        // Editor overlays draw over the material passes and before camera post-processing.
        if (overlays)
            overlays(features);
        features.Register("Depth of Field", std::make_unique<DepthOfFieldFeature>());
        features.Register("Bloom", std::make_unique<BloomFeature>());
    }
} // namespace Kans
