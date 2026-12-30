#include <algorithm>
#include <ctime>
#include "Kans3D/Core/FileSystem/Picker.h"
#include "Kans3D/Project/ProjectFile.h"
#include "KansEditorCore/Launcher/EditorProcess.h"
#include "KansEditorCore/Launcher/LauncherModel.h"
#include "Pages.h"
#include "UI/EditorIcons.h"

namespace Kans::Hub
{
    void Pages::BrowseProject(bool directory)
    {
        if (auto path = PickPath(fs::u8path(ProjectsFolder),
                                 directory ? "Open project folder" : "Open project",
                                 directory ? "" : ".kproj",
                                 Message))
            SelectProject(*path);
    }

    void Pages::Folder(std::string& field)
    {
        if (auto path = PickPath(fs::u8path(field), "Choose folder", "", Message))
            field = path->u8string();
    }

    void Pages::ProjectsPage()
    {
        const float right  = Left + Span;
        bool        narrow = Span < 1000;
        float       y      = narrow ? 78 : 26;
        Text(Left, 31, "Projects", 24, Ink, true);
        const float start = narrow ? Left : right - 839;
        Input("##search", start, y, narrow ? Span - 283 : 248, Search, ICON_FA_MAGNIFYING_GLASS "   Search projects");
        const float sort = narrow ? right - 271 : right - 579;
        if (Button("sort",
                   sort,
                   y,
                   151,
                   ByName ? ICON_FA_ARROW_DOWN_A_Z "  Name   " ICON_FA_CHEVRON_DOWN :
                            ICON_FA_ARROW_DOWN "  Last opened   " ICON_FA_CHEVRON_DOWN))
            ImGui::OpenPopup("order");
        if (ImGui::BeginPopup("order"))
        {
            if (ImGui::MenuItem("Last opened", nullptr, !ByName))
            {
                ByName  = false;
                Command = [this] { SavePreferences(); };
            }
            if (ImGui::MenuItem("Name", nullptr, ByName))
            {
                ByName  = true;
                Command = [this] { SavePreferences(); };
            }
            ImGui::EndPopup();
        }
        Box(sort + 163, y, 82, 34, Dark);
        for (int i = 0; i < 2; ++i)
        {
            if (Button(i ? "list" : "gallery",
                       sort + 165 + i * 40,
                       y + 2,
                       38,
                       i ? ICON_FA_LIST : ICON_FA_GRID,
                       List == bool(i) ? Selected : 0,
                       30))
            {
                List    = i != 0;
                Command = [this] { SavePreferences(); };
            }
            Tip(i ? "List" : "Gallery");
        }
        if (!narrow)
            Box(right - 315, 33, 1, 20, Line, 0);
        if (Button("browse", right - 295, 26, 113, "Open project..."))
            BrowseProject();
        if (Button("browseFolder", right - 180, 26, 34, ICON_FA_FOLDER_OPEN))
            BrowseProject(true);
        Tip("Open project folder...");
        if (Button("new", right - 134, 26, 134, ICON_FA_PLUS "  New project", Blue))
            NewProject();
        y += 60;
        if (Projects.empty())
        {
            Text(Left, y + 32, Busy() ? "Loading projects..." : "Open a project or create your first one.", 19, Muted);
            if (!Busy() && Versions.empty() && Button("engine", Left, y + 80, 164, "Add an engine", Blue))
                Configure();
        }
        else
        {
            bool any = false;
            for (bool pinned : {true, false})
            {
                auto group = Group(pinned);
                if (group.empty())
                    continue;
                any        = true;
                auto label = pinned ? "Pinned" : "Recent projects";
                if (List)
                {
                    Box(Left, y, Span, 35, IM_COL32(48, 48, 52, 255));
                    Text(Left + 69, y + 10, label, 15, Ink, true);
                    Text(Left + (pinned ? 125 : 190), y + 10, std::to_string(group.size()), 14, Muted);
                    Text(Left + Span * .54f, y + 10, "Engine version", 14, Muted);
                    if (Span > 930)
                        Text(Left + Span * .71f, y + 10, "Last opened  " ICON_FA_ARROW_DOWN, 14, Muted);
                    y += 35;
                }
                else
                {
                    Text(Left, y + 4, label, 19, Ink, true);
                    Text(Left + (pinned ? 69 : 145), y + 6, std::to_string(group.size()), 15, Muted);
                    y += 40;
                }
                int   cols  = List ? 1 : Columns(Span, pinned);
                float width = (Span + 20) / cols - 20;
                // Leave room for the removal notice without shrinking the text strip.
                float height = List ? 76 : width * (Removed ? 0.465f : 9.f / 16) + 102;
                int   i      = 0;
                for (auto item : group)
                {
                    float row = y + (i / cols) * (height + (List ? 1 : 20));
                    ImGui::PushID(item);
                    Card(*item, Left + (i % cols) * (width + 20), row, width, height);
                    ImGui::PopID();
                    ++i;
                }
                y += ((i + cols - 1) / cols) * (height + (List ? 1 : 20)) + (List ? 22 : 10);
            }
            if (!any)
                Text(Left, y + 30, "No matching projects", 18, Muted);
        }
        EndContent(y + (Removed ? 55 : 0));
        if (ShowMenu)
        {
            ImGui::OpenPopup("project menu");
            ShowMenu = false;
            Redraw   = true;
        }
        ProjectMenu();
    }

