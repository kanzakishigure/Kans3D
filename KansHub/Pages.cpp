#include "Pages.h"
#include <imgui_internal.h>
#include <cmath>
#include <fstream>
#include <utility>
#ifdef _WIN32
#include <windows.h>
#endif
#include <stb_image.h>
#include <algorithm>
#include <GL/gl.h>
#include <GLFW/glfw3.h>
#include <misc/cpp/imgui_stdlib.h>

namespace Kans::Hub
{
    Pages::Pages(GLFWwindow* window, const fs::path& resources, const fs::path& home, const std::string& publicKey) :
        PageModel(home, publicKey), Window(window), Logo(resources / "KanslogoW.png")
    {
        auto fonts = LoadFonts(resources / "Fonts", Message);
        Regular    = fonts.Regular;
        Bold       = fonts.Bold;
        Icons      = fonts.Icons;
    }

    Pages::~Pages()
    {
        for (auto& pair : Textures)
            glDeleteTextures(1, &pair.second.Id);
    }

    ImVec2 Pages::At(float x, float y) const { return {std::round(x * Scale), std::round(Origin + y * Scale)}; }
    void   Pages::Symbol(float x, float y, Icon icon, float size, ImU32 color)
    {
        if (Icons && icon != Icon::None)
            Icons->RenderChar(ImGui::GetWindowDrawList(), std::round(size * Scale), At(x, y), color, ImWchar(icon));
    }

    void Pages::Box(float x, float y, float w, float h, ImU32 color, float radius, ImU32 border)
    {
        auto draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(At(x, y), At(x + w, y + h), color, radius * Scale);
        if (border)
        {
            auto  a = At(x, y), b = At(x + w, y + h);
            float stroke = std::max(1.f, std::round(Scale));
            float inset  = (stroke - 1) / 2;
            draw->AddRect({a.x + inset, a.y + inset}, {b.x - inset, b.y - inset}, border, radius * Scale, stroke);
        }
    }

    void Pages::Text(float              x,
                     float              y,
                     const std::string& value,
                     float              size,
                     ImU32              color,
                     bool               bold,
                     float              width,
                     bool               alignRight)
    {
        auto font   = bold ? Bold : Regular;
        auto pixels = std::round(size * Scale);
        auto pos    = At(x, y);
        auto draw   = ImGui::GetWindowDrawList();
        auto length = font->CalcTextSizeA(pixels, FLT_MAX, 0, value.c_str()).x;
        if (alignRight)
            pos.x -= std::round(length);
        if (width > 0 && (length > width * Scale || value.find_first_of("\r\n") != std::string::npos))
        {
            const char* end = nullptr;
            font->CalcTextSizeA(pixels,
                                std::max(0.f, width * Scale - Measure("…", size, bold) * Scale),
                                0,
                                value.c_str(),
                                nullptr,
                                &end);
            auto visible = std::string(value.c_str(), size_t(end - value.c_str()));
            visible      = visible.substr(0, visible.find_first_of("\r\n")) + "…";
            draw->AddText(font, pixels, pos, color, visible.c_str());
            if (ImGui::IsMouseHoveringRect(pos, {pos.x + width * Scale, pos.y + pixels}))
                ImGui::SetTooltip("%s", value.c_str());
        }
        else
            draw->AddText(font, pixels, pos, color, value.c_str());
    }

    float Pages::Measure(const std::string& value, float size, bool bold) const
    {
        return (bold ? Bold : Regular)->CalcTextSizeA(std::round(size * Scale), FLT_MAX, 0, value.c_str()).x / Scale;
    }

    Style::State Pages::ItemState() const
    {
        return {ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenOverlappedByItem),
                ImGui::IsItemActive(),
                ImGui::IsItemFocused() && ImGui::GetIO().NavVisible,
                (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0};
    }

    Style::Paint Pages::Animate(Style::Paint paint)
    {
        return Transitions[ImGui::GetItemID()].Update(paint, ImGui::GetTime(), ImGui::GetFrameCount(), Redraw);
    }

