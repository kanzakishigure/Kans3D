#pragma once
#ifdef _WIN32
#include <windows.h>
#include <dwmapi.h>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <optional>
#include <thread>
#include "Kans3D/Core/Engine.h"
#include "Kans3D/Core/WindowGeometry.h"
#include "Kans3D/Core/Log/Log.h"
#include "../../../../KansHub/App/UI/WindowStyle.h"

namespace Kans
{
    struct StartupStatus
    {
        std::wstring Label = L"Starting the editor";
        int          Percent = -1;
        bool         CanOpen = false;

        bool Set(std::wstring label, float progress, bool canOpen)
        {
            const int percent = std::clamp(int(progress * 100), Percent, 100);
            if (label == Label && Percent == percent && CanOpen == canOpen)
                return false;
            Label = std::move(label);
            Percent = percent;
            CanOpen = canOpen;
            return true;
        }
    };

    class StartupWindow
    {
    public:
        explicit StartupWindow(std::wstring project, std::optional<WindowPlacement> placement = {}) :
            m_Project(std::move(project)),
            m_Thread([this, placement] { Run(placement); })
        {}

        ~StartupWindow()
        {
            m_Done = true;
            if (auto window = Handle())
            {
                PostMessageW(window, WM_CANCELMODE, 0, 0);
                PostMessageW(window, WM_APP, 0, 0);
            }
            m_Thread.join();
        }

        void Update(const std::string& label, float progress, bool canOpen = false)
        {
            std::lock_guard lock(m_Mutex);
            if (m_Status.Set(std::filesystem::u8path(label).wstring(), progress, canOpen))
                if (auto window = Handle())
                    PostMessageW(window, WM_APP, 0, 0);
        }

        HWND Handle() const { return m_Window.load(); }
        bool Cancelled() const { return m_Cancelled; }
        bool OpenNow() const { return m_Open; }

    private:
        int Px(int value) const { return MulDiv(value, m_Dpi, 96); }
        RECT Box(int x, int y, int width, int height) const
        {
            return {Px(x), Px(y), Px(x + width), Px(y + height)};
        }
        RECT CloseBox() const { return Box(440, 4, 36, 32); }
        RECT OpenBox() const { return Box(24, 112, 144, 32); }

        StartupStatus Status()
        {
            std::lock_guard lock(m_Mutex);
            return m_Status;
        }

        void Paint(HWND window, HDC screen)
        {
            using namespace Hub::WindowStyle;
            auto status = Status();
            auto area = Box(0, 0, 480, 220);
            auto dc = CreateCompatibleDC(screen);
            auto bitmap = CreateCompatibleBitmap(screen, area.right, area.bottom);
            auto saved = SelectObject(dc, bitmap);
            auto fill = [&](RECT rect, uint32_t color) {
                SetDCBrushColor(dc, color & 0xffffff);
                FillRect(dc, &rect, HBRUSH(GetStockObject(DC_BRUSH)));
            };
            fill(area, Line);
            RECT inside = area;
            InflateRect(&inside, -Px(1), -Px(1));
            fill(inside, Canvas);
            SetBkMode(dc, TRANSPARENT);
            auto text = [&](const std::wstring& value, RECT rect, int size, uint32_t color,
                            bool bold = false, UINT align = DT_LEFT) {
                auto font = CreateFontA(-Px(size), 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE,
                                        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                        DEFAULT_PITCH, Latin);
                auto previous = SelectObject(dc, font);
                SetTextColor(dc, color & 0xffffff);
                DrawTextW(dc, value.c_str(), int(value.size()), &rect,
                          DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX | align);
                SelectObject(dc, previous);
                DeleteObject(font);
            };
            DrawIconEx(dc, Px(24), Px(24), m_Logo, Px(32), Px(32), 0, nullptr, DI_NORMAL);
            text(L"Kans3D", Box(66, 24, 76, 32), Group, Ink, true);
            text(std::filesystem::u8path(EngineVersion).wstring(), Box(146, 26, 260, 32), Detail, Muted);
            text(m_Project, Box(24, 66, 432, 38), Title, Ink, true);
            if (status.CanOpen)
            {
                fill(OpenBox(), m_Hover == 2 ? Hover : Quiet);
                text(L"Open editor now", OpenBox(), Detail, Ink, true, DT_CENTER);
                if (m_Focus)
                {
                    auto rect = OpenBox();
                    InflateRect(&rect, -2, -2);
                    DrawFocusRect(dc, &rect);
                }
            }
            const bool measured = status.Percent >= 0;
            text(status.Label, Box(24, 156, measured ? 374 : 432, 28), Body, Muted);
            if (measured)
                text(std::to_wstring(status.Percent) + L"%", Box(404, 156, 52, 28), Body, Ink, false, DT_RIGHT);
            fill(Box(24, 192, 432, 4), Track);
            if (measured)
                fill(Box(24, 192, 432 * status.Percent / 100, 4), Accent);
            else
            {
                const int phase = int(GetTickCount64() / 3 % 720);
                fill(Box(24 + (phase > 360 ? 720 - phase : phase), 192, 72, 4), Accent);
            }
            if (m_Hover == 1)
                fill(CloseBox(), CloseHover);
            auto pen = CreatePen(PS_SOLID, Px(1), Ink & 0xffffff);
            auto oldPen = SelectObject(dc, pen);
            for (int side : {-1, 1})
            {
                MoveToEx(dc, Px(453), Px(20 - 5 * side), nullptr);
                LineTo(dc, Px(463) + 1, Px(20 + 5 * side) + side);
            }
            SelectObject(dc, oldPen);
            DeleteObject(pen);
            BitBlt(screen, 0, 0, area.right, area.bottom, dc, 0, 0, SRCCOPY);
            SelectObject(dc, saved);
            DeleteObject(bitmap);
            DeleteDC(dc);
        }

