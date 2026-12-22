#pragma once
#include <imgui.h>
#include "KansEditorCore/ScriptTools.h"
#include "Panels/PropertiesPanel.h"
#include "UI/EditorIcons.h"

namespace Kans
{
    inline std::string
    ScriptList(const ScriptTools::Names& classes, const std::string& filter, const std::string& current)
    {
        auto results = ScriptTools::Search(classes, filter);
        if (results.empty())
            ImGui::TextDisabled(classes.empty() ? "No scripts" : "No matching scripts");
        for (const auto& name : results)
        {
            auto dot   = name.rfind('.');
            auto label = name.substr(dot + 1);
            ImGui::PushID(name.c_str());
            bool chosen = ImGui::Selectable(label.c_str(), name == current);
            if (dot != name.npos)
            {
                ImGui::SameLine(ImGui::GetStyle().WindowPadding.x + ImGui::CalcTextSize(label.c_str()).x +
                                ImGui::GetStyle().ItemSpacing.x);
                ImGui::TextDisabled("%.*s", int(dot), name.data());
            }
            ImGui::PopID();
            if (chosen)
                return name;
        }
        return {};
    }

    inline void NewScriptItem(PropertiesPanel& panel, const char* filter, uint64_t slot = 0)
    {
        ImGui::Separator();
        if (ImGui::Selectable(ICON_FA_PLUS u8"  New script\u2026", false, ImGuiSelectableFlags_NoAutoClosePopups))
        {
            panel.ScriptError = panel.NewScript(filter, slot);
            if (panel.ScriptError.empty())
                ImGui::CloseCurrentPopup();
        }
        if (!panel.ScriptError.empty())
            ImGui::TextWrapped("%s", panel.ScriptError.c_str());
    }

    inline std::string
    PickScript(ComponentUI& ui, const ScriptTools::Names& classes, const std::string& current, uint64_t slot = 0)
    {
        auto*       panel = dynamic_cast<PropertiesPanel*>(&ui);
        static char filter[128] {};
        if (ImGui::IsWindowAppearing())
        {
            filter[0] = 0;
            ImGui::SetKeyboardFocusHere();
            if (panel)
                panel->ScriptError.clear();
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputTextWithHint("##ScriptFilter", "Search", filter, sizeof(filter)) && panel)
            panel->ScriptError.clear();
        auto result = ScriptList(classes, filter, current);
        if (panel && panel->NewScript)
            NewScriptItem(*panel, filter, slot);
        return result;
    }
} // namespace Kans
