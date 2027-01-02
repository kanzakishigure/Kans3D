#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <vector>
#include "Kans3D/Core/WindowGeometry.h"

namespace Kans
{
    // A rectangle in window client coordinates; Min is inside, Max is not.
    struct TitlebarRect
    {
        float MinX = 0, MinY = 0, MaxX = 0, MaxY = 0;
        bool  Contains(float x, float y) const { return x >= MinX && x < MaxX && y >= MinY && y < MaxY; }
    };

    // What each part of a custom titlebar is to the window manager. A frame records the
    // band, its interactive items and the maximize button while it draws them, then
    // publishes; the window procedure hit-tests the last published layout, so it never
    // sees a half-built frame and never calls into the UI.
    class TitlebarRegions
    {
    public:
        // Starts recording a frame's band.
        KANS_EDITOR_API void Begin(const TitlebarRect& band);
        // Menus, the icon, the minimize and close buttons and other items the UI handles.
        KANS_EDITOR_API void AddClient(const TitlebarRect& rect);
        // The maximize button: Windows handles its hover and click (Snap Layouts).
        KANS_EDITOR_API void SetMaximize(const TitlebarRect& rect);
        // Makes the recorded frame the one HitTest answers from.
        KANS_EDITOR_API void Publish();
        // Forgets everything: no band, so every point is client.
        KANS_EDITOR_API void Clear();

        // Outside the band: client. Over the maximize button: maximize. Over an
        // interactive item: client. Any other point of the band drags the window.
        KANS_EDITOR_API TitlebarHit HitTest(float x, float y) const;

    private:
        struct Layout
        {
            bool                      HasBand = false;
            TitlebarRect              Band;
            bool                      HasMaximize = false;
            TitlebarRect              Maximize;
            std::vector<TitlebarRect> Clients;
        };
        Layout m_Recording, m_Published;
    };

    // The minimize, maximize and close buttons at the band's top right, `width` x `height` each (rounded to whole
    // pixels as they are drawn); the close button reaches the band's right edge.
    struct TitlebarButtonRects
    {
        TitlebarRect Minimize, Maximize, Close;
    };
    KANS_EDITOR_API TitlebarButtonRects LayoutTitlebarButtons(const TitlebarRect& band, float width, float height);

    // The title bar of a floating panel window: the top band of the window with its panel tabs on the left and the
    // window buttons on the right; the rest of the band (the blank area) moves the window.
    enum class TitlebarPart
    {
        Outside, // Below the band or outside the window.
        Blank,
        Tab,
        Minimize,
        Maximize,
        Close,
    };
    struct FloatingTitlebarLayout
    {
        TitlebarRect              Band;
        TitlebarButtonRects       Buttons;
        std::vector<TitlebarRect> Tabs;
    };
    // `window` is the floating window's rectangle, `tabs` the tabs drawn in its top band.
    KANS_EDITOR_API FloatingTitlebarLayout LayoutFloatingTitlebar(const TitlebarRect&       window,
                                                                  float                     bandHeight,
                                                                  float                     buttonWidth,
                                                                  float                     buttonHeight,
                                                                  std::vector<TitlebarRect> tabs);
    // The buttons cover any tab under them.
    KANS_EDITOR_API TitlebarPart FloatingTitlebarPartAt(const FloatingTitlebarLayout& layout, float x, float y);
    // What the window manager is told (the Win32 hit test): the blank area drags the window, the maximize button
    // is Windows' (Snap Layouts), tabs and the other buttons are the UI's.
    KANS_EDITOR_API TitlebarHit FloatingTitlebarHit(const FloatingTitlebarLayout& layout, float x, float y);

    // Whether a window that draws its own titlebar outlines its edge with a hairline: only while
    // restored without a native edge. A maximized window meets the screen edges and a minimized
    // one has no client area.
    KANS_EDITOR_API bool
    ShowsWindowEdge(bool customTitlebar, bool maximized, bool nativeEdge, float width, float height);
} // namespace Kans
