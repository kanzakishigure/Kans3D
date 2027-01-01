#pragma once
#ifdef _WIN32
#include <commctrl.h>
#include <atomic>
#include <sstream>
#include "Kans3D/Asset/Storage/ExportKeys.h"
#include "Kans3D/Core/FileSystem/FileTrace.h"
#include "Kans3D/Core/WindowStartup.h"
#include "Kans3D/Project/ProjectFile.h"
#include "StartupLogo.h"
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include "Kans3D/Platform/Windows/WindowsSplash.h"

namespace Kans::Player
{
    struct OpeningCancelled
    {};

    class StartupWindow
    {
        StartupLogo                           Logo;
        bool                                  Prepared = false;
        std::chrono::steady_clock::time_point Start {};
        HWND                                  Native = nullptr;
        HICON                                 Large = nullptr, Caption = nullptr;
        bool                                  Painting = true;
        static LRESULT CALLBACK
        Procedure(HWND window, UINT message, WPARAM key, LPARAM data, UINT_PTR id, DWORD_PTR user)
        {
            auto& self = *reinterpret_cast<StartupWindow*>(user);
            if (message == WM_CLOSE)
            {
                self.Closed = true;
                self.Logo.RequestStop();
                ShowWindow(window, SW_HIDE);
            }
            if (message == WM_DESTROY)
                self.Logo.Cancel();
            if (message == WM_NCDESTROY)
            {
                RemoveWindowSubclass(window, Procedure, id);
                self.Native = nullptr;
            }
            if (message == WM_ERASEBKGND && self.Painting)
                return 1;
            if (message == WM_PAINT && self.Painting)
            {
                try
                {
                    if (self.Prepared && self.Logo.Complete(self.Splash, self.Start))
                        self.PictureShown();
                    if (self.Closed || self.Logo.Active())
                    {
                        // The worker refreshes the entire client area, including during a modal resize.
                        self.Logo.RequestPaint();
                        ValidateRect(window, nullptr);
                        return 0;
                    }
                    if (self.Prepared)
                        self.Resize();
                }
                catch (const std::exception& error)
                {
                    // Never unwind through the native event procedure.
                    self.Warning = error.what();
                    self.Splash.Pixels.clear();
                }
                PAINTSTRUCT paint {};
                auto        dc = BeginPaint(window, &paint);
                self.Splash.Paint(dc);
                EndPaint(window, &paint);
                return 0;
            }
            auto result = DefSubclassProc(window, message, key, data);
            if (self.Painting && (message == WM_SIZE || message == WM_DPICHANGED))
                InvalidateRect(window, nullptr, FALSE);
            return result;
        }

