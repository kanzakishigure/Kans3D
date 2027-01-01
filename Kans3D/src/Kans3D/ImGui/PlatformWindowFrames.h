#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <functional>
#include "Kans3D/Core/WindowGeometry.h"

struct ImGuiViewport;

namespace Kans::PlatformWindowFrames
{
    // ImGui platform windows (the OS windows of floating ImGui windows) that draw the Kans3D titlebar.
    // Install wraps the platform backend's Platform_CreateWindow / Platform_DestroyWindow: every platform window
    // `framed` accepts when it is created is marked framed and, on Windows, gets the native frame of the main
    // window (Win32WindowFrame: Snap, Snap Layouts on maximize, Win+arrows, edge resizing, shadow), whose hit test
    // asks the layout set with SetHitTest. Elsewhere the window keeps ImGui's own move and resize.
    using FramedPredicate = std::function<bool(ImGuiViewport*)>;
    // In the platform window's client pixels.
    using HitTest = std::function<TitlebarHit(int x, int y)>;

    // Call after the platform backend is initialised; Uninstall before it shuts down. Platform windows that
    // already exist are checked too.
    KANS_API void Install(FramedPredicate framed);
    KANS_API void Uninstall();
    bool IsInstalled();
    // Checks the existing platform windows again: ImGui hands a platform window from a floating panel to the dock
    // node that hosts it after it was created. Call once a frame after the windows were submitted.
    KANS_API void Refresh();

    // Whether the viewport's platform window draws the Kans3D titlebar.
    bool IsFramed(const ImGuiViewport* viewport);
    // Whether it has the native frame (Windows): Windows then owns its maximize button and its blank titlebar.
    KANS_API bool HasNativeFrame(const ImGuiViewport* viewport);
    // The titlebar layout the window procedure asks; an empty function makes the whole window client.
    KANS_API void SetHitTest(const ImGuiViewport* viewport, HitTest hitTest);
    // The maximize button's hover and press as Windows reports them.
    KANS_API TitlebarButtonState GetButtonState(const ImGuiViewport* viewport);
    // The colour of the native window edge (Windows 11), as the main window's.
    KANS_API void SetWindowEdgeColor(float r, float g, float b);

    // Window commands on a platform window; nothing without the GLFW platform backend.
    KANS_API void Minimize(ImGuiViewport* viewport);
    KANS_API void ToggleMaximize(ImGuiViewport* viewport);
    KANS_API bool IsMaximized(const ImGuiViewport* viewport);
} // namespace Kans::PlatformWindowFrames
