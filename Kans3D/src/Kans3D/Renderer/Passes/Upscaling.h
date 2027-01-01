#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <glm/glm.hpp>

namespace Kans
{
    enum class UpscalingMode : uint8_t
    {
        Native,
        Quality,
        Balanced,
        Performance,
        UltraPerformance,
        Custom
    };
    struct UpscalingSettings
    {
        UpscalingMode Mode        = UpscalingMode::Native;
        float         CustomRatio = 1.f;
        KANS_API float Ratio() const;
        bool          operator==(const UpscalingSettings& other) const
        {
            return Mode == other.Mode && CustomRatio == other.CustomRatio;
        }
    };
    struct DynamicResolutionSettings
    {
        double TargetMilliseconds = 0; // Zero disables adaptation.
        float  MinimumScale = .5f, MaximumScale = 2.f / 3.f;
        bool   operator!=(const DynamicResolutionSettings& other) const
        {
            return TargetMilliseconds != other.TargetMilliseconds || MinimumScale != other.MinimumScale ||
                   MaximumScale != other.MaximumScale;
        }
    };

    class DynamicResolutionController
    {
    public:
        float Update(DynamicResolutionSettings settings, float initialScale, uint64_t sampleFrame, double gpuMs);
        void  Reset() { *this = {}; }

    private:
        DynamicResolutionSettings m_Settings;
        float                     m_Scale = 1.f, m_InitialScale = 1.f;
        uint64_t                  m_SampleFrame = 0;
        int                       m_Streak      = 0;
    };

    glm::uvec2 UpscalingRenderSize(glm::uvec2 display, float ratio);
    float      UpscalingMipBias(uint32_t renderWidth, uint32_t displayWidth);
} // namespace Kans