        int Button(POINT point)
        {
            auto close = CloseBox(), open = OpenBox();
            return PtInRect(&close, point) ? 1 : PtInRect(&open, point) && Status().CanOpen ? 2 : 0;
        }

        void Scale(HWND window, UINT dpi, int x, int y)
        {
            m_Dpi = dpi;
            m_Logo = HICON(LoadImageW(GetModuleHandleW(nullptr), L"GLFW_ICON", IMAGE_ICON, Px(32), Px(32), LR_SHARED));
            SendMessageW(window, WM_SETICON, ICON_BIG, LPARAM(m_Logo));
            SendMessageW(window, WM_SETICON, ICON_SMALL, LPARAM(m_Logo));
            SetWindowPos(window, nullptr, x, y, Px(480), Px(220), SWP_NOACTIVATE | SWP_NOZORDER);
        }

        LRESULT Message(HWND window, UINT msg, WPARAM key, LPARAM data)
        {
            POINT point {short(LOWORD(data)), short(HIWORD(data))};
            switch (msg)
            {
                case WM_ERASEBKGND: return 1;
                case WM_PAINT:
                {
                    PAINTSTRUCT paint {};
                    auto dc = BeginPaint(window, &paint);
                    Paint(window, dc);
                    EndPaint(window, &paint);
                    return 0;
                }
                case WM_PRINTCLIENT: Paint(window, HDC(key)); return 0;
                case WM_DPICHANGED:
                {
                    auto rect = reinterpret_cast<const RECT*>(data);
                    Scale(window, LOWORD(key), rect->left, rect->top);
                    break;
                }
                case WM_NCHITTEST:
                    ScreenToClient(window, &point);
                    return Button(point) ? HTCLIENT : HTCAPTION;
                case WM_MOUSEMOVE:
                {
                    TRACKMOUSEEVENT track {sizeof(track), TME_LEAVE, window};
                    TrackMouseEvent(&track);
                    int hovered = Button(point);
                    if (m_Hover == hovered)
                        return 0;
                    m_Hover = hovered;
                    break;
                }
                case WM_MOUSELEAVE: m_Hover = 0; break;
                case WM_LBUTTONDOWN:
                    m_Pressed = Button(point);
                    SetCapture(window);
                    return 0;
                case WM_LBUTTONUP:
                    ReleaseCapture();
                    if (m_Pressed && Button(point) == m_Pressed)
                    {
                        if (m_Pressed == 1)
                            m_Cancelled = true;
                        else
                            m_Open = true;
                    }
                    m_Pressed = 0;
                    return 0;
                case WM_CLOSE: m_Cancelled = true; return 0;
                case WM_KEYDOWN:
                    if (key == VK_ESCAPE)
                        m_Cancelled = true;
                    else if (Status().CanOpen)
                    {
                        if (key == VK_TAB)
                            m_Focus = true;
                        if (key == VK_RETURN || (m_Focus && key == VK_SPACE))
                            m_Open = true;
                    }
                    break;
                case WM_APP:
                {
                    const auto status = Status();
                    if (status.Percent >= 0)
                        KillTimer(window, 1);
                    const auto title = m_Project + L" - Kans3D Editor - " + status.Label;
                    DefWindowProcW(window, WM_SETTEXT, 0, LPARAM(title.c_str()));
                    break;
                }
                case WM_TIMER: break;
                default: return CallWindowProcW(m_Previous, window, msg, key, data);
            }
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }

