#pragma once
#include <filesystem>
#include <functional>
#include <string>
struct GLFWwindow;
namespace Kans::Hub
{
    class Pages;
    namespace Setup
    {
        struct Maintenance;
    }
    using FrameObserver = std::function<void(GLFWwindow*, Pages&)>;
    struct WindowOptions
    {
        std::filesystem::path Home;
        std::string           PublicKey;
        int                   WorkWidth = 0, WorkHeight = 0;
        bool                  WaitForEvents = false;
        Setup::Maintenance*   Installer     = nullptr;
        std::string           ReadyVersion;
        std::filesystem::path ProjectChoice;
        bool                  OneFrame = false;
        std::string           ComponentsVersion;
#ifdef _WIN32
        std::wstring          InstanceProperty;
#endif
    };
    int  RunWindow(const std::filesystem::path& resources,
                   const FrameObserver&         observe      = {},
                   float                        displayScale = 0,
                   const WindowOptions&         options      = {});
    bool EditorSupported();
} // namespace Kans::Hub
