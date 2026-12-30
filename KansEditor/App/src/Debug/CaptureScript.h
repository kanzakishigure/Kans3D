#pragma once
#include <istream>
#include "../../../../Kans3D/vendor/json/single_include/nlohmann/json.hpp"

namespace Kans::Capture
{
    using Json = nlohmann::json;

    inline std::string Required(const Json& step, const char* field)
    {
        if (!step.contains(field) || !step[field].is_string() || step[field] == "")
            throw std::runtime_error(std::string("expected nonempty ") + field);
        return step[field];
    }

    inline int Count(const Json& step, const char* field, int limit = 1000000)
    {
        if (!step.contains(field) || !step[field].is_number_integer() || step[field] <= 0 || step[field] > limit)
            throw std::runtime_error(std::string("invalid ") + field);
        return step[field];
    }

    inline void Size(const Json& step)
    {
        Count(step, "width", 16384);
        Count(step, "height", 16384);
    }

    inline Json Parse(std::istream& stream)
    {
        auto doc = Json::parse(stream);
        if (doc.is_array())
            doc = Json {{"steps", doc}};
        if (!doc.contains("steps") || !doc["steps"].is_array() || doc["steps"].empty())
            throw std::runtime_error("expected nonempty steps array");
        if (!(doc.value("fixedDeltaTime", 1.0 / 60) > 0 && doc.value("fixedDeltaTime", 1.0 / 60) <= 1))
            throw std::runtime_error("invalid fixedDeltaTime");
        size_t index = 0;
        for (const auto& step : doc["steps"])
        {
            try
            {
                auto type = Required(step, "type");
                if (type == "openProject" || type == "openScene" || type == "selectAsset" || type == "openAssetEditor")
                {
                    Required(step, "path");
                    if (type == "openAssetEditor")
                    {
                        if (step.contains("host"))
                        {
                            auto host = step.at("host").get<std::string>();
                            if ((host != "main" && host != "window") || step.contains("dock") || step.contains("rect"))
                                throw std::runtime_error("expected host main or window without dock or rect");
                        }
                        for (auto key : {"width", "height"})
                            if (step.contains(key))
                            {
                                if (step.value("host", "") != "window")
                                    throw std::runtime_error("editor size requires host window");
                                Count(step, key, 16384);
                            }
                        auto dock = step.value("dock", "");
                        if (step.contains("dock") && dock != "floating" && dock != "tab")
                            throw std::runtime_error("invalid dock");
                        if (step.contains("rect"))
                        {
                            if (dock != "floating")
                                throw std::runtime_error("rect requires floating dock");
                            auto& rect = step["rect"];
                            Size(rect);
                            for (auto key : {"x", "y"})
                                if (!rect.at(key).is_number_integer() || rect[key] < 0 || rect[key] > 16384)
                                    throw std::runtime_error("invalid rect origin");
                        }
                    }
                }
                else if (type == "layout")
                    Required(step, step.contains("path") ? "path" : "preset");
                else if (type == "theme" || type == "openPanel" || type == "focusPanel" || type == "closePanel")
                    Required(step, "name");
                else if (type == "selectEntity")
                    Required(step, step.contains("path") ? "path" : "name");
                else if (type == "expandGroup" || type == "collapseGroup" || type == "scrollTo")
                {
                    Required(step, "label");
                    if (step.contains("panel"))
                        Required(step, "panel");
                    if (type == "scrollTo")
                    {
                        auto align = step.value("align", "top");
                        if (align != "top" && align != "center" && align != "bottom")
                            throw std::runtime_error("invalid align");
                    }
                }
                else if (type == "captureSize" || type == "windowSize" || type == "setViewportSize")
                    Size(step);
                else if (type == "scale")
                {
                    float value = step.at("value");
                    if (!(value > 0 && value <= 8))
                        throw std::runtime_error("invalid scale");
                }
                else if (type == "set2D")
                    step.at("enabled").get<bool>();
                else if (type == "setViewMode")
                    Required(step, "mode");
                else if (type == "setCamera")
                {
                    if (step.contains("entity"))
                        Required(step, "entity");
                    else
                        for (auto key : {"position", "rotation"})
                        {
                            auto values = step.at(key).get<std::vector<float>>();
                            if (values.size() != 3)
                                throw std::runtime_error(std::string("expected xyz ") + key);
                        }
                }
                else if (type == "serveEditor")
                    Count(step, "seconds", 300);
                else if(type=="toolCall")
                {
                    Required(step,"op");
                    if(step.contains("args")&&!step["args"].is_object())
                        throw std::runtime_error("Expected operation arguments");
                }
                else if(type=="editTag")
                    Required(step,"value");
                else if (type == "timelineRecord")
                    Required(step, "action");
                else if (type == "setTime")
                    step.at("seconds").get<double>();
                else if (type == "stepFrames" || type == "waitFrames")
                    Count(step, "n");
                else if (type == "waitUntil")
                {
                    auto condition = Required(step, "condition");
                    if (condition == "pathTracerSamples")
                        Count(step, "n");
                    else if (condition != "assetsLoaded" && condition != "shadersCompiled" &&
                             condition != "hitGroupsReady")
                        throw std::runtime_error("unknown condition " + condition);
                    if (step.contains("timeoutMs"))
                        Count(step, "timeoutMs", 86400000);
                }
                else if (type == "capture")
                {
                    Required(step, "file");
                    for (auto key : {"hideCursor", "hideOverlays"})
                        if (step.contains(key) && !step[key].is_boolean())
                            throw std::runtime_error(std::string("expected boolean ") + key);
                    if (step.contains("crop"))
                    {
                        auto& crop = step["crop"];
                        if (crop.contains("panel"))
                            Required(crop, "panel");
                        else
                        {
                            Size(crop);
                            for (auto key : {"x", "y"})
                                if (!crop.at(key).is_number_integer() || crop[key] < 0 || crop[key] > 16384)
                                    throw std::runtime_error("invalid crop origin");
                        }
                    }
                }
                else if (type != "play" && type != "pause")
                    throw std::runtime_error("unknown step " + type);
            }
            catch (const std::exception& error)
            {
                throw std::runtime_error("step " + std::to_string(index) + " " + error.what());
            }
            ++index;
        }
        return doc;
    }
} // namespace Kans::Capture
