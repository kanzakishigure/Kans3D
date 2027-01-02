#include "KansEditorCore/UI/TitlebarRegions.h"

namespace Kans
{
    void TitlebarRegions::Begin(const TitlebarRect& band)
    {
        m_Recording.HasBand     = true;
        m_Recording.Band        = band;
        m_Recording.HasMaximize = false;
        m_Recording.Clients.clear();
    }

    void TitlebarRegions::AddClient(const TitlebarRect& rect) { m_Recording.Clients.push_back(rect); }

    void TitlebarRegions::SetMaximize(const TitlebarRect& rect)
    {
        m_Recording.HasMaximize = true;
        m_Recording.Maximize    = rect;
    }

    void TitlebarRegions::Publish() { m_Published = m_Recording; }

    void TitlebarRegions::Clear()
    {
        m_Recording = {};
        m_Published = {};
    }

    TitlebarHit TitlebarRegions::HitTest(float x, float y) const
    {
        const auto& layout = m_Published;
        if (!layout.HasBand || !layout.Band.Contains(x, y))
            return TitlebarHit::Client;
        if (layout.HasMaximize && layout.Maximize.Contains(x, y))
            return TitlebarHit::Maximize;
        for (const auto& client : layout.Clients)
            if (client.Contains(x, y))
                return TitlebarHit::Client;
        return TitlebarHit::Caption;
    }

    namespace
    {
        // As IM_ROUND, which the titlebar drawing uses.
        float Round(float value) { return float(int(value + 0.5f)); }
    } // namespace

    TitlebarButtonRects LayoutTitlebarButtons(const TitlebarRect& band, float width, float height)
    {
        const float left = band.MaxX - width * 3.0f;
        const auto  cell = [&](float x) { return TitlebarRect {Round(x), band.MinY, Round(x + width), band.MinY + height}; };
        TitlebarButtonRects rects {cell(left), cell(left + width), cell(left + width * 2.0f)};
        rects.Close.MaxX = rects.Close.MaxX > band.MaxX ? rects.Close.MaxX : band.MaxX; // No gap at the window's edge.
        return rects;
    }

    FloatingTitlebarLayout LayoutFloatingTitlebar(const TitlebarRect&        window,
                                                  float                      bandHeight,
                                                  float                      buttonWidth,
                                                  float                      buttonHeight,
                                                  std::vector<TitlebarRect> tabs)
    {
        FloatingTitlebarLayout layout;
        layout.Band    = {window.MinX, window.MinY, window.MaxX, window.MinY + bandHeight};
        layout.Buttons = LayoutTitlebarButtons(layout.Band, buttonWidth, buttonHeight);
        layout.Tabs    = std::move(tabs);
        return layout;
    }

    TitlebarPart FloatingTitlebarPartAt(const FloatingTitlebarLayout& layout, float x, float y)
    {
        if (!layout.Band.Contains(x, y))
            return TitlebarPart::Outside;
        if (layout.Buttons.Minimize.Contains(x, y))
            return TitlebarPart::Minimize;
        if (layout.Buttons.Maximize.Contains(x, y))
            return TitlebarPart::Maximize;
        if (layout.Buttons.Close.Contains(x, y))
            return TitlebarPart::Close;
        for (const auto& tab : layout.Tabs)
            if (tab.Contains(x, y))
                return TitlebarPart::Tab;
        return TitlebarPart::Blank;
    }

    TitlebarHit FloatingTitlebarHit(const FloatingTitlebarLayout& layout, float x, float y)
    {
        switch (FloatingTitlebarPartAt(layout, x, y))
        {
            case TitlebarPart::Blank: return TitlebarHit::Caption;
            case TitlebarPart::Maximize: return TitlebarHit::Maximize;
            default: return TitlebarHit::Client;
        }
    }

    bool ShowsWindowEdge(bool customTitlebar, bool maximized, bool nativeEdge, float width, float height)
    {
        return customTitlebar && !maximized && !nativeEdge && width > 0.0f && height > 0.0f;
    }
} // namespace Kans
