#pragma once
#ifdef _WIN32
#include <windows.h>

#include <commctrl.h>
#include <imgui_internal.h>
#include <imm.h>
#include <cmath>

namespace Kans::Win32InputMethod
{
    inline constexpr wchar_t GameField[] = L"Kans.GameTextField";

    // Detach the context instead of changing its language or conversion mode.
    // Windows shares the default context across windows of the same thread.
    inline void Enable(HWND window, bool typing)
    {
        auto context = ImmGetContext(window);
        if (context)
        {
            if (!typing && ImmGetCompositionStringW(context, GCS_COMPSTR, nullptr, 0) >= 0)
                ImmNotifyIME(context, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
            ImmReleaseContext(window, context);
            if (!typing)
                ImmAssociateContext(window, nullptr);
        }
        else if (typing)
            ImmAssociateContextEx(window, nullptr, IACE_DEFAULT);
    }

    inline LRESULT CALLBACK Focus(HWND window, UINT message, WPARAM key, LPARAM flags, UINT_PTR id, DWORD_PTR)
    {
        if (message == WM_KILLFOCUS)
            Enable(window, false);
        if (message == WM_NCDESTROY)
            RemoveWindowSubclass(window, Focus, id);
        return DefSubclassProc(window, message, key, flags);
    }

    inline void Update()
    {
        const auto& data = ImGui::GetCurrentContext()->PlatformImeData;
        for (auto* viewport : ImGui::GetPlatformIO().Viewports)
        {
            auto window = static_cast<HWND>(viewport->PlatformHandleRaw);
            if (!window)
                continue;
            const bool      focused  = GetFocus() == window;
            const bool      field    = focused && data.WantTextInput && viewport->ID == data.ViewportId;
            const DWORD_PTR active   = field ? ImGui::GetActiveID() : 0;
            DWORD_PTR       previous = 0;
            if (!GetWindowSubclass(window, Focus, 0, &previous) || active != previous)
            {
                // Two text boxes in one HWND can exchange focus without WM_KILLFOCUS.
                if (previous)
                    Enable(window, false);
                if (!SetWindowSubclass(window, Focus, 0, active))
                    OutputDebugStringW(L"Kans3D could not track text input focus.\n");
            }
            Enable(window, field || (focused && GetPropW(window, GameField)));
            if (field && data.WantVisible)
            {
                const POINT caret {LONG(std::lround(data.InputPos.x - viewport->Pos.x)),
                                   LONG(std::lround(data.InputPos.y - viewport->Pos.y))};
                const LONG  bottom = caret.y + LONG(std::ceil(data.InputLineHeight));
                if (auto context = ImmGetContext(window))
                {
                    COMPOSITIONFORM composition {CFS_FORCE_POSITION, caret, {}};
                    CANDIDATEFORM   candidate {
                        0, CFS_EXCLUDE, {caret.x, bottom}, {caret.x, caret.y, caret.x + 1, bottom}};
                    ImmSetCompositionWindow(context, &composition);
                    ImmSetCandidateWindow(context, &candidate);
                    ImmReleaseContext(window, context);
                }
            }
        }
    }
} // namespace Kans::Win32InputMethod
#endif
