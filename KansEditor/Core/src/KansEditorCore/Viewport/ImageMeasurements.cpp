#include "ImageMeasurements.h"
#include <algorithm>
#include <array>
#include <cmath>
namespace Kans
{
    nlohmann::json
    MeasureFrame(const uint8_t* rgba, size_t count, const uint8_t* reference, std::vector<uint8_t>* difference)
    {
        if (!count || !rgba)
            throw std::invalid_argument("Expected a nonempty RGBA image");
        std::array<size_t, 256> histogram {};
        std::array<double, 3>   clipped {};
        std::array<double, 6>   hues {};
        double                  sum = 0, white = 0, saturation = 0, lit = 0, error = 0;
        if (reference && difference)
            difference->resize(4 * count);
        for (size_t i = 0; i < count; i++)
        {
            auto   p = rgba + 4 * i;
            double r = p[0], g = p[1], b = p[2];
            auto   bounds = std::minmax({r, g, b});
            double high = bounds.second, low = bounds.first, chroma = high - low;
            double y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            sum += y;
            ++histogram[size_t(std::round(y))];
            if (low >= 250)
                ++white;
            if (high > 0)
            {
                ++lit;
                saturation += chroma / high;
            }
            if (chroma > 0)
            {
                double h = r == high ? (g - b) / chroma : g == high ? 2 + (b - r) / chroma : 4 + (r - g) / chroma;
                ++hues[size_t(std::floor(h + 6.5)) % 6];
            }
            for (size_t channel = 0; channel < 3; channel++)
            {
                if (p[channel] == 255)
                    ++clipped[channel];
                if (reference)
                {
                    size_t k     = i * 4 + channel;
                    int    delta = std::abs(int(p[channel]) - int(reference[k]));
                    error += delta;
                    if (difference)
                        (*difference)[k] = uint8_t(delta);
                }
            }
            if (reference && difference)
                (*difference)[4 * i + 3] = 255;
        }
        auto percentile = [&](double q) {
            size_t total = 0;
            for (size_t i = 0; i < 256; i++)
            {
                total += histogram[i];
                if (total >= q * count)
                    return i / 255.0;
            }
            return 1.0;
        };
        for (auto& v : clipped)
            v /= count;
        for (auto& v : hues)
            v /= count;
        nlohmann::json result = {{"mean", sum / (255.0 * count)},
                                 {"p05", percentile(.05)},
                                 {"p50", percentile(.5)},
                                 {"p95", percentile(.95)},
                                 {"clippedRGB", clipped},
                                 {"nearWhite", white / count},
                                 {"meanLitSaturation", lit ? saturation / lit : 0.0},
                                 {"huesRYGCBM", hues}};
        if (reference)
            result["meanAbsoluteDifference"] = error / (count * 765.0);
        return result;
    }
} // namespace Kans