        void Redraw()
        {
            if (Native && !Closed && Painting && !IsIconic(Native))
                RedrawWindow(Native, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        }

    public:
        WindowsSplash                         Splash;
        std::atomic<bool>                     Closed {false};
        std::chrono::steady_clock::time_point Shown;
        std::string                           Warning;

        ~StartupWindow()
        {
            if (Native)
                RemoveWindowSubclass(Native, Procedure, 1);
            if (Large)
                DestroyIcon(Large);
            if (Caption)
                DestroyIcon(Caption);
        }

        std::optional<ProjectFile> Read()
        {
            auto resource = FindResourceW(nullptr, MAKEINTRESOURCEW(303), MAKEINTRESOURCEW(10));
            if (!resource)
                return {};
            const auto* data = static_cast<const char*>(LockResource(LoadResource(nullptr, resource)));
            if (!data)
                throw std::runtime_error("Cannot read the game window settings");
            const YAML::Node node = YAML::Load(std::string(data, SizeofResource(nullptr, resource)));
            ProjectFile      metadata;
            metadata.Name           = node["Name"].as<std::string>();
            metadata.GameResolution = {node["Width"].as<unsigned>(), node["Height"].as<unsigned>()};
            auto mode               = node["Mode"].as<unsigned>();
            if (mode > 2 || !metadata.GameResolution.x || !metadata.GameResolution.y ||
                metadata.GameResolution.x > 16384 || metadata.GameResolution.y > 16384)
                throw std::runtime_error("Invalid game window settings");
            metadata.WindowMode = GameWindowMode(mode);
            Splash.Settings     = SplashSettings::Load(node["Splash"]);
            return metadata;
        }

    private:
        static void Render(WindowsSplash& splash, glm::ivec2 size, float scale, std::string& warning)
        {
            try
            {
                splash.Render(size, scale);
            }
            catch (const std::exception& error)
            {
                if (splash.Picture.Pixels.empty())
                {
                    if (!splash.Settings.EngineLogo)
                        throw;
                    splash.Settings.EngineLogo = false;
                    CORE_WARN("Cannot resize the engine logo. {}", error.what());
                }
                else
                    warning = error.what();
                splash.Picture = {};
                splash.Render(size, scale);
            }
        }

        glm::ivec2 ClientSize() const
        {
            RECT rect {};
            GetClientRect(Native, &rect);
            return {rect.right, rect.bottom};
        }

    public:
        void Prepare(Window& window, const std::filesystem::path& directory)
        {
            const auto    size  = ClientSize();
            const auto    scale = GetDpiForWindow(Native) / 96.f;
            WindowsSplash splash;
            splash.Settings = Splash.Settings;
            splash.Name     = Splash.Name;
            std::string warning;
            const bool  animating = Logo.Active();
            RunStartupWork(&window, [&] {
                if (!splash.Settings.Picture.empty())
                {
                    try
                    {
                        bool development = false;
                        auto key         = ReadPlayerKey(development, PlayerContent::Splash);
                        auto path        = directory / "Splash.kpak";
                        auto reader      = PackageReader::Open(path, key, development);
                        FileTrace::Opened(path);
                        std::istringstream manifest(reader.Manifest());
                        int                width, height;
                        if (!(manifest >> width >> height) || width <= 0 || height <= 0)
                            throw std::runtime_error("Invalid picture dimensions");
                        auto pixels = reader.Read("Picture", PackageKind::SplashPicture);
                        if (uint64_t(width) * height * 4 != pixels.size())
                            throw std::runtime_error("Incomplete picture");
                        splash.Picture = {{width, height}, std::move(pixels)};
                    }
                    catch (const std::exception& error)
                    {
                        warning = error.what();
                    }
                }
                if (size.x > 0 && size.y > 0 && (!animating || !splash.Picture.Pixels.empty()))
                    Render(splash, size, scale, warning);
            });
            Splash   = std::move(splash);
            Warning  = std::move(warning);
            Prepared = true;
            if (!Logo.Active())
            {
                Redraw();
                PictureShown();
            }
        }

        void PictureShown()
        {
            Shown = std::chrono::steady_clock::now();
            if (!Splash.Picture.Pixels.empty())
            {
                CORE_INFO("Showing splash picture");
                Log::Flush();
            }
        }

        bool Animating()
        {
            if (Logo.Complete(Splash, Start))
            {
                Redraw();
                PictureShown();
            }
            return Logo.Active();
        }

        void Resize()
        {
            if (!Native || IsIconic(Native))
                return;
            const auto size  = ClientSize();
            const auto scale = GetDpiForWindow(Native) / 96.f;
            if (size.x > 0 && size.y > 0 && (Splash.Pixels.empty() || Splash.Size != size || Splash.Scale != scale))
                Render(Splash, size, scale, Warning);
        }

        void Show(GLFWwindow* handle, std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now())
        {
            Native = glfwGetWin32Window(handle);
            if (!SetWindowSubclass(Native, Procedure, 1, reinterpret_cast<DWORD_PTR>(this)))
                throw std::runtime_error("Cannot set up the game window");
            auto icon = [&](int kind, int metric) {
                int  size  = GetSystemMetricsForDpi(metric, GetDpiForWindow(Native));
                auto image = static_cast<HICON>(
                    LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, 0));
                if (image)
                    SendMessageW(Native, WM_SETICON, kind, reinterpret_cast<LPARAM>(image));
                return image;
            };
            Large   = icon(ICON_BIG, SM_CXICON);
            Caption = icon(ICON_SMALL, SM_CXSMICON);
            Start   = start;
            glfwShowWindow(handle);
            Redraw();
            if (Splash.Settings.EngineLogo && !Closed)
            {
                try
                {
                    Logo.Start(Native);
                }
                catch (const std::exception& error)
                {
                    CORE_WARN("Cannot start the engine logo. {}", error.what());
                    Splash.Settings.EngineLogo = false;
                }
            }
        }

        bool MinimumElapsed()
        {
            if (Animating())
                return false;
            return Splash.Picture.Pixels.empty() ||
                   std::chrono::duration<float>(std::chrono::steady_clock::now() - Shown).count() >=
                       Splash.Settings.MinimumTime;
        }

        void Presented() { Painting = false; }

        void Finish()
        {
            if (Native && RemoveWindowSubclass(Native, Procedure, 1))
                Native = nullptr;
            Splash = {};
        }
    };
} // namespace Kans::Player
#endif
