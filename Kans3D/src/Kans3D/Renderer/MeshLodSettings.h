#pragma once

namespace Kans
{
    enum class ClusterMode { Auto, Off, On };
    inline constexpr const char* ClusterModes[] = {"Auto", "Off", "On"};
    struct MeshLodSettings
    {
        float Bias       = 0;
        int   ShadowBias = 1;
        ClusterMode ClusterCulling = ClusterMode::Auto;
        int ClusterThreshold = 4;
    };
} // namespace Kans
