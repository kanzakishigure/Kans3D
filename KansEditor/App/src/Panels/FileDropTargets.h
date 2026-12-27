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
    };
    // Only panels drawn this frame register a target. More specific items come last.
    inline std::vector<Target> Targets;
    inline void                Add(ImRect bounds, std::function<void(Paths, ImVec2)> accept)
    {
        const auto* window = ImGui::GetCurrentWindow();
        bounds.ClipWith(window->ClipRect);
        if (!window->SkipItems && !bounds.IsInverted())
            Targets.push_back({window->Viewport->ID, bounds, std::move(accept)});
    }
    inline bool Receive(ImGuiID viewport, ImVec2 point, Paths files)
    {
        for (auto it = Targets.rbegin(); it != Targets.rend(); ++it)
            if (it->Viewport == viewport && it->Bounds.Contains(point))
            {
                it->Accept(std::move(files), point);
                return true;
            }
        return false;
    }
} // namespace Kans::FileDropTargets
