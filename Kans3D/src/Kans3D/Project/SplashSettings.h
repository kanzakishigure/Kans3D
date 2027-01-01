#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <filesystem>
#include <glm/glm.hpp>
#include <yaml-cpp/yaml.h>

namespace Kans
{
    enum class SplashFit
    {
        Centre,
        Whole,
        Fill
    };
    inline constexpr const char* SplashFitNames[] = {"Centre", "Whole", "Fill"};

    struct SplashSettings
    {
        std::filesystem::path Picture;
        glm::vec3             Background {0.f};
        SplashFit             Fit         = SplashFit::Whole;
        float                 MinimumTime = 0;
        bool                  ProgressBar = true;
        glm::vec3             BarColour   = glm::vec3(172, 199, 232) / 255.f;

        KANS_API bool operator==(const SplashSettings& other) const;
        KANS_API void Validate() const;
        KANS_API YAML::Node            Save() const;
        static KANS_API SplashSettings Load(const YAML::Node& node);
    };
} // namespace Kans