    bool Pages::Hit(const char* id, float x, float y, float width, float height)
    {
        const auto start = At(x, y), end = At(x + width, y + height);
        ImGui::SetCursorScreenPos(start);
        ImGui::PushStyleColor(ImGuiCol_NavCursor, ImU32(0));
        const bool clicked = ImGui::InvisibleButton(id, {end.x - start.x, end.y - start.y}, ImGuiButtonFlags_EnableNav);
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        Redraw |= clicked;
        return clicked;
    }

    bool Pages::Button(const char*        id,
                       float              x,
                       float              y,
                       float              width,
                       const std::string& label,
                       Icon               icon,
                       ImU32              color,
                       float              height,
                       ImU32              ink,
                       Icon               trailing,
                       float              opacity,
                       bool               interactive)
    {
        const bool clicked = interactive && Hit(id, x, y, width, height);
        auto       state   = interactive ? ItemState() : Style::State {};
        auto       kind    = icon == Icon::Close && height == Style::CaptionHeight && width == Style::CaptionWidth ?
                                 Style::Kind::Close :
                                 Style::Kind::Button;
        auto       paint   = Transitions[ImGui::GetID(id)].Update(
            Style::Colors(kind, state, color, ink), ImGui::GetTime(), ImGui::GetFrameCount(), Redraw);
        if (opacity < 1)
        {
            paint.Fill = Style::Fade(paint.Fill, opacity);
            paint.Text = Style::Fade(paint.Text, opacity);
            paint.Edge = Style::Fade(paint.Edge, opacity);
        }
        Box(x,
            y,
            width,
            height,
            paint.Fill,
            width == Style::CaptionWidth && height == Style::CaptionHeight ? 0 : Style::Radius,
            paint.Edge);
        const bool  bold = color == Blue;
        const float size =
            label.empty() || icon == Icon::Down || icon == Icon::Add ? Style::Symbol : Style::ButtonSymbol;
        const float leading = icon == Icon::None ? 0 : size + (label.empty() ? 0 : Style::Gap);
        const float suffix  = trailing == Icon::None ? 0 : Style::SmallSymbol + Style::Gap;
        const float space   = width - leading - suffix;
        const float start   = x + std::max(0.f, (space - Measure(label, Style::Body, bold)) / 2);
        Symbol(start, y + (height - size) / 2, icon, size, paint.Text);
        if (!label.empty())
            Text(start + leading, y + (height - Style::Body) / 2, label, Style::Body, paint.Text, bold, space);
        if (trailing != Icon::None)
            Symbol(x + width - (start - x) - Style::SmallSymbol,
                   y + (height - Style::SmallSymbol) / 2,
                   trailing,
                   Style::SmallSymbol,
                   paint.Text);
        return clicked;
    }

