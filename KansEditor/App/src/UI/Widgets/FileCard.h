#pragma once
#include <algorithm>
#include <string>
#include <imgui.h>
#include "Kans3D/ImGui/EditorTheme.h"

namespace Kans::FileCard
{
    constexpr float DefaultIconSize = 88.0f;
    constexpr float Gap = 10.0f;

    struct Layout
    {
        float Icon = DefaultIconSize;
        bool Details = Icon >= 80.0f;
        float Width = Icon + 16.0f;
        float Height = Icon + 18.0f + ImGui::GetTextLineHeight() * (Details ? 2.0f : 1.0f);
        int Columns = std::max(1, int((ImGui::GetContentRegionAvail().x + Gap) / (Width + Gap)));

        ImVec2 IconStart(ImVec2 at) const { return {at.x + 8.0f, at.y + 7.0f}; }
        ImVec2 IconEnd(ImVec2 at) const { return {at.x + 8.0f + Icon, at.y + 7.0f + Icon}; }
        ImVec2 NameStart(ImVec2 at) const { return {at.x + 4.0f, IconEnd(at).y + 5.0f}; }
    };

    inline float Radius() { return EditorTheme::Px(6.0f); }

    inline void Background(ImVec2 at, ImVec2 end, bool hovered)
    {
        const auto& colors = EditorTheme::Colors();
        ImGui::GetWindowDrawList()->AddRectFilled(at, end, ImGui::GetColorU32(hovered ? colors.Hover : colors.Raised), Radius());
    }

    inline void Edge(ImVec2 at, ImVec2 end, ImU32 color)
    {
        ImGui::GetWindowDrawList()->AddRectFilled({at.x, end.y - EditorTheme::Px(3.0f)}, end,
                                                  color, Radius(), ImDrawFlags_RoundCornersBottom);
    }

    inline std::string Ellipsis(const std::string& text, float width)
    {
        if (ImGui::CalcTextSize(text.c_str()).x <= width)
            return text;
        const float dots = ImGui::CalcTextSize("...").x;
        size_t      lo = 0, hi = text.size();
        while (lo < hi)
        {
            const size_t mid = (lo + hi + 1) / 2;
            if (ImGui::CalcTextSize(text.substr(0, mid).c_str()).x + dots <= width)
                lo = mid;
            else
                hi = mid - 1;
        }
        // Do not cut inside a UTF-8 sequence.
        while (lo > 0 && (static_cast<unsigned char>(text[lo]) & 0xC0) == 0x80)
            --lo;
        return text.substr(0, lo) + "...";
    }
    inline void Label(const Layout& layout, ImVec2 at, const std::string& value, ImU32 color, bool second = false)
    {
        const auto text = Ellipsis(value, layout.Width - 8.0f);
        const float x = at.x + (layout.Width - ImGui::CalcTextSize(text.c_str()).x) * 0.5f;
        const float y = layout.NameStart(at).y + (second ? ImGui::GetTextLineHeight() + 1.0f : 0.0f);
        ImGui::GetWindowDrawList()->AddText({x, y}, color, text.c_str());
    }
}
