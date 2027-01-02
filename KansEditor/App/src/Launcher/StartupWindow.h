#pragma once

#ifdef _WIN32
#include <windows.h>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <thread>
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Platform/Windows/Win32InputMethod.h"

namespace Kans
{
    // Renderer initialization, scene creation and the first frame need the editor
    // thread. Keep the visible loading window independent of that thread's queue.
    class StartupWindow
    {
    public:
        explicit StartupWindow(const std::filesystem::path& project) :
            m_Title(project.empty() ? L"Kans3D Editor" : project.stem().wstring() + L" - Kans3D Editor"),
            m_Thread([this] { Run(); })
        {}

        ~StartupWindow()
        {
            m_Done = true;
            m_Thread.join();
        }

        void Update(const std::string& label, float progress)
        {
            std::lock_guard lock(m_Mutex);
            m_Status = std::filesystem::u8path(label).wstring() + L"   " + std::to_wstring(int(progress * 100)) + L"%";
        }

        bool Cancelled() const { return m_Cancelled; }

    private:
        void Run()
        {
            RECT area {};
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
            const int width = MulDiv(420, GetDpiForSystem(), 96), height = MulDiv(120, GetDpiForSystem(), 96);
            HWND      window = CreateWindowExW(WS_EX_APPWINDOW,
                                               L"STATIC",
                                               m_Title.c_str(),
                                               WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN | SS_WHITERECT | SS_NOTIFY,
                                               (area.left + area.right - width) / 2,
                                               (area.top + area.bottom - height) / 2,
                                               width,
                                               height,
                                               nullptr,
                                               nullptr,
                                               nullptr,
                                               nullptr);
            if (!window)
            {
                CORE_ERROR("Cannot show startup progress (Windows error {})", GetLastError());
                return;
            }
            Win32InputMethod::Enable(window, false);
            RECT client {};
            GetClientRect(window, &client);
            HWND label = CreateWindowExW(0,
                                         L"STATIC",
                                         nullptr,
                                         WS_CHILD | WS_VISIBLE | SS_CENTER | SS_CENTERIMAGE | SS_NOPREFIX,
                                         0,
                                         0,
                                         client.right,
                                         client.bottom,
                                         window,
                                         nullptr,
                                         nullptr,
                                         nullptr);
            if (label)
                SendMessageW(label, WM_SETFONT, WPARAM(GetStockObject(DEFAULT_GUI_FONT)), FALSE);
            else
                CORE_WARN("Cannot create the startup label (Windows error {})", GetLastError());
            ShowWindow(window, SW_SHOW);
            std::wstring shown;
            while (!m_Done)
            {
                MSG message {};
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
                {
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
                if (!IsWindow(window))
                {
                    m_Cancelled = true;
                    return;
                }
                std::wstring status;
                {
                    std::lock_guard lock(m_Mutex);
                    status = m_Status;
                }
                if (status != shown)
                {
                    SetWindowTextW(label ? label : window, status.c_str());
                    shown = std::move(status);
                }
                MsgWaitForMultipleObjectsEx(0, nullptr, 32, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            }
            DestroyWindow(window);
        }

        const std::wstring m_Title;
        std::mutex         m_Mutex;
        std::wstring       m_Status = L"Starting the editor...";
        std::atomic_bool   m_Done {false}, m_Cancelled {false};
        std::thread        m_Thread;
    };
} // namespace Kans
#endif