    bool Pages::Input(const char* id, float x, float y, float width, std::string& value, const char* hint)
    {
        auto pos = At(x, y), end = At(x + width, y + Style::Control);
        ImGui::SetCursorScreenPos(pos);
        ImGui::SetNextItemWidth(end.x - pos.x);
        const bool search = *hint != 0;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                            {std::round((search ? Style::SearchInset : Style::Pad) * Scale),
                             std::round((end.y - pos.y - ImGui::GetFontSize()) / 2)});
        ImGui::PushStyleColor(ImGuiCol_NavCursor, ImU32(0));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImU32(0));
        // A new target starts at the current sample. InputText needs that sample before it submits the item.
        auto& transition = Transitions[ImGui::GetID(id)];
        auto  paint = transition.Frame ? transition.Sample(ImGui::GetTime()) : Style::Colors(Style::Kind::Field, {});
        Box(x, y, width, Style::Control, paint.Fill);
        ImGui::PushStyleColor(ImGuiCol_Text, paint.Text);
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, paint.Mark);
        // The transition already accounts for disabled text.
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 1.f);
        const bool changed = ImGui::InputTextWithHint(id, hint, &value);
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar(2);
        auto state = ItemState();
        state.Focused |= state.Pressed;
        state.Pressed = state.Pressed && ImGui::IsMouseDown(ImGuiMouseButton_Left);
        paint         = Animate(Style::Colors(Style::Kind::Field, state));
        Box(x, y, width, Style::Control, 0, Style::Radius, paint.Edge);
        if (search)
            Symbol(x + Style::Gap, y + Style::Gap, Icon::Search, Style::Symbol, paint.Mark);
        return changed;
    }

    void Pages::Tip(const std::string& message)
    {
        if (ImGui::IsItemHovered())
        {
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {Style::Pad * Scale, Style::Gap * Scale});
            ImGui::SetTooltip("%s", message.c_str());
            ImGui::PopStyleVar();
        }
    }

    bool Pages::Picture(const fs::path& file, float x, float y, float w, float h, float radius, bool topOnly)
    {
        if (file.empty() || !ImGui::IsRectVisible(At(x, y), At(x + w, y + h)))
            return false;
        auto  inserted = Textures.try_emplace(file);
        auto& texture  = inserted.first->second;
        texture.Frame  = ImGui::GetFrameCount();
        if (inserted.second || texture.Revision != Revision)
        {
            std::error_code ec;
            auto            stamp = fs::last_write_time(file, ec);
            auto            bytes = ec ? 0 : fs::file_size(file, ec);
            if (ec || stamp != texture.Modified || bytes != texture.Size)
            {
                glDeleteTextures(1, &texture.Id);
                texture.Id = 0;
            }
            texture.Size     = bytes;
            texture.Modified = stamp;
            texture.Revision = Revision;
            if (!texture.Id)
            {
                std::ifstream           stream(file, std::ios::binary);
                int                     iw, ih, n;
                const stbi_io_callbacks input {
                    [](void* context, char* data, int count) {
                        auto& in = *static_cast<std::ifstream*>(context);
                        in.read(data, count);
                        return int(in.gcount());
                    },
                    [](void* context, int count) { static_cast<std::ifstream*>(context)->seekg(count, std::ios::cur); },
                    [](void* context) { return int(!*static_cast<std::ifstream*>(context)); }};
                if (stream && stbi_info_from_callbacks(&input, &stream, &iw, &ih, &n) && iw <= 4096 && ih <= 4096)
                {
                    stream.clear();
                    stream.seekg(0);
                    if (auto rgba = stbi_load_from_callbacks(&input, &stream, &iw, &ih, &n, 4))
                    {
                        glGenTextures(1, &texture.Id);
                        glBindTexture(GL_TEXTURE_2D, texture.Id);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, iw, ih, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
                        stbi_image_free(rgba);
                        texture.Aspect = float(iw) / ih;
                    }
                }
            }
        }
        if (!texture.Id)
            return false;
        float u = std::min(1.f, w / h / texture.Aspect) * .5f;
        float v = std::min(1.f, h / w * texture.Aspect) * .5f;
        ImGui::GetWindowDrawList()->AddImageRounded((ImTextureID)texture.Id,
                                                    At(x, y),
                                                    At(x + w, y + h),
                                                    {.5f - u, .5f - v},
                                                    {.5f + u, .5f + v},
                                                    IM_COL32_WHITE,
                                                    radius * Scale,
                                                    topOnly ? ImDrawFlags_RoundCornersTop :
                                                              ImDrawFlags_RoundCornersAll);
        return true;
    }

    void Pages::Header(bool maximizeHover, bool maximizePressed)
    {
        float y = 0;
#ifdef _WIN32
        const float w = Style::CaptionWidth, h = Style::CaptionHeight;
        Box(0, 0, Width, h, Style::Caption, 0);
        Picture(Logo, Style::Pad, Style::Gap, Style::Symbol, Style::Symbol, 0);
        Text(40, (h - Style::Detail) / 2, FirstStart ? "Kans Hub Setup" : "Kans Hub", Style::Detail, Style::Secondary);
        if (Button("minimize", Width - 3 * w, 0, w, "", Icon::Minus, 0, h, Style::Secondary))
            glfwIconifyWindow(Window);
        // The native maximize hit target supplies Windows snap layouts and mouse capture.
        if (Hit("maximize", Width - 2 * w, 0, w, h) && ImGui::GetCurrentContext()->NavActivateId == ImGui::GetItemID())
        {
            if (glfwGetWindowAttrib(Window, GLFW_MAXIMIZED))
                glfwRestoreWindow(Window);
            else
                glfwMaximizeWindow(Window);
        }
        auto state    = ItemState();
        state.Hovered = maximizeHover;
        state.Pressed |= maximizePressed;
        auto paint = Animate(Style::Colors(Style::Kind::Button, state, 0, Style::Secondary));
        Box(Width - 2 * w, 0, w, h, paint.Fill, 0, paint.Edge);
        Symbol(Width - 1.5f * w - Style::SmallSymbol / 2,
               (h - Style::SmallSymbol) / 2,
               glfwGetWindowAttrib(Window, GLFW_MAXIMIZED) ? Icon::Restore : Icon::Maximize,
               Style::SmallSymbol,
               paint.Text);
        if (Button("close", Width - w, 0, w, "", Icon::Close, 0, h, Style::Secondary))
            glfwSetWindowShouldClose(Window, 1);
        y = h;
#endif
        bool setup = Current == Page::Setup || Current == Page::Installing || Current == Page::Ready;
        Top        = y + (setup ? 64 : Style::TabHeight);
        Box(0, y, Width, Top - y, Style::Navigation, 0);
        Box(0, Top - 1 / Scale, Width, 1 / Scale, Line, 0);
        if (setup)
        {
            float x    = Left;
            int   step = int(Current) - int(Page::Setup);
            int   i    = 0;
            for (auto label : {"Installation options", "Download", "Open or create a project"})
            {
                float length = i == 0 ? 165.f : i == 1 ? 108.f : 211.f;
                if (i == step)
                    Box(x, Top - 3, length, 3, Blue, 0);
                Box(x, y + 20, 24, 24, i == step ? Blue : 0, 12, i == step ? Blue : Line);
                Text(x + 8, y + 25, std::to_string(i + 1), 14);
                Text(x + 34, y + 24, label, 15, i == step ? Ink : Muted, true);
                x += length + 51;
                if (++i < 3)
                    Symbol(x - 32, y + 24, Icon::Next, 16, Muted);
            }
            return;
        }
        struct Tab
        {
            const char* Label;
            Icon        Normal, Active;
        };
        static constexpr Tab tabs[] = {{"Projects", Icon::Folder, Icon::FolderFilled},
                                       {"Engines", Icon::Cube, Icon::CubeFilled},
                                       {"Samples", Icon::Board, Icon::BoardFilled},
                                       {"Updates", Icon::Sync, Icon::SyncFilled},
                                       {"Downloads", Icon::Download, Icon::DownloadFilled},
                                       {"Settings", Icon::Settings, Icon::SettingsFilled}};
        const auto pending          = std::count_if(Jobs.begin(), Jobs.end(), [](const Job& job) { return !job.Done; });
        const auto count            = std::to_string(pending);
        float      x                = Left;
        const bool compact          = Span < Style::HeaderBreak;
        int        index            = 0;
        for (const auto& tab : tabs)
        {
            auto  page  = Page(index++);
            bool  badge = page == Page::Downloads && pending;
            float extra = badge ? Measure(count, Style::Detail) + Style::Gutter : 0.f;
            float width = (compact ? Style::CompactTab : Style::TabWidth) + (page == Page::Downloads ? 24 : 0) + extra;
            if (page == Page::Downloads)
                x = Left + Span - width - (compact ? Style::CompactTab : Style::TabWidth);
            if (Hit(tab.Label, x, y, width, Style::TabHeight))
                Navigate(page);
            const bool  active = Current == page;
            auto        paint  = Animate(Style::Colors(Style::Kind::Tab, ItemState(), 0, Ink, active));
            const float length = Style::Symbol + Style::Gap + Measure(tab.Label, Style::Body);
            const float start  = x + (width - length - extra) / 2;
            Box(x + Style::Unit,
                y + Style::Gap,
                width - Style::Gap,
                Style::Control,
                paint.Fill,
                Style::Radius,
                paint.Edge);
            Symbol(start, y + Style::Inset, active ? tab.Active : tab.Normal, Style::Symbol, paint.Text);
            Text(start + Style::Symbol + Style::Gap,
                 y + (Style::TabHeight - Style::Body) / 2,
                 tab.Label,
                 Style::Body,
                 paint.Text);
            if (badge)
            {
                Box(start + length + Style::Gap, y + Style::Inset, extra - Style::Gap, Style::Gutter, Quiet);
                Text(start + length + 14, y + 19, count, Style::Detail);
            }
            if (paint.Mark)
            {
                // ImGui clamps AddRectFilled's corner radius to zero on two-pixel rectangles.
                auto        a = At(start, Top - Style::Unit), b = At(start + length, Top - Style::TabMark);
                const float radius = (b.y - a.y) / 2;
                auto*       draw   = ImGui::GetWindowDrawList();
                draw->PathArcTo({a.x + radius, a.y + radius}, radius, 1.5707963f, 4.712389f, 8);
                draw->PathArcTo({b.x - radius, a.y + radius}, radius, -1.5707963f, 1.5707963f, 8);
                draw->PathFillConvex(paint.Mark);
            }
            x += width;
        }
    }

    void Pages::EndContent(float bottom, float padding)
    {
        ImGui::SetCursorScreenPos(At(Left, bottom));
        ImGui::Dummy({1, padding * Scale});
    }

    void Pages::Notice()
    {
        if (Message.empty() && (!Removed || Current != Page::Projects))
            return;
        bool        undo    = Message.empty();
        auto        text    = undo ? Removed->Name + " removed from the list. Files remain on disk." : Message;
        const float actions = Style::Pad + Style::NoticeAction + (undo ? Style::Gap + Style::NoticeClose : 0);
        const float padding = Style::NoticeText + Style::Pad + actions;
        const float desired = ImGui::CalcTextSize(text.c_str()).x / Scale + padding;
        const float width   = std::clamp(
            std::ceil(desired / Style::Unit) * Style::Unit,
            Style::NoticeMinimum,
            std::max(Style::NoticeMinimum, std::floor((Width - 2 * Style::Inset) / Style::Unit) * Style::Unit));
        const float x = (Width - width) / 2, y = Height - Style::NoticeHeight - Style::Gutter;
        const float buttonY = y + (Style::NoticeHeight - Style::NoticeClose) / 2;
        ImGui::SetCursorScreenPos(At(x, y));
        ImGui::BeginChild("notice",
                          {width * Scale, Style::NoticeHeight * Scale},
                          0,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);
        Box(x, y, width, Style::NoticeHeight, Style::Notice, Style::PopupRadius, Style::NoticeEdge);
        Symbol(x + Style::Inset, y + (Style::NoticeHeight - Style::Symbol) / 2, Icon::Info, Style::Symbol, Accent);
        Text(x + Style::NoticeText, y + Style::Gutter, text, Style::Body, Ink, false, width - padding);
        if (Button("ack",
                   x + width - actions,
                   buttonY,
                   Style::NoticeAction,
                   undo ? "Undo" : "Dismiss",
                   undo ? Icon::Undo : Icon::None,
                   Quiet,
                   Style::NoticeClose))
        {
            if (undo)
                Command = [this] { Undo(); };
            else
                Message.clear();
        }
        if (undo && Button("dismiss",
                           x + width - Style::Pad - Style::NoticeClose,
                           buttonY,
                           Style::NoticeClose,
                           "",
                           Icon::Close,
                           0,
                           Style::NoticeClose))
            Removed.reset();
        ImGui::EndChild();
    }

    void Pages::Draw(float scale, bool maximizeHover, bool maximizePressed)
    {
        for (auto it = Textures.begin(); it != Textures.end();)
        {
            if (it->second.Frame + 2 < ImGui::GetFrameCount())
            {
                glDeleteTextures(1, &it->second.Id);
                it = Textures.erase(it);
            }
            else
                ++it;
        }
        Scale    = scale;
        auto& io = ImGui::GetIO();
        if (ImGui::IsKeyPressed(ImGuiKey_Tab))
            Redraw = true;
        Width                                = io.DisplaySize.x / scale;
        Height                               = io.DisplaySize.y / scale;
        auto& style                          = ImGui::GetStyle();
        style.WindowPadding                  = {0, 0};
        style.SeparatorTextPadding.x         = 0;
        style.WindowBorderSize               = 0;
        style.FramePadding                   = {10 * scale, 9 * scale};
        style.FrameRounding                  = Style::Radius * scale;
        style.PopupRounding                  = Style::PopupRadius * scale;
        style.ScrollbarSize                  = Style::Pad * scale;
        style.Colors[ImGuiCol_WindowBg]      = ImColor(Style::Canvas);
        style.Colors[ImGuiCol_Text]          = ImColor(Ink);
        style.Colors[ImGuiCol_TextDisabled]  = ImColor(Muted);
        style.Colors[ImGuiCol_Border]        = ImColor(Style::Outline);
        style.Colors[ImGuiCol_FrameBg]       = ImColor(Dark);
        style.Colors[ImGuiCol_Button]        = ImColor(Quiet);
        style.Colors[ImGuiCol_PopupBg]       = ImColor(Style::Popup);
        style.Colors[ImGuiCol_HeaderHovered] = ImColor(Style::Highlight);
        ImGui::PushFont(Regular, std::round(Style::Body * scale));
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("Kans Hub",
                     nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
        try
        {
            Redraw |= Poll();
            if (Command)
            {
                auto action = std::move(Command);
                Command     = {};
                action();
            }
            if (ImGui::Shortcut(ImGuiKey_F5))
                Refresh();
            if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_O))
                BrowseProject();
            if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_N))
                NewProject();
            if (Removed && ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Z))
                Undo();
        }
        catch (const std::exception& error)
        {
            Message = error.what();
        }
        bool setup = Current == Page::Setup || Current == Page::Installing || Current == Page::Ready;
        Left       = setup || Current == Page::New ? std::max(26.f, (Width - 886) / 2) : Style::PageMargin(Width);
        Span       = Width - 2 * Left;
        Origin     = 0;
        Header(maximizeHover, maximizePressed);
        if (!Compatible)
        {
            Box(0, Top, Width, 36, Style::Warning, 0);
            Text(Left,
                 Top + 10,
                 "The editor needs a compatible Vulkan 1.3 graphics card and driver. You can still use the Hub.",
                 15,
                 Danger);
            Top += 36;
        }
        ImGui::SetCursorScreenPos(At(0, Top));
        ImGui::BeginChild("content", {0, 0});
        if (ResetScroll)
        {
            ImGui::SetScrollY(0);
            ResetScroll = false;
            Redraw      = true;
        }
        Origin = Top * Scale - ImGui::GetScrollY();
        try
        {
            switch (Current)
            {
                case Page::Projects:
                    ProjectsPage();
                    break;
                case Page::Engines:
                    EnginesPage();
                    break;
                case Page::Downloads:
                    Text(Left, 32, "Downloads", 24, Ink, true);
                    Downloads(86);
                    break;
                case Page::Samples:
                    SamplesPage();
                    break;
                case Page::Updates:
                    UpdatesPage();
                    break;
                case Page::Settings:
                    SettingsPage();
                    break;
                case Page::New:
                    NewPage();
                    break;
                default:
                    SetupPage();
                    break;
            }
        }
        catch (const std::exception& error)
        {
            Message = error.what();
        }
        ImGui::EndChild();
        Origin = 0;
        if (Message.empty() && !ListWarning.empty())
            Message = std::exchange(ListWarning, {});
        Notice();
        if (!PendingFolder.empty())
        {
            ImGui::OpenPopup("Create project file?");
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {22 * Scale, 20 * Scale});
            if (ImGui::BeginPopupModal("Create project file?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            {
                ImGui::TextUnformatted("This folder has no project file. Create one here?");
                ImGui::PushTextWrapPos(520 * Scale);
                ImGui::TextUnformatted(PendingFolder.u8string().c_str());
                ImGui::PopTextWrapPos();
                bool create = ImGui::Button("Create");
                ImGui::SameLine();
                if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape) || create)
                {
                    ImGui::CloseCurrentPopup();
                    Command = [this, create] { ConfirmProject(create); };
                }
                ImGui::EndPopup();
            }
            ImGui::PopStyleVar();
        }
        for (auto it = Transitions.begin(); it != Transitions.end();)
            if (it->second.Frame != ImGui::GetFrameCount())
                it = Transitions.erase(it);
            else
                ++it;
        Redraw |= bool(Command);
        ImGui::End();
        ImGui::PopFont();
    }
} // namespace Kans::Hub
