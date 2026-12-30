#pragma once
#include <imgui.h>
#include <cstdint>
#include <string>
#include <vector>
#include "Kans3D/ImGui/OffscreenSession.h"
struct ImGuiWindow;
namespace Kans
{
    struct CaptureControls
    {
        static float PreviewTime()
        {
            return OffscreenSession::Current ? OffscreenSession::Current->Time : float(ImGui::GetTime());
        }
        struct Item
        {
            std::string   Label;
            ImGuiWindow*  Window;
            ImGuiStorage* Storage;
            ImGuiID       Key;
            float         Y, Height;
        };
        static inline bool AssetPending = false;
        static inline std::vector<Item>* Items = nullptr;

        static void Record(const char* label, ImGuiID key = 0, float height = 0);
        static bool Tree(const char* label, ImGuiTreeNodeFlags flags = 0)
        {
            if (Items && !(flags & ImGuiTreeNodeFlags_Leaf))
                Record(label, ImGui::GetID(label));
            return ImGui::TreeNodeEx(label, flags);
        }

        static inline bool     PreviewLighting = false;
        static inline bool     HideOverlays = false;
        static inline uint64_t CameraID     = 0;
        static inline unsigned Width = 0, Height = 0;
    };
} // namespace Kans
