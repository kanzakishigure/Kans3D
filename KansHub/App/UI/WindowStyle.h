#pragma once
#include <cstdint>

namespace Kans::Hub::WindowStyle
{
    constexpr uint32_t Color(unsigned red, unsigned green, unsigned blue)
    {
        return red | (green << 8) | (blue << 16) | 0xff000000u;
    }

    constexpr auto Canvas = Color(30, 30, 33), Ink = Color(234, 234, 237), Muted = Color(181, 182, 192),
                   Line = Color(60, 60, 66), Track = Color(15, 15, 18), Accent = Color(119, 184, 255),
                   Hover = Color(68, 68, 76), CloseHover = Color(204, 34, 49), Quiet = Color(54, 54, 58);
    constexpr int Title = 24, Group = 19, Body = 15, Detail = 14;
    constexpr char Latin[] = "Segoe UI", Chinese[] = "Microsoft JhengHei UI";
}
