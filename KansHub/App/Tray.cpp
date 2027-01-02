#include "Tray.h"
#include <commctrl.h>
#include <algorithm>
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include "Pages.h"
#include "Instance.h"

namespace Kans::Hub
{
    Tray::Tray(GLFWwindow* window, Pages& pages, const std::wstring& property, decltype(&Shell_NotifyIconW) shell) :
        Window(window), View(pages), Property(property), Shell(shell)
    {
        IconData.cbSize           = sizeof(IconData);
        IconData.hWnd             = glfwGetWin32Window(window);
        IconData.uID              = Hint;
        IconData.uCallbackMessage = Callback;
        wcscpy_s(IconData.szTip, L"Kans Hub");
        if (!SetWindowSubclass(IconData.hWnd, Receive, 1, reinterpret_cast<DWORD_PTR>(this)))
            throw Error(Code::Io, "Cannot attach the Hub window.");
        if (!Property.empty() && !SetPropW(IconData.hWnd, Property.c_str(), HANDLE(1)))
        {
            RemoveWindowSubclass(IconData.hWnd, Receive, 1);
            throw Error(Code::Io, "Cannot register the Hub window.");
        }
        Add();
    }

    Tray::~Tray()
    {
        KillTimer(IconData.hWnd, Retry);
        if (!Property.empty())
            RemovePropW(IconData.hWnd, Property.c_str());
        RemoveWindowSubclass(IconData.hWnd, Receive, 1);
        for (auto id : {Hint, Installed, Failed})
        {
            IconData.uID = id;
            Shell(NIM_DELETE, &IconData);
        }
        if (IconData.hIcon)
            DestroyIcon(IconData.hIcon);
    }

