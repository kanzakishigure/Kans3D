#include "Pages.h"
#include <cmath>
#include <fstream>
#include <utility>
#include "Kans3D/ImGui/EditorFontSet.h"
#ifdef _WIN32
#include <windows.h>
#endif
#include <stb_image.h>
#include <algorithm>
#include <GL/gl.h>
#include <GLFW/glfw3.h>
#include <misc/cpp/imgui_stdlib.h>
#include "UI/EditorIcons.h"

namespace Kans::Hub
{
    Pages::Pages(GLFWwindow* window, const fs::path& resources, const fs::path& home, const std::string& publicKey) :
        PageModel(home, publicKey), Window(window), Logo(resources / "KanslogoW.png")
    {
        auto fonts = LoadEditorFontSet(resources / "Fonts", [this](const fs::path& path) {
            Message = "Could not load font " + path.filename().u8string() + ". Using fallback fonts.";
        });
        Regular    = fonts.first;
        Bold       = fonts.second;
    }

    Pages::~Pages()
    {
        for (auto& pair : Textures)
            glDeleteTextures(1, &pair.second.Id);
    }

    ImVec2 Pages::At(float x, float y) const { return {std::round(x * Scale), std::round(Origin + y * Scale)}; }
    void   Pages::Box(float x, float y, float w, float h, ImU32 color, float radius, ImU32 border)
    {
        auto draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(At(x, y), At(x + w, y + h), color, radius * Scale);
        if (border)
            draw->AddRect(At(x, y), At(x + w, y + h), border, radius * Scale, 0, Scale);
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
            pos.x -= length;
        if (width > 0 && (length > width * Scale || value.find_first_of("\r\n") != std::string::npos))
        {
            const char* end = nullptr;
            font->CalcTextSizeA(pixels, width * Scale - pixels, 0, value.c_str(), nullptr, &end);
            auto visible = std::string(value.c_str(), size_t(end - value.c_str()));
            visible      = visible.substr(0, visible.find_first_of("\r\n")) + "…";
            draw->AddText(font, pixels, pos, color, visible.c_str());
            if (ImGui::IsMouseHoveringRect(pos, {pos.x + width * Scale, pos.y + pixels}))
                ImGui::SetTooltip("%s", value.c_str());
        }
        else
            draw->AddText(font, pixels, pos, color, value.c_str());
    }

    bool Pages::Button(const char*        id,
                       float              x,
                       float              y,
                       float              width,
                       const std::string& label,
                       ImU32              color,
                       float              height,
                       ImU32              ink)
    {
        ImGui::SetCursorScreenPos(At(x, y));
        bool pressed = ImGui::InvisibleButton(id, {width * Scale, height * Scale}, ImGuiButtonFlags_EnableNav);
        bool hovered = ImGui::IsItemHovered();
        bool focus   = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
        if (ImGui::GetStyle().Alpha < 1)
        {
            color = Quiet;
            ink   = Muted;
        }
        if (hovered)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (pressed)
            Redraw = true;
        Box(x,
            y,
            width,
            height,
            hovered ? (color == Blue ? IM_COL32(61, 142, 247, 255) : IM_COL32(65, 65, 72, 255)) : color,
            4,
            focus ? Accent : 0);
        auto  font   = color == Blue ? Bold : Regular;
        float length = font->CalcTextSizeA(15 * Scale, FLT_MAX, 0, label.c_str()).x / Scale;
        Text(x + std::max(3.f, (width - length) / 2), y + (height - 15) / 2, label, 15, ink, color == Blue, width - 6);
        return pressed;
    }

    bool Pages::Input(const char* id, float x, float y, float width, std::string& value, const char* hint)
    {
        ImGui::SetCursorScreenPos(At(x, y));
        ImGui::SetNextItemWidth(width * Scale);
        return ImGui::InputTextWithHint(id, hint, &value);
    }

    void Pages::Tip(const std::string& message)
    {
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", message.c_str());
    }

