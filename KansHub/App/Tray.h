#pragma once
#include <windows.h>
#include <shellapi.h>
#include <deque>
#include <string>
#include "Engines/Hub.h"

struct GLFWwindow;
namespace Kans::Hub
{
    class Pages;
    struct Job;
    class Tray
    {
    public:
        static constexpr UINT Callback = WM_APP + 41, Command = WM_APP + 42;
        enum Notification : UINT
        {
            Hint = 1,
            Installed,
            Failed
        };
        static std::wstring                    Tooltip(const Job& job);
        static std::vector<const ProjectInfo*> Recent(const std::vector<ProjectInfo>& projects);
        enum Item
        {
            Open = 1,
            Toggle,
            Quit,
            Project
        };
        Tray(GLFWwindow*                  window,
             Pages&                       pages,
             const std::wstring&          property,
             decltype(&Shell_NotifyIconW) shell = Shell_NotifyIconW);
        ~Tray();
        Tray(const Tray&)            = delete;
        Tray& operator=(const Tray&) = delete;
        void  Update();
        void  PollHidden();
        bool  Hidden = false;

    private:
        GLFWwindow*                  Window;
        Pages&                       View;
        std::wstring                 Property;
        std::deque<Names>            Requests;
        NOTIFYICONDATAW              IconData {};
        decltype(&Shell_NotifyIconW) Shell;
        static constexpr UINT_PTR    Retry   = WM_APP + 43;
        UINT                         Restart = RegisterWindowMessageW(L"TaskbarCreated");
        bool                         Notify(Notification id, const std::wstring& title, const std::wstring& detail);
        bool                         RegisterIcon();
        void                         Minimize();
        void                         Add();
        void                         Show();
        void                         Menu(POINT point);
        void                         Choose(WPARAM item);
        LRESULT                      ReceiveRequest(const COPYDATASTRUCT& packet);
        void                         Activate(const Names& args);
        static LRESULT CALLBACK      Receive(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    };
} // namespace Kans::Hub
