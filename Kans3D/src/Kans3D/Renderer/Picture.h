#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <tuple>
#include <glm/glm.hpp>

namespace Kans
{
    enum class PictureMode
    {
        Window,
        Fixed,
        FixedHeight
    };
    enum class PictureFilter
    {
        WholeSteps,
        Sharp,
        SharpSmooth,
        Smooth
    };
    enum class PictureUI
    {
        OverGame,
        OverBars,
        InPicture
    };

    struct PictureSettings
    {
        PictureMode   Mode   = PictureMode::Window;
        PictureFilter Filter = PictureFilter::WholeSteps;
        PictureUI     UI     = PictureUI::OverGame;
        uint32_t      Width = 480, Height = 270;
        glm::vec4     Bars {0, 0, 0, 1};
        bool          Expand = false, SnapSprites = false, SnapCamera = false, SnapText = false, SnapParticles = false;

        auto Values() const
        {
            return std::tie(
                Mode, Filter, UI, Width, Height, Bars, Expand, SnapSprites, SnapCamera, SnapText, SnapParticles);
        }
        bool operator==(const PictureSettings& other) const { return Values() == other.Values(); }
        bool operator!=(const PictureSettings& other) const { return !(*this == other); }
        bool Valid() const
        {
            return unsigned(Mode) <= 2 && unsigned(Filter) <= 3 && unsigned(UI) <= 2 && Width && Height &&
                   Width <= 16384 && Height <= 16384 && !glm::any(glm::isnan(Bars)) && !glm::any(glm::isinf(Bars));
        }
    };

    inline bool PictureVisible(const glm::mat4& clip)
    {
        unsigned outside = 15;
        for (float x : {-.5f, .5f})
            for (float y : {-.5f, .5f})
            {
                const auto p = clip * glm::vec4(x, y, 0, 1);
                outside &=
                    (p.x < -p.w ? 1u : 0u) | (p.x > p.w ? 2u : 0u) | (p.y < -p.w ? 4u : 0u) | (p.y > p.w ? 8u : 0u);
            }
        return outside == 0;
    }

    inline bool UniformSpritePixels(const glm::mat4& model)
    {
        const float x = glm::length(glm::vec3(model[0]));
        const float y = glm::length(glm::vec3(model[1]));
        return x > 0 && std::abs(x - y) <= .0001f * x &&
               std::abs(glm::dot(glm::vec3(model[0]), glm::vec3(model[1]))) <= .0001f * x * y;
    }

    // Align the final quad corner after pivot, parent and flip transforms.
    inline void SnapToPicture(glm::mat4& model, const glm::mat4& vp, glm::uvec2 size, glm::vec2 corner)
    {
        const auto anchor = model * glm::vec4(corner, 0, 1);
        auto       clip   = vp * anchor;
        if (clip.w <= 0 || !size.x || !size.y)
            return;
        const auto pixels = (glm::vec2(clip) / clip.w + 1.f) * .5f * glm::vec2(size);
        clip += glm::vec4((glm::round(pixels) - pixels) * 2.f * clip.w / glm::vec2(size), 0, 0);
        const auto aligned = glm::inverse(vp) * clip;
        if (aligned.w != 0)
            model[3] += glm::vec4(glm::vec3(aligned) / aligned.w - glm::vec3(anchor), 0);
    }

    struct PictureLayout
    {
        glm::uvec2 Size, Offset, Extent;
        glm::vec2  Scale() const { return glm::vec2(Extent) / glm::vec2(Size); }
        glm::vec2  ToWindow(glm::vec2 p) const { return glm::vec2(Offset) + p * Scale(); }
        glm::vec2  ToPicture(glm::vec2 p) const { return (p - glm::vec2(Offset)) / Scale(); }
        bool       Contains(glm::vec2 p) const
        {
            return glm::all(glm::greaterThanEqual(p, glm::vec2(Offset))) &&
                   glm::all(glm::lessThan(p, glm::vec2(Offset + Extent)));
        }
    };

    inline PictureLayout LayoutPicture(const PictureSettings& settings, glm::uvec2 window)
    {
        window = glm::max(window, glm::uvec2(1));
        if (settings.Mode == PictureMode::Window || !settings.Valid())
            return {window, {}, window};
        glm::uvec2 size(settings.Width, settings.Height);
        if (settings.Mode == PictureMode::FixedHeight)
            size.x = uint32_t(std::clamp(std::round(double(window.x) * size.y / window.y), 1., 16384.));
        auto       steps = settings.Mode == PictureMode::FixedHeight ? window.y / size.y :
                                                                       std::min(window.x / size.x, window.y / size.y);
        glm::uvec2 extent;
        if (settings.Filter == PictureFilter::WholeSteps && steps)
        {
            if (settings.Mode == PictureMode::FixedHeight)
                size.x = std::clamp(window.x / steps, 1u, 16384u);
            if (settings.Expand)
                size = glm::min(window / steps, glm::uvec2(16384));
            size   = glm::max(size, glm::uvec2(1));
            extent = glm::min(window, size * steps);
        }
        else
        {
            double factor = std::min(double(window.x) / size.x, double(window.y) / size.y);
            extent        = glm::clamp(glm::uvec2(glm::round(glm::dvec2(size) * factor)), glm::uvec2(1), window);
        }
        return {size, (window - extent) / 2u, extent};
    }
} // namespace Kans
