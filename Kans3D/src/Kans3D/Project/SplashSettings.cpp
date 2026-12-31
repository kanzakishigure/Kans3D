#include "kspch.h"
#include "SplashSettings.h"
#include "Kans3D/Core/Utilities/YamlFields.h"

namespace Kans
{
    bool SplashSettings::operator==(const SplashSettings& other) const
    {
        return Picture == other.Picture && Background == other.Background && Fit == other.Fit &&
               MinimumTime == other.MinimumTime && ProgressBar == other.ProgressBar && BarColour == other.BarColour;
    }

    void SplashSettings::Validate() const
    {
        if (!std::isfinite(MinimumTime) || MinimumTime < 0)
            throw std::runtime_error("Enter a minimum time of zero or more seconds");
        if (unsigned(Fit) >= std::size(SplashFitNames))
            throw std::runtime_error("Choose Centre, Whole or Fill");
        for (auto colour : {Background, BarColour})
            for (int i = 0; i < 3; ++i)
                if (!(colour[i] >= 0.f && colour[i] <= 1.f))
                    throw std::runtime_error("Choose a valid splash colour");
    }

    YAML::Node SplashSettings::Save() const
    {
        Validate();
        YAML::Node node;
        YAML::Node pictures(YAML::NodeType::Sequence);
        if (!Picture.empty())
            pictures.push_back(Picture.generic_u8string());
        node["Pictures"]    = pictures;
        node["Fit"]         = SplashFitNames[int(Fit)];
        node["MinimumTime"] = MinimumTime;
        node["ProgressBar"] = ProgressBar;
        for (int i = 0; i < 3; ++i)
        {
            node["Background"].push_back(Background[i]);
            node["BarColour"].push_back(BarColour[i]);
        }
        return node;
    }

    SplashSettings SplashSettings::Load(const YAML::Node& node)
    {
        SplashSettings value;
        if (!node)
            return value;
        if (!node.IsMap())
            throw std::runtime_error("Expected splash settings");
        YamlFields::Check(node, {"Pictures", "Fit", "MinimumTime", "ProgressBar", "Background", "BarColour"});
        if (const YAML::Node pictures = node["Pictures"])
        {
            if (!pictures.IsSequence() || pictures.size() > 1)
                throw std::runtime_error("This version supports one splash picture");
            if (pictures.size())
                value.Picture = std::filesystem::u8path(pictures[0].as<std::string>());
        }
        if (const YAML::Node fit = node["Fit"])
        {
            const auto name = fit.as<std::string>();
            value.Fit       = SplashFit(std::find(std::begin(SplashFitNames), std::end(SplashFitNames), name) -
                                        std::begin(SplashFitNames));
        }
        if (node["MinimumTime"])
            value.MinimumTime = node["MinimumTime"].as<float>();
        if (node["ProgressBar"])
            value.ProgressBar = node["ProgressBar"].as<bool>();
        auto read = [&](const char* name, glm::vec3& colour) {
            if (const YAML::Node rgb = node[name])
            {
                if (!rgb.IsSequence() || rgb.size() != 3)
                    throw std::runtime_error(std::string("Invalid splash colour ") + name);
                colour = {rgb[0].as<float>(), rgb[1].as<float>(), rgb[2].as<float>()};
            }
        };
        read("Background", value.Background);
        read("BarColour", value.BarColour);
        value.Validate();
        return value;
    }
} // namespace Kans
