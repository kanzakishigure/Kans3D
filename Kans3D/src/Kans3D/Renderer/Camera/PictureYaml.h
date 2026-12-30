#pragma once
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

    inline PictureSettings DecodePicture(const YAML::Node& node)
    {
        PictureSettings settings;
        settings.Mode   = PictureMode(node["Mode"].as<int>(0));
        settings.Filter = PictureFilter(node["Filter"].as<int>(0));
        settings.UI     = PictureUI(node["UI"].as<int>(0));
        settings.Width  = node["Width"].as<uint32_t>(settings.Width);
        settings.Height = node["Height"].as<uint32_t>(settings.Height);
        if (const YAML::Node bars = node["Bars"])
            for (int i = 0; i < 4; ++i)
                settings.Bars[i] = bars[i].as<float>(settings.Bars[i]);
        settings.Expand        = node["Expand"].as<bool>(false);
        settings.SnapSprites   = node["SnapSprites"].as<bool>(false);
        settings.SnapCamera    = node["SnapCamera"].as<bool>(false);
        settings.SnapText      = node["SnapText"].as<bool>(false);
        settings.SnapParticles = node["SnapParticles"].as<bool>(false);
        return settings.Valid() ? settings : PictureSettings {};
    }
} // namespace Kans
