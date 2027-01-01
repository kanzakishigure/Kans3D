#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <cstdint>
#include <optional>
#include <vector>
#include <glm/glm.hpp>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Asset.h"
namespace Kans
{
    // Tangents are derivatives (value/second). Bezier uses controls V0 + out*dt/3, V1 - in*dt/3.
    enum class TimelineInterpolation : uint8_t
    {
        Constant,
        Linear,
        Bezier
    };
    struct TimelineKey
    {
        double                Time = 0;
        glm::vec4             Value {0}, InTangent {0}, OutTangent {0};
        TimelineInterpolation Interpolation = TimelineInterpolation::Linear;
        std::optional<AssetID> Sprite;
    };
    struct TimelineCurve
    {
        std::vector<TimelineKey> Keys;
        KANS_API glm::vec4 Sample(double time, glm::vec4 fallback = {}) const;
    };
    KANS_API bool ValidateTimelineCurve(const TimelineCurve&, double length, unsigned width = 4);
    KANS_API YAML::Node EncodeTimelineCurve(const TimelineCurve&);
    TimelineCurve DecodeTimelineCurve(const YAML::Node&, unsigned width = 0);
}
