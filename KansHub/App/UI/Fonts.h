#pragma once
#include "WindowStyle.h"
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
        None,
        Up, // Drawn by reflecting Down.
        Warning
    };

    struct Fonts
    {
        ImFont *Regular, *Bold, *Icons;
    };

    void  DrawFallback(ImDrawList& draw, ImVec2 pos, Icon icon, float pixels, float scale, ImU32 color);
    Fonts LoadFonts(const std::filesystem::path& folder,
                    std::string&                 message,
                    const char*                  latin   = WindowStyle::Latin,
                    const char*                  chinese = WindowStyle::Chinese);
} // namespace Kans::Hub
