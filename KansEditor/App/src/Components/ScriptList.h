#pragma once
#include <imgui.h>
#include "KansEditorCore/Script/ScriptTools.h"
#include "Panels/Scene/PropertiesPanel.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/Picker.h"

namespace Kans
{
    // The class name, then its namespace dimmed: a narrow box cuts off the namespace.
    inline bool ScriptClassCombo(const char* id, const std::string& name)
    {
        const auto   dot   = name.rfind('.');
        const auto   label = name.empty() ? std::string("Select...") : name.substr(dot + 1);
        const float  width = ImGui::CalcItemWidth();
        const auto&  style = ImGui::GetStyle();
        const ImVec2 at    = ImGui::GetCursorScreenPos();
        auto*        draw  = ImGui::GetWindowDrawList();
        ImGui::SetNextItemWidth(width);
        const bool open = ImGui::BeginCombo(id, label.c_str(), ImGuiComboFlags_HeightLarge);
        if (dot != name.npos)
        {
            const float left  = at.x + style.FramePadding.x + ImGui::CalcTextSize(label.c_str()).x + style.ItemSpacing.x;
            const float right = at.x + width - ImGui::GetFrameHeight();
            if (left < right)
            {
                const ImVec4 clip {left, at.y, right, at.y + ImGui::GetFrameHeight()};
                draw->AddText(nullptr, 0.0f, {left, at.y + style.FramePadding.y}, ImGui::GetColorU32(ImGuiCol_TextDisabled),
                              name.c_str(), name.c_str() + dot, 0.0f, &clip);
            }
        }
        if (!open && !name.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            ImGui::SetTooltip("%s", name.c_str());
        return open;
    }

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
            bool chosen = Picker::Row(label.c_str(), name == current);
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
        if ((ImGui::IsWindowAppearing() | Picker::Filter()) && panel)
            panel->ScriptError.clear();
        auto result = ScriptList(classes, Picker::Text(), current);
        if (panel && panel->NewScript)
            NewScriptItem(*panel, Picker::Text(), slot);
        return result;
    }
} // namespace Kans