    void Pages::Card(const ProjectInfo& item, float x, float y, float width, float height)
    {
        float right = x + width, foot = y + height - 102;
        bool  visible = ImGui::IsRectVisible(At(x, y), At(right, y + height));
        ImGui::SetCursorScreenPos(At(x, y));
        ImGui::SetNextItemAllowOverlap();
        bool open = ImGui::InvisibleButton("project", {width * Scale, height * Scale}, ImGuiButtonFlags_EnableNav);
        if (!visible)
            return;
        bool  focus = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
        bool  hover = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenOverlappedByItem) || focus;
        bool  menu  = ImGui::IsItemClicked(ImGuiMouseButton_Right) || (focus && ImGui::IsKeyPressed(ImGuiKey_Menu));
        float tx = List ? x + 183 : x + 15, ty = List ? y + 18 : foot + 14;
        float px = List ? x + 69 : x, py = List ? y + 10 : y, pw = List ? 100 : width, ph = List ? 56 : height - 102;
        if (List)
        {
            if (hover)
                Box(x, y, width, height, Selected, 3);
            Box(x, y + height, width, 1, Line, 0);
        }
        else
            Box(x, y, width, height, Surface, 6);
        if (!Picture(item.Picture, px, py, pw, ph, 5))
        {
            Box(px, py, pw, ph, IM_COL32(39, 49, 65, 255), 5);
            Text(px + pw * .5f - (List ? 10 : 19),
                 py + ph * .5f - (List ? 10 : 19),
                 ICON_FA_CUBE,
                 List ? 20 : 38,
                 Accent);
        }
        if (!List)
            Box(x - 1, y - 1, width + 2, height + 2, 0, 7, hover ? Accent : Line);
        float nameWidth = List ? Span * .54f - 205 : width - 100;
        Text(tx, ty, item.Name, 16, Ink, true, nameWidth);
        Text(tx, ty + 26, DisplayPath(item.File.parent_path()), 14, Muted, false, List ? nameWidth : width - 28);
        const auto version = std::find_if(
            Versions.begin(), Versions.end(), [&](const Version& v) { return v.Release() == item.Engine; });
        std::string problem = item.Missing ? "Folder missing" : item.Problem;
        if (problem.empty() && !item.Engine.empty())
        {
            if (version != Versions.end() && !version->Problem.empty())
                problem = item.Engine + " damaged";
            else if (version == Versions.end())
            {
                const auto matches = std::count_if(Versions.begin(), Versions.end(), [&](const Version& candidate) {
                    return candidate.Problem.empty() &&
                           CompareProjectVersion(item.Engine, candidate.Release()) == ProjectVersion::Compatible;
                });
                if (!matches)
                    problem = item.Engine + " not installed";
                else if (matches > 1)
                    problem = "Choose an engine";
            }
        }
        auto engine = item.Engine.empty() ? "Choose version" : item.Engine;
        if (!List && !item.Engine.empty())
            engine = ICON_FA_CUBE "  Kans3D " + engine;
        float baseline  = List ? y + 30 : foot + 72;
        auto  opened    = Launcher::FormatLastOpened(std::time(nullptr), item.LastOpened);
        float dateWidth = Regular->CalcTextSizeA(14 * Scale, FLT_MAX, 0, opened.c_str()).x / Scale;
        bool  date      = List ? Span > 930 : width > dateWidth + 150;
        Text(List ? x + Span * .54f : tx,
             baseline,
             problem.empty() ? engine : problem,
             List ? 15 : 14,
             problem.empty() ? Muted : Danger,
             false,
             List ? (date ? Span * .17f - 10 : Span * .46f - 160) : width - 32 - (date ? dateWidth + 8 : 0));
        if (date)
            Text(List ? x + Span * .71f : right - 15, baseline, opened, 14, Muted, false, 0, !List);
        if (hover && !item.Missing)
        {
            if (Button("open",
                       right - (List ? 147 : 100),
                       List ? y + 21 : foot - 46,
                       88,
                       ICON_FA_FOLDER_OPEN "  Open",
                       Blue))
                open = true;
        }
        if (Button("pin",
                   List ? x + 13 : right - 83,
                   List ? y + 21 : foot + 6,
                   34,
                   "\xef\x82\x8d",
                   0,
                   34,
                   item.Pinned ? Accent : Muted))
        {
            open    = false;
            Command = [this, item] { Pin(item); };
        }
        Tip(item.Pinned ? "Unpin project" : "Pin project");
        if (Button("more", right - 45, List ? y + 21 : foot + 6, 34, "· · ·", 0, 34, Muted))
            menu = true;
        if (menu)
        {
            Menu     = item;
            ShowMenu = true;
        }
        else if (open)
            Command = [this, item] { Open(item.File); };
    }

    void Pages::ProjectMenu()
    {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {16 * Scale, 16 * Scale});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {12 * Scale, 28 * Scale});
        if (Menu && ImGui::BeginPopup("project menu"))
        {
            const auto& item    = *Menu;
            auto        heading = [this](const char* text) {
                ImGui::PushFont(Bold, 12 * Scale);
                ImGui::PushStyleColor(ImGuiCol_Text, Muted);
                ImGui::SeparatorText(text);
                ImGui::PopStyleColor();
                ImGui::PopFont();
            };
            ImGui::SetNextItemWidth(260 * Scale);
            heading("PROJECT");
            if (ImGui::BeginMenu(ICON_FA_CUBE "     Open with another version        "))
            {
                heading("ENGINE VERSION");
                if (Versions.empty())
                    ImGui::TextDisabled("No installed versions");
                for (const auto& v : Versions)
                {
                    bool match = item.Engine == v.Release();
                    if (ImGui::MenuItem(
                            ("Kans3D " + v.Id).c_str(), match ? "Project version" : nullptr, match, v.Problem.empty()))
                        Command = [this, item, id = v.Id] { Open(item.File, id); };
                }
                ImGui::EndMenu();
            }
#ifdef _WIN32
            const char* show = "Show in File Explorer";
#else
            const char* show = "Show in file manager";
#endif
            if (ImGui::MenuItem((ICON_FA_FOLDER_OPEN "    " + std::string(show)).c_str()))
                Command = [this, item] {
                    if (auto error = EditorProcess::OpenInFileManager(item.File.parent_path()))
                        Message = *error;
                };
            heading("PROJECT LIST");
            if (ImGui::MenuItem(item.Pinned ? "\xef\x82\x8d    Unpin project" : "\xef\x82\x8d    Pin project"))
                Command = [this, item] { Pin(item); };
            if (ImGui::MenuItem(ICON_FA_MINUS "    Remove from list"))
                Command = [this, item] { Forget(item); };
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar(2);
        if (Command)
            Redraw = true;
    }
} // namespace Kans::Hub
