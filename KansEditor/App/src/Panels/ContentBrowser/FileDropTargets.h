#pragma once
#include <imgui_internal.h>
#include <filesystem>
#include <functional>
#include <vector>

namespace Kans::FileDropTargets
{
    using Paths = std::vector<std::filesystem::path>;
    struct Target
    {
        ImGuiID                            Viewport;
        ImRect                             Bounds;
        std::function<void(Paths, ImVec2)> Accept;
        ImGuiID Window = 0;
    };
    // Only panels drawn this frame register a target. More specific items come last.
    inline std::vector<Target> Targets;
    inline void                Add(ImRect bounds, std::function<void(Paths, ImVec2)> accept)
    {
        const auto* window = ImGui::GetCurrentWindow();
        bounds.ClipWith(window->ClipRect);
        if (!window->SkipItems && !bounds.IsInverted())
            Targets.push_back({window->Viewport->ID, bounds, std::move(accept), window->ID});
    }
    inline bool Receive(ImGuiID viewport, ImVec2 point, Paths files)
    {
        ImGuiWindow* top = nullptr;
        if (auto* context = ImGui::GetCurrentContext())
        {
            if (ImGui::GetTopMostPopupModal())
                return false;
            // GLFW can deliver a drop before ImGui updates its mouse viewport.
            auto* saved = context->MouseViewport;
            context->MouseViewport = static_cast<ImGuiViewportP*>(ImGui::FindViewportByID(viewport));
            ImGuiWindow* under = nullptr;
            ImGui::FindHoveredWindowEx(point, true, &top, &under);
            context->MouseViewport = saved;
        }
        for (auto it = Targets.rbegin(); it != Targets.rend(); ++it)
            if (it->Viewport == viewport && it->Bounds.Contains(point) && (!it->Window || (top && top->ID == it->Window)))
            {
                it->Accept(std::move(files), point);
                return true;
            }
        return false;
    }
} // namespace Kans::FileDropTargets
