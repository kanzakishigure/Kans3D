#pragma once
#include <imgui.h>
#include <imgui_internal.h>
#include "UI/Docking/PanelManager.h"

namespace Kans
{
    inline const ImGuiPayload* AcceptPanelDrop(const char* type, ImGuiDragDropFlags flags = 0)
    {
        const auto* payload = ImGui::AcceptDragDropPayload(type, flags);
        if (payload && payload->IsDelivery())
            ImGui::SetWindowFocus();
        return payload;
    }

    inline void RevealFocusedPanel(PanelManager& panels, ImGuiWindow* previous)
    {
        auto* drawer  = panels.DrawerWindow();
        auto* focused = GImGui->NavWindow;
        if (!drawer || !previous || !focused || previous->RootWindow != drawer->RootWindow)
            return;
        auto* target = focused->RootWindow;
        if (target != drawer->RootWindow && target->Viewport == drawer->Viewport &&
            !(target->Flags & ImGuiWindowFlags_Popup) && target->Rect().Overlaps(drawer->Rect()))
            panels.CloseDrawer();
    }
} // namespace Kans
