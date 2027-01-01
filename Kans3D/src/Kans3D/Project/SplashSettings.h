#pragma once
#include <filesystem>
#include <glm/glm.hpp>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Core/Base/Api.h"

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
        bool                  EngineLogo  = true;

        KANS_API bool operator==(const SplashSettings& other) const;
        KANS_API void Validate() const;
        KANS_API YAML::Node            Save() const;
        static KANS_API SplashSettings Load(const YAML::Node& node);
    };
} // namespace Kans
