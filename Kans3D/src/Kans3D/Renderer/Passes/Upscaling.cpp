#include "kspch.h"
#include "Upscaling.h"

namespace Kans
{
    float UpscalingSettings::Ratio() const
    {
        switch (Mode)
        {
            case UpscalingMode::Native:
                return 1.f;
            case UpscalingMode::Quality:
                return 1.5f;
            case UpscalingMode::Balanced:
                return 1.7f;
            case UpscalingMode::Performance:
                return 2.f;
            case UpscalingMode::UltraPerformance:
                return 3.f;
            case UpscalingMode::Custom:
                return std::isfinite(CustomRatio) ? std::clamp(CustomRatio, 1.f, 3.f) : 1.f;
        }
        throw std::invalid_argument("Invalid upscaling mode");
    }
    float DynamicResolutionController::Update(DynamicResolutionSettings settings,
                                              float                     initialScale,
                                              uint64_t                  sampleFrame,
                                              double                    gpuMs)
    {
        if (!std::isfinite(settings.TargetMilliseconds) || settings.TargetMilliseconds <= 0)
        {
            Reset();
            return initialScale;
        }
        settings.MinimumScale =
            std::clamp(std::isfinite(settings.MinimumScale) ? settings.MinimumScale : .5f, 1.f / 3.f, 1.f);
        settings.MaximumScale = std::clamp(
            std::isfinite(settings.MaximumScale) ? settings.MaximumScale : initialScale, settings.MinimumScale, 1.f);
        if (settings != m_Settings || initialScale != m_InitialScale)
        {
            m_Settings     = settings;
            m_InitialScale = initialScale;
            m_Scale        = std::clamp(initialScale, settings.MinimumScale, settings.MaximumScale);
            m_SampleFrame  = sampleFrame;
            m_Streak       = 0;
        }
        if (sampleFrame <= m_SampleFrame || !std::isfinite(gpuMs) || gpuMs <= 0)
            return m_Scale;
        m_SampleFrame = sampleFrame;
        if (gpuMs > settings.TargetMilliseconds)
            m_Streak = (std::min)(-1, m_Streak - 1);
        else if (gpuMs < settings.TargetMilliseconds * .85)
            m_Streak = (std::max)(1, m_Streak + 1);
        else
            m_Streak = 0;
        // Require sustained load, and give recovery a longer window to avoid oscillating around the target.
        constexpr float step = 1.f / 32.f;
        if (m_Streak <= -8)
        {
            m_Scale  = (std::max)(settings.MinimumScale, m_Scale - step);
            m_Streak = 0;
        }
        else if (m_Streak >= 24)
        {
            m_Scale  = (std::min)(settings.MaximumScale, m_Scale + step);
            m_Streak = 0;
        }
        return m_Scale;
    }

    glm::uvec2 UpscalingRenderSize(glm::uvec2 display, float ratio)
    {
        ratio = std::isfinite(ratio) ? std::clamp(ratio, 1.f, 3.f) : 1.f;
        return {std::max(1u, uint32_t(std::round(double(display.x) / ratio))),
                std::max(1u, uint32_t(std::round(double(display.y) / ratio)))};
    }
    float UpscalingMipBias(uint32_t renderWidth, uint32_t displayWidth)
    {
        return renderWidth < displayWidth ? std::log2(float(renderWidth) / displayWidth) - 1.f : 0.f;
    }
} // namespace Kans
