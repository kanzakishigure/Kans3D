#pragma once
#include "DockCollapse.h"
#include "DockDropOverlay.h"
#include "FloatingWindows.h"

namespace Kans
{
    // One per ImGui context. A floating window can outlive the layout it came from.
    class EditorWindows
    {
    public:
        void BeginFrame()
        {
            DockCollapse::ApplyMinimumHeight();
            m_Floating.ApplyPending();
            m_DockDrop.ApplyPending();
        }

        void DrawOverlays()
        {
            if (FloatingWindows::IsConfigured())
                m_Floating.Update();
            m_DockDrop.Update();
        }

        const FloatingWindows& Floating() const { return m_Floating; }
        const DockDropOverlay& DockDrop() const { return m_DockDrop; }

    private:
        FloatingWindows m_Floating;
        DockDropOverlay m_DockDrop;
    };
} // namespace Kans
