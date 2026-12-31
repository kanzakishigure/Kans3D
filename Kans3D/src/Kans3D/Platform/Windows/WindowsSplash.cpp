#include "kspch.h"
#include "WindowsSplash.h"
#ifdef _WIN32
#include <imgui.h>
#include <windows.h>
#include <glm/gtc/packing.hpp>
#include <glm/packing.hpp>

namespace Kans
{
    namespace
    {
        BITMAPINFO Bitmap(glm::ivec2 size)
        {
            BITMAPINFO info {};
            info.bmiHeader = {sizeof(BITMAPINFOHEADER), size.x, -size.y, 1, 32, BI_RGB};
            return info;
        }

        struct Canvas
        {
            HDC     DC = CreateCompatibleDC(nullptr);
            HBITMAP Surface {};
            HGDIOBJ Previous {};
            void*   Data {};
            ~Canvas()
            {
                if (Previous)
                    SelectObject(DC, Previous);
                if (Surface)
                    DeleteObject(Surface);
                if (DC)
                    DeleteDC(DC);
            }
        };

        void Title(HDC dc, const WindowsSplash& splash)
        {
            const int width = splash.Size.x, height = splash.Size.y;
            const int side =
                (std::max)(1, int(std::round((std::min)({96.f * splash.Scale, width * .32f, height * .21f}))));
            auto name = std::filesystem::u8path(splash.Name).wstring();
            auto icon = splash.Icon.empty() ?
                            static_cast<HICON>(
                                LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, side, side, 0)) :
                            static_cast<HICON>(
                                LoadImageW(nullptr, splash.Icon.c_str(), IMAGE_ICON, side, side, LR_LOADFROMFILE));
            const bool hasIcon = icon != nullptr;
            if (hasIcon)
            {
                DrawIconEx(dc, (width - side) / 2, height / 2 - side * 2 / 3, icon, side, side, 0, nullptr, DI_NORMAL);
                DestroyIcon(icon);
            }
            const auto bg = splash.Settings.Background;
            SetTextColor(dc, glm::dot(bg, glm::vec3(.299f, .587f, .114f)) > .55f ? RGB(0, 0, 0) : RGB(255, 255, 255));
            SetBkMode(dc, TRANSPARENT);
            int  points = (std::max)(1, int(std::round(side * .30f)));
            RECT bounds {width / 20, hasIcon ? height / 2 + side / 2 : height / 4, width - width / 20, height * 3 / 4};
            for (;;)
            {
                auto       font     = CreateFontW(-points,
                                                  0,
                                                  0,
                                                  0,
                                                  FW_SEMIBOLD,
                                                  FALSE,
                                                  FALSE,
                                                  FALSE,
                                                  DEFAULT_CHARSET,
                                                  OUT_DEFAULT_PRECIS,
                                                  CLIP_DEFAULT_PRECIS,
                                                  ANTIALIASED_QUALITY,
                                                  DEFAULT_PITCH,
                                                  L"Segoe UI");
                auto       old      = SelectObject(dc, font);
                RECT       measured = bounds;
                const UINT flags    = DT_CENTER | DT_NOPREFIX | DT_WORDBREAK | DT_EDITCONTROL;
                DrawTextW(dc, name.c_str(), -1, &measured, flags | DT_CALCRECT);
                bool fits = (measured.bottom <= bounds.bottom &&
                             measured.right - measured.left <= bounds.right - bounds.left) ||
                            points <= 1;
                if (fits)
                {
                    if (!hasIcon)
                        bounds.top = (height - (measured.bottom - measured.top)) / 2;
                    DrawTextW(dc, name.c_str(), -1, &bounds, flags);
                }
                SelectObject(dc, old);
                DeleteObject(font);
                if (fits)
                    break;
                --points;
            }
        }