        static LRESULT CALLBACK Procedure(HWND window, UINT msg, WPARAM key, LPARAM data)
        {
            auto self = reinterpret_cast<StartupWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
            return self->Message(window, msg, key, data);
        }

        void Run(std::optional<WindowPlacement> placement)
        {
            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            RECT rect {};
            if (placement)
                rect = {placement->X, placement->Y, placement->X + placement->Width, placement->Y + placement->Height};
            MONITORINFO monitor {sizeof(monitor)};
            GetMonitorInfoW(MonitorFromRect(&rect, MONITOR_DEFAULTTOPRIMARY), &monitor);
            auto area = monitor.rcWork;
            auto title = m_Project + L" - Kans3D Editor";
            HWND window = CreateWindowExW(WS_EX_APPWINDOW, L"STATIC", title.c_str(), WS_POPUP | WS_SYSMENU | SS_NOTIFY,
                                          area.left, area.top, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!window)
            {
                CORE_ERROR("Cannot show startup progress (Windows error {})", GetLastError());
                m_Open = true;
                return;
            }
            SetWindowLongPtrW(window, GWLP_USERDATA, LONG_PTR(this));
            m_Previous = WNDPROC(SetWindowLongPtrW(window, GWLP_WNDPROC, LONG_PTR(Procedure)));
            m_Dpi = GetDpiForWindow(window);
            Scale(window, m_Dpi, (area.left + area.right - Px(480)) / 2, (area.top + area.bottom - Px(220)) / 2);
            if (auto dwm = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
            {
                using Attribute = HRESULT(WINAPI*)(HWND, DWORD, const void*, DWORD);
                if (auto set = reinterpret_cast<Attribute>(GetProcAddress(dwm, "DwmSetWindowAttribute")))
                {
                    const DWORD round = 2;
                    set(window, 33, &round, sizeof(round));
                }
                using Extend = HRESULT(WINAPI*)(HWND, const MARGINS*);
                if (auto extend = reinterpret_cast<Extend>(GetProcAddress(dwm, "DwmExtendFrameIntoClientArea")))
                {
                    const MARGINS border {1, 1, 1, 1};
                    extend(window, &border);
                }
                FreeLibrary(dwm);
            }
            m_Window = window;
            SetTimer(window, 1, 40, nullptr);
            PostMessageW(window, WM_APP, 0, 0);
            ShowWindow(window, SW_SHOW);
            UpdateWindow(window);
            MSG message {};
            while (!m_Done && GetMessageW(&message, nullptr, 0, 0) > 0)
                DispatchMessageW(&message);
            m_Window = nullptr;
            DestroyWindow(window);
        }

        const std::wstring m_Project;
        std::mutex         m_Mutex;
        StartupStatus      m_Status;
        std::atomic<HWND>  m_Window {nullptr};
        std::atomic_bool   m_Done {false}, m_Cancelled {false}, m_Open {false};
        WNDPROC            m_Previous = nullptr;
        HICON              m_Logo = nullptr;
        UINT               m_Dpi = 96;
        int                m_Hover = 0, m_Pressed = 0;
        bool               m_Focus = false;
        std::thread        m_Thread;
    };
} // namespace Kans
#endif