    bool Pages::Picture(const fs::path& file, float x, float y, float w, float h, float radius)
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
                                                    ImDrawFlags_RoundCornersTop);
        return true;
    }

    void Pages::Header(bool maximizeHover)
    {
        float y = 0;
#ifdef _WIN32
        Box(0, 0, Width, 36, IM_COL32(14, 14, 16, 255), 0);
        Picture(Logo, 13, 9, 18, 18, 0);
        Text(40, 10, FirstStart ? "Kans Hub Setup" : "Kans Hub", 14, Muted);
        if (Button("minimize", Width - 144, 0, 48, "—", 0, 36))
            glfwIconifyWindow(Window);
        if (maximizeHover)
            Box(Width - 96, 0, 48, 36, Quiet, 0);
        Box(Width - 77, 12, 11, 11, 0, 0, Ink);
        if (Button("close", Width - 48, 0, 48, "×", 0, 36))
            glfwSetWindowShouldClose(Window, 1);
        y = 36;
#endif
        bool setup = Current == Page::Setup || Current == Page::Installing || Current == Page::Ready;
        Top        = y + (setup ? 64 : 54);
        Box(0, y, Width, Top - y, IM_COL32(21, 21, 23, 255), 0);
        Box(0, Top - 1, Width, 1, Line, 0);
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
                    Text(x - 29, y + 26, ICON_FA_CHEVRON_RIGHT, 11, Muted);
            }
            return;
        }
        const auto pending = std::count_if(Jobs.begin(), Jobs.end(), [](const Job& job) { return !job.Done; });
        float      x       = Left;
        bool       compact = Span < 920;
        int        index   = 0;
        for (auto label : {ICON_FA_FOLDER "   Projects",
                           ICON_FA_CUBE "   Engines",
                           ICON_FA_TABLE_CELLS_LARGE "   Samples",
                           ICON_FA_ROTATE "   Updates",
                           ICON_FA_DOWNLOAD "   Downloads",
                           ICON_FA_GEAR "   Settings"})
        {
            auto page = Page(index++);
            if (page == Page::Downloads)
                x = Left + Span - (compact ? 225 : 262);
            bool  badge = page == Page::Downloads && pending;
            float width = (compact ? 99.f : 116.f) + (page == Page::Downloads ? 28 : 0);
            if (page == Page::Downloads && badge)
            {
                x -= 28;
                width += 28;
            }
            bool active = Current == page;
            if (Button(label,
                       x,
                       y,
                       width,
                       badge ? std::string(label) + "       " : label,
                       active ? IM_COL32(31, 31, 35, 255) : 0,
                       53,
                       active ? Ink : Muted))
                Navigate(page);
            if (badge)
            {
                Box(x + width - 37, y + 17, 25, 21, Quiet, 3);
                Text(x + width - 30, y + 20, std::to_string(pending), 13, Ink);
            }
            if (active)
                Box(x, Top - 3, width, 3, Blue, 0);
            x += width;
        }
    }

    void Pages::EndContent(float bottom)
    {
        ImGui::SetCursorScreenPos(At(Left, bottom));
        ImGui::Dummy({1, 32 * Scale});
    }

    void Pages::Notice()
    {
        if (Message.empty() && (!Removed || Current != Page::Projects))
            return;
        bool        undo  = Message.empty();
        auto        text  = undo ? Removed->Name + " removed from the list. Files remain on disk." : Message;
        const float width = std::clamp(
            ImGui::CalcTextSize(text.c_str()).x / Scale + (undo ? 201 : 165), 380.f, std::max(380.f, Width - 32));
        float x = (Width - width) / 2, y = Height - 75;
        ImGui::SetCursorScreenPos(At(x, y));
        ImGui::BeginChild(
            "notice", {width * Scale, 56 * Scale}, 0, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);
        Box(x, y, width, 56, IM_COL32(48, 48, 53, 255), 6, IM_COL32(84, 84, 92, 255));
        Text(x + 17, y + 20, ICON_FA_CIRCLE_INFO, 16, Accent);
        Text(x + 48, y + 20, text, 15, Ink, false, width - (undo ? 196 : 160));
        if (Button("ack",
                   x + width - (undo ? 137 : 101),
                   y + 11,
                   90,
                   undo ? ICON_FA_ROTATE_LEFT "  Undo" : "Dismiss",
                   Quiet))
        {
            if (undo)
                Command = [this] { Undo(); };
            else
                Message.clear();
        }
        if (undo && Button("dismiss", x + width - 42, y + 11, 32, "×", 0))
            Removed.reset();
        ImGui::EndChild();
    }

    void Pages::Draw(float scale, bool maximizeHover)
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
        style.FrameRounding                  = 4 * scale;
        style.PopupRounding                  = 6 * scale;
        style.ScrollbarSize                  = 12 * scale;
        style.Colors[ImGuiCol_WindowBg]      = ImColor(30, 30, 33);
        style.Colors[ImGuiCol_FrameBg]       = ImColor(Dark);
        style.Colors[ImGuiCol_Button]        = ImColor(Quiet);
        style.Colors[ImGuiCol_PopupBg]       = ImColor(42, 42, 47);
        style.Colors[ImGuiCol_HeaderHovered] = ImColor(38, 71, 111);
        ImGui::PushFont(Regular, 15 * scale);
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
        Left       = setup || Current == Page::New ? std::max(26.f, (Width - 886) / 2) :
                                                     std::clamp((Width - 1040) * .295f, 24.f, 118.f);
        Span       = Width - 2 * Left;
        Origin     = 0;
        Header(maximizeHover);
        if (!Compatible)
        {
            Box(0, Top, Width, 36, IM_COL32(73, 44, 38, 255), 0);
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
        Redraw |= bool(Command);
        ImGui::End();
        ImGui::PopFont();
    }
} // namespace Kans::Hub
