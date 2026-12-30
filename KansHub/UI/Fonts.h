#pragma once
#include <imgui.h>
#include <filesystem>
#include <string>

namespace Kans::Hub
{
    // In Fluent.ttf, each outline occupies one em of the original 20-unit SVG view box.
    enum class Icon : ImWchar
    {
        Folder = 0xe000,
        FolderFilled,
        Cube,
        CubeFilled,
        Board,
        BoardFilled,
        Sync,
        SyncFilled,
        Download,
        DownloadFilled,
        Settings,
        SettingsFilled,
        Pin,
        PinFilled,
        Open,
        Search,
        Down,
        Expand,
        Next,
        Grid,
        List,
        Add,
        More,
        Minus,
        Maximize,
        Restore,
        Close,
        Info,
        Undo,
        Check,
        Play,
        Pause,
        None
    };

    struct Fonts
    {
        ImFont *Regular, *Bold, *Icons;
    };

    Fonts LoadFonts(const std::filesystem::path& folder,
                    std::string&                 message,
                    const char*                  latin   = "Segoe UI",
                    const char*                  chinese = "Microsoft JhengHei UI");
} // namespace Kans::Hub
