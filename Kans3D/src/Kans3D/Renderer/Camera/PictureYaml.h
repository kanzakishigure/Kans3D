#pragma once
#include <stdexcept>
#include <yaml-cpp/yaml.h>
#include "Picture.h"

namespace Kans
{
    inline YAML::Node EncodePicture(const PictureSettings& settings)
    {
        YAML::Node node;
        node["Mode"]   = int(settings.Mode);
        node["Filter"] = int(settings.Filter);
        node["UI"]     = int(settings.UI);
        node["Width"]  = settings.Width;
        node["Height"] = settings.Height;
        for (int i = 0; i < 4; ++i)
            node["Bars"].push_back(settings.Bars[i]);
        node["Expand"]        = settings.Expand;
        node["SnapSprites"]   = settings.SnapSprites;
        node["SnapCamera"]    = settings.SnapCamera;
        node["SnapText"]      = settings.SnapText;
        node["SnapParticles"] = settings.SnapParticles;
        return node;
    }

    inline PictureSettings DecodePicture(const YAML::Node& node, bool strict = false)
    {
        if (strict && !node.IsMap())
            throw std::invalid_argument("Expected picture settings");
        const auto read = [strict, &node](const char* key, auto fallback) {
            const YAML::Node value = node[key];
            using T                = decltype(fallback);
            if (!strict || !value)
                return value.as<T>(fallback);
            try
            {
                return value.as<T>();
            }
            catch (const YAML::Exception&)
            {
                throw std::invalid_argument(std::string("Invalid picture ") + key);
            }
        };
        PictureSettings settings;
        settings.Mode   = PictureMode(read("Mode", 0));
        settings.Filter = PictureFilter(read("Filter", 0));
        settings.UI     = PictureUI(read("UI", 0));
        settings.Width  = read("Width", settings.Width);
        settings.Height = read("Height", settings.Height);
        if (const YAML::Node bars = node["Bars"])
        {
            if (strict && (!bars.IsSequence() || bars.size() != 4))
                throw std::invalid_argument("Expected four picture bar color values");
            try
            {
                for (int i = 0; i < 4; ++i)
                    settings.Bars[i] = strict ? bars[i].as<float>() : bars[i].as<float>(settings.Bars[i]);
            }
            catch (const YAML::Exception&)
            {
                throw std::invalid_argument("Invalid picture bar color");
            }
        }
        settings.Expand        = read("Expand", false);
        settings.SnapSprites   = read("SnapSprites", false);
        settings.SnapCamera    = read("SnapCamera", false);
        settings.SnapText      = read("SnapText", false);
        settings.SnapParticles = read("SnapParticles", false);
        if (strict && !settings.Valid())
        {
            if (unsigned(settings.Mode) > unsigned(PictureMode::FixedHeight))
                throw std::invalid_argument("Invalid picture mode");
            if (unsigned(settings.Filter) > unsigned(PictureFilter::Smooth))
                throw std::invalid_argument("Invalid picture filter");
            if (unsigned(settings.UI) > unsigned(PictureUI::InPicture))
                throw std::invalid_argument("Invalid picture UI placement");
            if (glm::any(glm::isnan(settings.Bars)) || glm::any(glm::isinf(settings.Bars)))
                throw std::invalid_argument("Invalid picture bar color");
            if (!settings.Width || settings.Width > 16384)
                throw std::invalid_argument("Invalid picture width");
            throw std::invalid_argument("Invalid picture height");
        }
        return settings.Valid() ? settings : PictureSettings {};
    }
} // namespace Kans
