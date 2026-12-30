#pragma once
#include <fstream>
#include <map>
#include <cctype>
#include <nlohmann/json.hpp>
#include "Kans3D/Script/ScriptEngine.h"
#include "ScenePlaySession.h"
namespace Kans
{
    inline void QueueScriptedInput(ScenePlaySession&     play,
                                   const nlohmann::json& events,
                                   std::shared_ptr<void> owner,
                                   std::string (*suggest)(const std::string&, const nlohmann::json&) = nullptr)
    {
        namespace fs = std::filesystem;
        using J      = nlohmann::json;
        auto Require = [](bool valid, const std::string& reason) {
            if (!valid)
                throw std::invalid_argument(reason);
        };
        using Event = ScenePlaySession::DeviceEvent;
        using Kind  = Event::Kind;
        std::vector<Event> queue;

        Require(events.is_array() && !events.empty() && events.size() <= 512, "Supply 1 to 512 events");
        for (auto item : events)
        {
            if (item.contains("action"))
            {
                J mapping;
                if (item.contains("mapping"))
                {
                    auto root     = fs::canonical(play.GetProjectRoot());
                    auto file     = fs::weakly_canonical(root / fs::u8path(item.at("mapping").get<std::string>()));
                    auto relative = file.lexically_relative(root);
                    Require(!relative.empty() && *relative.begin() != ".." && fs::is_regular_file(file) &&
                                fs::file_size(file) <= 1048576,
                            "Use a project input mapping file up to 1 MiB");
                    mapping = J::parse(std::ifstream(file), nullptr, false);
                }
                else
                {
                    auto action = item.at("action").get<std::string>();
                    mapping     = J::parse(ScriptEngine::ProjectCommand("action:" + action), nullptr, false);
                    Require(mapping.is_object() && mapping.contains("bindings"),
                            "Unknown or ambiguous action " + action);
                }
                Require(mapping.is_object() && mapping.contains("bindings") && mapping.contains("name"),
                        "Expected a saved input action with name and bindings");
                Require(item.at("action") == mapping.at("name"),
                        "Unknown action. Did you mean " + mapping.at("name").dump() + "?");
                auto& binding = mapping.at("bindings").at(item.value("binding", size_t(0)));
                auto  control = binding.at("control").get<int>();
                Require(control >= 0 && control <= 2 && binding.value("pad", 0) == 0,
                        "Choose a key, mouse button or first gamepad button binding");
                item[control == 0 ? "key" : control == 1 ? "button" : "padButton"] = binding.at("code");
            }
            const float at = item.value("at", 0.f), hold = item.value("hold", 0.f);
            Require(at >= 0 && at <= 600 && hold >= 0 && hold <= 600, "at and hold must be 0 to 600 seconds");
            Event event {Kind::Key, play.GetPlayTime() + at, 0, glm::vec2(0)};
            if (item.contains("pointer") || item.contains("wheel"))
            {
                event.Device = item.contains("pointer") ? Kind::Pointer : Kind::Wheel;
                auto& pair   = item.at(event.Device == Kind::Pointer ? "pointer" : "wheel");
                event.Value  = {pair.at(0).get<float>(), pair.at(1).get<float>()};
                Require(!hold, "Use hold for keys, buttons or axes");
            }
            else
            {
                using Codes                = std::map<std::string, int>;
                static const Codes keys    = {{"Space", 32},
                                              {"Apostrophe", 39},
                                              {"Comma", 44},
                                              {"Minus", 45},
                                              {"Period", 46},
                                              {"Slash", 47},
                                              {"D0", 48},
                                              {"D1", 49},
                                              {"D2", 50},
                                              {"D3", 51},
                                              {"D4", 52},
                                              {"D5", 53},
                                              {"D6", 54},
                                              {"D7", 55},
                                              {"D8", 56},
                                              {"D9", 57},
                                              {"Semicolon", 59},
                                              {"Equal", 61},
                                              {"A", 65},
                                              {"B", 66},
                                              {"C", 67},
                                              {"D", 68},
                                              {"E", 69},
                                              {"F", 70},
                                              {"G", 71},
                                              {"H", 72},
                                              {"I", 73},
                                              {"J", 74},
                                              {"K", 75},
                                              {"L", 76},
                                              {"M", 77},
                                              {"N", 78},
                                              {"O", 79},
                                              {"P", 80},
                                              {"Q", 81},
                                              {"R", 82},
                                              {"S", 83},
                                              {"T", 84},
                                              {"U", 85},
                                              {"V", 86},
                                              {"W", 87},
                                              {"X", 88},
                                              {"Y", 89},
                                              {"Z", 90},
                                              {"LeftBracket", 91},
                                              {"Backslash", 92},
                                              {"RightBracket", 93},
                                              {"GraveAccent", 96},
                                              {"World1", 161},
                                              {"World2", 162},
                                              {"Escape", 256},
                                              {"Enter", 257},
                                              {"Tab", 258},
                                              {"Backspace", 259},
                                              {"Insert", 260},
                                              {"Delete", 261},
                                              {"Right", 262},
                                              {"Left", 263},
                                              {"Down", 264},
                                              {"Up", 265},
                                              {"PageUp", 266},
                                              {"PageDown", 267},
                                              {"Home", 268},
                                              {"End", 269},
                                              {"CapsLock", 280},
                                              {"ScrollLock", 281},
                                              {"NumLock", 282},
                                              {"PrintScreen", 283},
                                              {"Pause", 284},
                                              {"F1", 290},
                                              {"F2", 291},
                                              {"F3", 292},
                                              {"F4", 293},
                                              {"F5", 294},
                                              {"F6", 295},
                                              {"F7", 296},
                                              {"F8", 297},
                                              {"F9", 298},
                                              {"F10", 299},
                                              {"F11", 300},
                                              {"F12", 301},
                                              {"F13", 302},
                                              {"F14", 303},
                                              {"F15", 304},
                                              {"F16", 305},
                                              {"F17", 306},
                                              {"F18", 307},
                                              {"F19", 308},
                                              {"F20", 309},
                                              {"F21", 310},
                                              {"F22", 311},
                                              {"F23", 312},
                                              {"F24", 313},
                                              {"F25", 314},
                                              {"KP0", 320},
                                              {"KP1", 321},
                                              {"KP2", 322},
                                              {"KP3", 323},
                                              {"KP4", 324},
                                              {"KP5", 325},
                                              {"KP6", 326},
                                              {"KP7", 327},
                                              {"KP8", 328},
                                              {"KP9", 329},
                                              {"KPDecimal", 330},
                                              {"KPDivide", 331},
                                              {"KPMultiply", 332},
                                              {"KPSubtract", 333},
                                              {"KPAdd", 334},
                                              {"KPEnter", 335},
                                              {"KPEqual", 336},
                                              {"LeftShift", 340},
                                              {"LeftControl", 341},
                                              {"LeftAlt", 342},
                                              {"LeftSuper", 343},
                                              {"RightShift", 344},
                                              {"RightControl", 345},
                                              {"RightAlt", 346},
                                              {"RightSuper", 347},
                                              {"Menu", 348},
                                              {"Shift", 340},
                                              {"Control", 341}};
                static const Codes buttons = {{"Left", 0},
                                              {"Right", 1},
                                              {"Middle", 2},
                                              {"Button3", 3},
                                              {"Button4", 4},
                                              {"Button5", 5},
                                              {"Button6", 6},
                                              {"Button7", 7}};
                static const Codes pads    = {{"A", 0},
                                              {"B", 1},
                                              {"X", 2},
                                              {"Y", 3},
                                              {"LeftBumper", 4},
                                              {"RightBumper", 5},
                                              {"Back", 6},
                                              {"Start", 7},
                                              {"Guide", 8},
                                              {"LeftStick", 9},
                                              {"RightStick", 10},
                                              {"Up", 11},
                                              {"Right", 12},
                                              {"Down", 13},
                                              {"Left", 14}};
                static const Codes axes    = {
                    {"LeftX", 0}, {"LeftY", 1}, {"RightX", 2}, {"RightY", 3}, {"LeftTrigger", 4}, {"RightTrigger", 5}};
                auto code = [&](const char* field, const Codes& names, int first, int last) {
                    const auto& value = item.at(field);
                    if (value.is_number_integer() && value >= first && value <= last)
                        return value.get<int>();
                    auto name = value.is_string() ? value.get<std::string>() : value.dump();
                    if (name.size() == 1)
                    {
                        name[0] = char(std::toupper(static_cast<unsigned char>(name[0])));
                        if (&names == &keys && name[0] >= 32 && name[0] <= 126)
                            return int(name[0]);
                    }
                    if (auto it = names.find(name); it != names.end())
                        return it->second;
                    J options = J::array();
                    for (auto& entry : names)
                        options.push_back(entry.first);
                    throw std::invalid_argument(std::string("Unknown ") + field + " " + name +
                                                (suggest ? suggest(name, options) : std::string()) + " Use " +
                                                std::to_string(first) + " to " + std::to_string(last) + " or " +
                                                options.dump());
                };
                if (item.contains("key"))
                    event.Code = code("key", keys, 32, 348);
                else if (item.contains("button"))
                {
                    event.Device = Kind::Button;
                    event.Code   = code("button", buttons, 0, 7);
                }
                else if (item.contains("padButton"))
                {
                    event.Device = Kind::PadButton;
                    event.Code   = code("padButton", pads, 0, 14);
                }
                else
                {
                    Require(item.contains("axis"), "Expected key, button, pointer, wheel, padButton or axis");
                    event.Device = Kind::Axis;
                    event.Code   = code("axis", axes, 0, 5);
                }
                event.Value.x = item.value("value", 1.f);
                Require(event.Device == Kind::Axis ? std::abs(event.Value.x) <= 1 :
                                                     event.Value.x == 0 || event.Value.x == 1,
                        "Use 1 to press, 0 to release or -1 to 1 for axes");
            }
            queue.push_back(event);
            if (hold > 0)
            {
                event.GeneratedRelease = true;
                event.Time += hold;
                event.Value.x = 0;
                queue.push_back(event);
            }
        }
        play.QueueInput(std::move(owner), std::move(queue));
    }
} // namespace Kans
