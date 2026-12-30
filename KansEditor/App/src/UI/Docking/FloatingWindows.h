#pragma once
#include <imgui.h>
#include <imgui_internal.h>
#include <set>
#include <unordered_map>
#include <vector>
#include "KansEditorCore/UI/TitlebarRegions.h"
#include "UI/Windows/Titlebar.h"

namespace Kans
{
    // Floating panel windows are OS windows of their own with the Kans3D titlebar (as in Unreal): the window's top
    // band is as tall as the main window's titlebar, its panel tabs stand on the left (a dragged tab docks), its
    // blank area moves the window, and minimize, maximize and close sit on the right. Close closes every panel in
    // the window; a tab's own close button only that panel. On Windows the band is the window's caption for the
    // native frame (PlatformWindowFrames).
    class FloatingWindows
    {
    public:
        // Every floating window its own OS window, also over the main window; floating windows' tab bars as tall
        // as the band, without a close button of their own. Call once per ImGui context.
        static void Configure(ImGuiIO& io);
        static bool IsConfigured();

        // Whether the viewport's OS window is a floating panel window (it draws this titlebar).
        static bool HasTitlebar(const ImGuiViewport* viewport);
        // ImGui::Begin for a panel window: docked in a floating window, its tab row is the band's height (as the
        // tab bar ImGui lays out for it), so its content starts below the band.
        static bool BeginWindow(const char* name, bool* open, ImGuiWindowFlags flags = 0);
        // The height of `node`'s tab bar: the band in a floating window, ImGui's frame height elsewhere.
        static float TabBarHeight(const ImGuiDockNode* node);
        static bool  IsFloating(const ImGuiDockNode* node);

        // Closes the panels of the windows whose close button was clicked. Call after ImGui::NewFrame, before the
        // panels begin.
        void ApplyPending();
        // Lays out, publishes and draws the titlebar of every floating window. Call after the panels.
        void Update();

        // The titlebar of the floating window whose root dock node is `root`, in screen pixels (null when none),
        // and the window its buttons are drawn in; for tests.
        const FloatingTitlebarLayout* Layout(ImGuiID root) const;
        static ImGuiWindow*           ButtonsWindow(ImGuiID root);

    private:
        void DrawButtons(ImGuiDockNode* root, const FloatingTitlebarLayout& layout);
        void PlaceOnMonitor(ImGuiDockNode* root);

        std::unordered_map<ImGuiID, FloatingTitlebarLayout> m_Layouts;
        std::vector<ImGuiID>                                m_PendingClose;
        std::set<ImGuiID>                                   m_Placed; // Clamped onto a monitor once.
        Titlebar                                            m_Titlebar;
    };
} // namespace Kans
