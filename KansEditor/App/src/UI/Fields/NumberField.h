#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include <imgui.h>
#include <imgui_internal.h>

// Number fields that show plain digits: no exponent between 0.0001 and 9 999 999 and no trailing zeros.
namespace Kans::NumberField
{
    inline constexpr double Smallest = 0.0001, Largest = 9999999.0;

    // The printf format a value is shown with: `significant` digits without trailing zeros, but every digit before the
    // point and at least `decimals` behind it.
    inline std::string Format(double value, int decimals = 0, int significant = 5)
    {
        const double size = std::abs(value);
        if (!std::isfinite(value) || (size != 0 && (size < Smallest * 0.99999 || size > Largest)))
            return "%.4g";
        const int  finest = size == 0 ? 0 : std::clamp(significant - 1 - int(std::floor(std::log10(size))), 0, 9);
        const auto round  = [&](int digits) { return std::round(value * std::pow(10.0, digits)) / std::pow(10.0, digits); };
        int        digits = finest;
        while (digits > 0 && std::abs(round(digits - 1) - round(finest)) < std::pow(10.0, -finest - 2))
            --digits;
        return "%." + std::to_string(std::max(digits, decimals)) + "f";
    }
    inline std::string Text(double value, int significant = 5)
    {
        char text[64];
        std::snprintf(text, sizeof(text), Format(value, 0, significant).c_str(), value == 0 ? 0.0 : value);
        return text;
    }
    // The digits a drag of this speed needs: a dragged value is rounded to its format.
    inline int Decimals(double step)
    {
        int digits = 0;
        for (; digits < 6 && step > 0 && step < 0.99999; ++digits)
            step *= 10;
        return digits;
    }

    // ImGui::DragScalarN with a format for every component. The IDs of the components are those of DragFloat2..4.
    inline bool Drag(const char* id, float* values, int count = 1, float speed = 0.01f, float lower = 0.0f, float upper = 0.0f)
    {
        const auto component = [&](const char* label, float& value) {
            const bool active = ImGui::GetActiveID() == ImGui::GetID(label);
            const auto format = Format(value, active ? Decimals(speed) : 0);
            return ImGui::DragFloat(label, &value, speed, lower, upper, format.c_str());
        };
        if (count == 1)
            return component(id, values[0]);
        const float gap   = ImGui::GetStyle().ItemInnerSpacing.x;
        const float width = std::max(1.0f, std::floor((ImGui::CalcItemWidth() - gap * float(count - 1)) / float(count)));
        bool        edited = false;
        ImGui::BeginGroup();
        ImGui::PushID(id);
        for (int i = 0; i < count; ++i)
        {
            ImGui::PushID(i);
            if (i)
                ImGui::SameLine(0, gap);
            ImGui::SetNextItemWidth(width);
            edited |= component("", values[i]);
            ImGui::PopID();
        }
        ImGui::PopID();
        ImGui::EndGroup();
        return edited;
    }
    inline bool Slider(const char* id, float* value, float lower, float upper)
    {
        const bool active = ImGui::GetActiveID() == ImGui::GetID(id);
        const auto format = Format(*value, active ? Decimals((double(upper) - lower) / 1000) : 0);
        return ImGui::SliderFloat(id, value, lower, upper, format.c_str());
    }
} // namespace Kans::NumberField