        template<class Fill>
        void Bar(const WindowsSplash& splash, float progress, Fill fill)
        {
            if (!splash.Settings.ProgressBar)
                return;
            auto       size = splash.Size;
            int        x = size.x / 4, y = size.y * 4 / 5;
            int        bottom = (std::min)(size.y, y + (std::max)(1, int(std::round(5 * splash.Scale))));
            const auto colour = splash.Settings.BarColour;
            fill(RECT {x, y, size.x - x, bottom}, glm::mix(splash.Settings.Background, colour, .25f));
            fill(RECT {x, y, x + int(std::round((size.x - 2 * x) * progress)), bottom}, colour);
        }
    } // namespace

    void WindowsSplash::Render(glm::ivec2 size, float scale, float centreScale)
    {
        Image = {};
        Size  = size;
        Scale = scale;
        Pixels.resize(size_t(size.x) * size.y);
        Canvas canvas;
        auto   info    = Bitmap(size);
        canvas.Surface = CreateDIBSection(canvas.DC, &info, DIB_RGB_COLORS, &canvas.Data, nullptr, 0);
        if (!canvas.DC || !canvas.Surface)
            throw std::runtime_error("Cannot create the splash bitmap");
        auto dc         = canvas.DC;
        canvas.Previous = SelectObject(dc, canvas.Surface);
        RECT area {0, 0, size.x, size.y};
        SetDCBrushColor(dc, glm::packUnorm4x8(glm::vec4(Settings.Background, 0)));
        FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        if (Picture.Pixels.empty())
            Title(dc, *this);
        else
        {
            const auto  source = Picture.Size;
            const auto  ratio  = glm::vec2(size) / glm::vec2(source);
            const float factor = Settings.Fit == SplashFit::Centre ? centreScale :
                                 Settings.Fit == SplashFit::Whole  ? glm::min(ratio.x, ratio.y) :
                                                                     glm::max(ratio.x, ratio.y);
            auto        extent = glm::max(glm::ivec2(1), glm::ivec2(glm::round(glm::vec2(source) * factor)));
            auto        start  = (size - extent) / 2;
            auto        input  = Bitmap(source);
            SetStretchBltMode(dc, HALFTONE);
            SetBrushOrgEx(dc, 0, 0, nullptr);
            if (!StretchDIBits(dc,
                               start.x,
                               start.y,
                               extent.x,
                               extent.y,
                               0,
                               0,
                               source.x,
                               source.y,
                               Picture.Pixels.data(),
                               &input,
                               DIB_RGB_COLORS,
                               SRCCOPY))
                throw std::runtime_error("Cannot draw the splash picture");
        }
        GdiFlush();
        std::memcpy(Pixels.data(), canvas.Data, Pixels.size() * 4);
    }

    void WindowsSplash::Paint(void* context, float progress) const
    {
        auto dc   = static_cast<HDC>(context);
        if (Pixels.empty())
        {
            RECT area {};
            GetClipBox(dc, &area);
            SetDCBrushColor(dc, glm::packUnorm4x8(glm::vec4(Settings.Background, 0)));
            FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            return;
        }
        auto info = Bitmap(Size);
        SetDIBitsToDevice(dc, 0, 0, Size.x, Size.y, 0, 0, 0, Size.y, Pixels.data(), &info, DIB_RGB_COLORS);
        Bar(*this, progress, [&](RECT rect, glm::vec3 rgb) {
            SetDCBrushColor(dc, glm::packUnorm4x8(glm::vec4(rgb, 0)));
            FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        });
    }

    void WindowsSplash::Draw(glm::vec2 position, float progress, float opacity, bool preview)
    {
        if (!Image)
        {
            TextureSpecification spec;
            spec.Width  = Size.x;
            spec.Height = Size.y;
            auto rgba   = Pixels;
            for (auto& pixel : rgba)
                pixel = 0xff000000u | ((pixel & 255) << 16) | (pixel & 0xff00) | ((pixel >> 16) & 255);
            Image = Texture2D::Create(spec, Buffer(rgba.data(), uint32_t(rgba.size() * 4)));
        }
        auto list = preview ? ImGui::GetWindowDrawList() : ImGui::GetBackgroundDrawList();
        list->AddImage(static_cast<ImTextureID>(Image->GetImGuiTextureID()),
                       {position.x, position.y},
                       {position.x + Size.x, position.y + Size.y},
                       {0, 0},
                       {1, 1},
                       IM_COL32(255, 255, 255, int(opacity * 255)));
        Bar(*this, progress, [&](RECT rect, glm::vec3 rgb) {
            list->AddRectFilled({position.x + rect.left, position.y + rect.top},
                                {position.x + rect.right, position.y + rect.bottom},
                                glm::packUnorm4x8(glm::vec4(rgb, opacity)));
        });
    }
} // namespace Kans
#endif
