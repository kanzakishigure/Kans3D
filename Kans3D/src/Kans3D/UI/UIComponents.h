#pragma once
#include "Kans3D/Asset/Asset.h"
#include "Kans3D/Text/TextComponent.h"
namespace Kans
{
    enum class UIScreenMode
    {
        Overlay,
        Screen,
        Modal
    };
    struct UIScreenComponent
    {
        AssetID UI;
        int     SortOrder = 0;
        bool    Visible   = true;
        UIScreenMode Mode      = UIScreenMode::Overlay;
        std::string  InitialFocus;
        bool         CloseOnBack = true;
        bool         UseSafeArea = false;
    };
    inline bool operator==(const UIScreenComponent& a, const UIScreenComponent& b)
    {
        return a.UI == b.UI && a.SortOrder == b.SortOrder && a.Visible == b.Visible && a.Mode == b.Mode &&
               a.InitialFocus == b.InitialFocus && a.CloseOnBack == b.CloseOnBack && a.UseSafeArea == b.UseSafeArea;
    }
    inline bool operator!=(const UIScreenComponent& a, const UIScreenComponent& b) { return !(a == b); }
    struct UIWorldComponent
    {
        AssetID       UI;
        int           SortOrder = 0;
        bool          Visible   = true;
        glm::vec2     WorldSize {1.92f, 1.08f};
        TextBillboard Billboard   = TextBillboard::None;
        bool          AlwaysOnTop = false, DoubleSided = true;
        uint32_t      SortingLayer = 0;
        int           SortingOrder = 0;
    };
    inline bool operator==(const UIWorldComponent& a, const UIWorldComponent& b)
    {
        return a.SortingLayer == b.SortingLayer && a.SortingOrder == b.SortingOrder && a.UI == b.UI &&
               a.WorldSize == b.WorldSize && a.Billboard == b.Billboard && a.AlwaysOnTop == b.AlwaysOnTop &&
               a.DoubleSided == b.DoubleSided && a.SortOrder == b.SortOrder && a.Visible == b.Visible;
    }
    inline bool operator!=(const UIWorldComponent& a, const UIWorldComponent& b) { return !(a == b); }
} // namespace Kans