    void Tray::Add()
    {
        auto icon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr),
                                                  L"GLFW_ICON",
                                                  IMAGE_ICON,
                                                  GetSystemMetrics(SM_CXSMICON),
                                                  GetSystemMetrics(SM_CYSMICON),
                                                  0));
        if (!icon)
            icon = CopyIcon(LoadIcon(nullptr, IDI_APPLICATION));
        if (IconData.hIcon)
            DestroyIcon(IconData.hIcon);
        IconData.hIcon = icon;
        RegisterIcon();
    }

    void Tray::Minimize()
    {
        Hidden = false;
        ShowWindow(IconData.hWnd, SW_SHOWMINNOACTIVE);
    }

    bool Tray::RegisterIcon()
    {
        IconData.uFlags      = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP | NIF_STATE;
        IconData.dwStateMask = NIS_HIDDEN;
        IconData.dwState     = 0;
        IconData.uVersion    = NOTIFYICON_VERSION_4;
        if ((Shell(NIM_MODIFY, &IconData) || Shell(NIM_ADD, &IconData)) && Shell(NIM_SETVERSION, &IconData))
        {
            KillTimer(IconData.hWnd, Retry);
            return true;
        }
        SetTimer(IconData.hWnd, Retry, 2000, nullptr);
        if (Hidden)
            Minimize();
        return false;
    }

    bool Tray::Notify(Notification id, const std::wstring& title, const std::wstring& detail)
    {
        // Windows reports the icon ID on activation, including clicks on older banners.
        if (IconData.uID != id)
        {
            IconData.uFlags  = NIF_STATE;
            IconData.dwState = NIS_HIDDEN;
            Shell(NIM_MODIFY, &IconData);
            IconData.uID = id;
            if (!RegisterIcon())
                return false;
        }
        IconData.uFlags      = NIF_INFO;
        IconData.dwInfoFlags = id == Failed ? NIIF_WARNING : NIIF_INFO;
        wcsncpy_s(IconData.szInfoTitle, title.c_str(), _TRUNCATE);
        wcsncpy_s(IconData.szInfo, detail.c_str(), _TRUNCATE);
        if (Shell(NIM_MODIFY, &IconData))
            return true;
        RegisterIcon();
        return false;
    }

    void Tray::PollHidden()
    {
        View.Picker.Poll();
        const bool running = View.Transferring();
        View.Poll();
        if (Hidden && running && !View.Transferring())
        {
            const auto& job     = View.Jobs[View.Active];
            const auto  version = L"Kans3D " + fs::u8path(job.Id).wstring();
            if (job.Done)
                Notify(Installed, L"Installation complete", version + L" is ready.");
            else if (!job.Failure.empty())
                Notify(
                    Failed, L"Installation failed", version + L" could not be installed. Open Downloads for details.");
        }
    }

    void Tray::Show()
    {
        View.CloseRequested = false;
        Hidden              = false;
        if (IsIconic(IconData.hWnd))
            glfwRestoreWindow(Window);
        glfwShowWindow(Window);
        SetForegroundWindow(IconData.hWnd);
        View.Redraw = true;
    }

    std::vector<const ProjectInfo*> Tray::Recent(const std::vector<ProjectInfo>& projects)
    {
        std::vector<const ProjectInfo*> recent;
        for (const auto& item : projects)
            if (!item.Missing && !item.Name.empty())
                recent.push_back(&item);
        std::stable_sort(recent.begin(), recent.end(), [](auto a, auto b) { return a->LastOpened > b->LastOpened; });
        return recent;
    }

    void Tray::Menu(POINT point)
    {
        auto menu = CreatePopupMenu();
        if (!menu)
            return;
        AppendMenuW(menu, MF_STRING, Open, L"Open Kans Hub");
        SetMenuDefaultItem(menu, Open, FALSE);
        const auto recent = Recent(View.Projects);
        if (!recent.empty())
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        for (size_t i = 0; i < recent.size() && i < 5; ++i)
        {
            auto name = fs::u8path(recent[i]->Name).wstring();
            for (size_t pos = 0; (pos = name.find(L'&', pos)) != std::wstring::npos; pos += 2)
                name.insert(pos, 1, L'&');
            AppendMenuW(menu, MF_STRING, Project + i, name.c_str());
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        if (std::any_of(View.Jobs.begin(), View.Jobs.end(), [](const Job& job) { return !job.Done; }))
            AppendMenuW(menu, MF_STRING, Toggle, View.Transferring() ? L"Pause downloads" : L"Resume downloads");
        AppendMenuW(menu, MF_STRING, Quit, L"Quit");
        SetForegroundWindow(IconData.hWnd);
        int choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, IconData.hWnd, nullptr);
        DestroyMenu(menu);
        PostMessageW(IconData.hWnd, WM_NULL, 0, 0);
        if (choice >= Project && choice - Project < recent.size())
        {
            Show();
            View.Open(recent[choice - Project]->File);
        }
        else if (choice)
            PostMessageW(IconData.hWnd, Command, choice, 0);
    }

    void Tray::Choose(WPARAM item)
    {
        if (item == Open)
            Show();
        else if (item == Quit)
        {
            if (View.Transferring())
            {
                Show();
                View.ConfirmQuit = true;
            }
            else
                glfwSetWindowShouldClose(Window, true);
        }
        else if (item == Toggle)
        {
            if (View.Transferring())
                View.Pause();
            else if (View.Active < View.Jobs.size() && !View.Jobs[View.Active].Done)
                View.Run(View.Active);
            else
                for (size_t i = 0; i < View.Jobs.size(); ++i)
                    if (!View.Jobs[i].Done)
                    {
                        View.Run(i);
                        break;
                    }
        }
        View.Redraw = true;
    }

    LRESULT Tray::ReceiveRequest(const COPYDATASTRUCT& packet)
    {
        if (packet.dwData == Instance::Launch && packet.cbData && packet.cbData <= 256 * 1024)
        {
            auto bytes = static_cast<const char*>(packet.lpData);
            Requests.push_back(Json::parse(bytes, bytes + packet.cbData).get<Names>());
            PostMessageW(IconData.hWnd, Command, Open, 0);
        }
        else if (packet.dwData == Instance::StopIdle || packet.dwData == Instance::PauseAndStop)
        {
            if (View.Transferring() && packet.dwData == Instance::StopIdle)
                return Instance::Downloading;
            EndMenu();
            View.Pause();
            glfwSetWindowShouldClose(Window, true);
            PostMessageW(IconData.hWnd, WM_NULL, 0, 0);
        }
        else
            return 0;
        return Instance::Accepted;
    }

    LRESULT CALLBACK Tray::Receive(HWND hwnd, UINT message, WPARAM key, LPARAM data, UINT_PTR, DWORD_PTR context)
    {
        auto& tray  = *reinterpret_cast<Tray*>(context);
        auto& pages = tray.View;
        try
        {
            if (tray.Restart && message == tray.Restart)
                tray.Add();
            else if (message == WM_TIMER && key == Retry)
                tray.RegisterIcon();
            else if (message == WM_COPYDATA && !tray.Property.empty() && data)
                return tray.ReceiveRequest(*reinterpret_cast<const COPYDATASTRUCT*>(data));
            else if (message == WM_CLOSE)
            {
                pages.CloseRequested = pages.Redraw = true;
                PostMessageW(hwnd, WM_NULL, 0, 0);
            }
            else if (message == WM_QUERYENDSESSION)
            {
                pages.PauseForSessionEnd();
                return TRUE;
            }
            else if (message == WM_ENDSESSION && !key)
            {
                pages.CancelSessionEnd();
                pages.Redraw = true;
                PostMessageW(hwnd, WM_NULL, 0, 0);
            }
            else if (message == WM_ENDSESSION && key)
            {
                pages.Pause();
                glfwSetWindowShouldClose(tray.Window, true);
                PostMessageW(hwnd, WM_NULL, 0, 0);
            }
            else if (message == Callback)
            {
                switch (LOWORD(data))
                {
                    case NIN_BALLOONUSERCLICK:
                        if (HIWORD(data) == Installed)
                            pages.Navigate(Page::Engines);
                        else if (HIWORD(data) == Failed)
                            pages.Navigate(Page::Downloads);
                        tray.Show();
                        break;
                    case NIN_SELECT:
                    case NIN_KEYSELECT:
                        tray.Show();
                        break;
                    case WM_CONTEXTMENU:
                        tray.Menu({short(LOWORD(key)), short(HIWORD(key))});
                        break;
                }
            }
            else if (message == Command)
                tray.Choose(key);
            else
                return DefSubclassProc(hwnd, message, key, data);
        }
        catch (const std::exception& error)
        {
            pages.Notify(error.what());
            tray.Show();
        }
        return 0;
    }

    void Tray::Activate(const Names& args)
    {
        if (args.size() == 2 && args[0] == "--project")
            View.OpenFromExplorer(fs::u8path(args[1]));
        if (args.size() == 2 && args[0] == "--components")
        {
            if (const auto* version = View.Find(args[1]); version && version->Managed)
                View.Configure(version->Id, true);
            else
                View.Navigate(Page::Engines);
        }
        if (args.size() == 2 && args[0] == "/ready")
            View.ReadyForProject(args[1]);
    }

    std::wstring Tray::Tooltip(const Job& job)
    {
        return L"Kans Hub - " + fs::u8path(job.Id).wstring() + L" " + std::to_wstring(int(100 * job.Ratio())) + L"%";
    }

    void Tray::Update()
    {
        if (!View.ProjectChoice.empty() && !View.Working() && View.Current != Page::Projects)
        {
            View.Navigate(Page::Projects);
            View.Redraw = true;
        }
        while (!Requests.empty() && View.CanActivate())
        {
            try
            {
                Activate(Requests.front());
            }
            catch (const std::exception& error)
            {
                View.Notify(error.what());
            }
            Requests.pop_front();
            View.Redraw = true;
        }
        if (std::exchange(View.CloseRequested, false))
        {
            if (!View.KeepRunning)
            {
                glfwSetWindowShouldClose(Window, true);
                return;
            }
            if (!RegisterIcon())
            {
                Minimize();
                return;
            }
            Hidden = true;
            glfwHideWindow(Window);
            if (!View.TrayHintShown &&
                Notify(Hint,
                       L"Kans Hub is still running",
                       L"To exit, right-click Kans Hub in the notification area and choose Quit."))
            {
                try
                {
                    View.RecordTrayHint();
                }
                catch (const std::exception& error)
                {
                    View.Notify(error.what());
                }
            }
        }
        const std::wstring tip = View.Transferring() ? Tooltip(View.Jobs[View.Active]) : L"Kans Hub";
        if (tip != IconData.szTip)
        {
            wcsncpy_s(IconData.szTip, tip.c_str(), _TRUNCATE);
            IconData.uFlags = NIF_TIP | NIF_SHOWTIP;
            if (!Shell(NIM_MODIFY, &IconData))
                RegisterIcon();
        }
    }
} // namespace Kans::Hub
