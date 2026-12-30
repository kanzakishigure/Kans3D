#pragma once
#include "UI/Windows/AssetEditorWindow.h"
#include "UI/Widgets/EditorIcons.h"

namespace Kans
{
    inline AssetEditorWindow::Config SpriteEditorConfig()
    {
        return {"Sprite",
                "Sprite Editor",
                ICON_FA_IMAGE,
                {{"Sprite.View",
                  "Picture",
                  ICON_FA_IMAGE,
                  PanelDock::Center,
                  false,
                  ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar}}};
    }

    template<class Picture, class Details>
    void DrawSpritePanels(Picture picture, Details details)
    {
        const auto  space   = ImGui::GetContentRegionAvail();
        const float width   = ImGui::GetFontSize() * 24.f;
        const bool  stacked = space.x < width * 1.9f;
        const auto  canvas  = stacked ? ImVec2(0, space.y * .36f) : ImVec2(space.x - width, 0);
        if (ImGui::BeginChild("Picture", canvas, 0, ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar))
            picture();
        ImGui::EndChild();
        if (!stacked)
            ImGui::SameLine();
        if (ImGui::BeginChild("Details", {}, ImGuiChildFlags_Borders))
            details();
        ImGui::EndChild();
    }
} // namespace Kans
