#pragma once
#include <cstring>
#include <string>
#include <imgui.h>
#include <imgui_internal.h>
#include "UI/Widgets/EditorIcons.h"

// The search box and rows of every list that picks one thing (an asset, an entity, a component, a script). While something
// is typed, the first row that is left is highlighted and Enter picks it; an entry for "nothing" shows only while the box
// is empty.
namespace Kans::Picker
{
    // One list is open at a time. The rows belong to the popup that drew the box.
    struct State
    {
        char    Text[128] {};
        ImGuiID Window = 0;
        int     Frame  = -1;
        bool    Enter = false, HasFirst = false;
    };
    inline State& Current()
    {
        static State state;
        return state;
    }

    // The box at the top of the list; it starts empty and focused. True when its text changed.
    inline bool Filter(const char* hint = ICON_FA_MAGNIFYING_GLASS "  Search")
    {
        auto&          state = Current();
        const ImGuiID  id    = ImGui::GetID("##filter");
        if (ImGui::IsWindowAppearing())
        {
            state.Text[0] = 0;
            ImGui::SetKeyboardFocusHere();
        }
        state.Window   = ImGui::GetCurrentWindow()->RootWindow->ID;
        state.Frame    = ImGui::GetFrameCount();
        state.HasFirst = false;
        state.Enter    = ImGui::GetActiveID() == id &&
                      (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
        ImGui::SetNextItemWidth(-FLT_MIN);
        // The list follows every letter, also inside a field that takes its text only when it is confirmed.
        ImGui::PushItemFlag(ImGuiItemFlags_LiveEditOnInputText, true);
        const bool edited = ImGui::InputTextWithHint("##filter", hint, state.Text, sizeof(state.Text));
        ImGui::PopItemFlag();
        return edited;
    }
    inline const char* Text() { return Current().Text; }
    inline bool        Empty() { return !Current().Text[0]; }
    inline bool        Matches(const std::string& name)
    {
        return Empty() || ImStristr(name.c_str(), nullptr, Current().Text, nullptr) != nullptr;
    }

    // ImGui::Selectable as a row of the list below the box; a plain one anywhere else.
    inline bool Row(const char* label, bool selected, ImGuiSelectableFlags flags = 0, ImVec2 size = {})
    {
        auto&      state = Current();
        const bool first = !Empty() && !state.HasFirst && state.Frame == ImGui::GetFrameCount() &&
                           state.Window == ImGui::GetCurrentWindow()->RootWindow->ID;
        if (first)
            state.HasFirst = true;
        const bool clicked = ImGui::Selectable(label, selected, first ? flags | ImGuiSelectableFlags_Highlight : flags, size);
        if (clicked || !first || !state.Enter)
            return clicked;
        if (!(flags & ImGuiSelectableFlags_NoAutoClosePopups))
            ImGui::CloseCurrentPopup();
        return true;
    }
    // The entry that picks nothing (or a default).
    inline bool None(const char* label, bool selected) { return Empty() && ImGui::Selectable(label, selected); }
} // namespace Kans::Picker
