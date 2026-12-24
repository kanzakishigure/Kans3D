#pragma once
#include <imgui_internal.h>
#include <string>

namespace Kans
{
    // One open combo at a time. Search the displayed name, including its source file.
    inline auto AssetChoiceFilter()
    {
        static char search[128] {};
        if (ImGui::IsWindowAppearing())
        {
            search[0] = 0;
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##search", "Search", search, sizeof(search));
        return [](const std::string& label) {
            return !search[0] || ImStristr(label.c_str(), nullptr, search, nullptr);
        };
    }
}
