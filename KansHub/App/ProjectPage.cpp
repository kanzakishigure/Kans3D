#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <ctime>
#include "Kans3D/Project/ProjectFile.h"
#include "KansEditorCore/Launcher/EditorProcess.h"
#include "KansEditorCore/Launcher/LauncherModel.h"
#include "Pages.h"

namespace Kans::Hub
{
    void Pages::Choose(const std::string& initial, const char* title, PathPicker::Handler accept, const char* extension)
    {
        Notify({});
        Picker.Start(fs::u8path(initial), title, extension, Message, std::move(accept), ChoosePath);
    }

    void Pages::BrowseProject(bool directory)
    {
        Choose(
            ProjectsFolder,
            directory ? "Open project folder" : "Open project",
            [this](const fs::path& path) { SelectProject(path); },
            directory ? "" : ".kproj");
    }

    void Pages::Folder(std::string& field, std::function<void()> changed)
    {
        Choose(field, "Choose folder", [&field, changed](const fs::path& path) {
            field = path.u8string();
            if (changed)
                changed();
        });
    }

    bool Pages::ProjectDialogOpen() const
    {
        return Picker.Pending() || !PendingFolder.empty() ||
               ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    }

    bool Pages::ProjectKeys() const { return !ProjectDialogOpen() && !ImGui::GetIO().WantTextInput; }

    // Each section starts a new row, even when the previous row is incomplete.
    static int VerticalTarget(int index, int direction, int pins, int count, int pinColumns, int recentColumns)
    {
        const bool pinned = index < pins;
        const int  first = pinned ? 0 : pins, end = pinned ? pins : count;
        const int  columns = pinned ? pinColumns : recentColumns;
        const int  column  = (index - first) % columns;
        const int  row     = index - column + direction * columns;
        if (row >= first && row < end)
            return std::min(row + column, end - 1);
        if (row < first && first > 0)
        {
            const int lastRow = (pins - 1) / pinColumns * pinColumns;
            return std::min(lastRow + column, pins - 1);
        }
        if (row >= end && end < count)
            return pins + std::min({column, recentColumns - 1, count - pins - 1});
        return index;
    }

    void Pages::ProjectNavigation(const std::vector<const ProjectInfo*>& pinned,
                                  const std::vector<const ProjectInfo*>& recent)
    {
        MoveFocus.clear();
        const auto& io   = ImGui::GetIO();
        const bool  keys = ProjectKeys() && !ImGui::GetCurrentContext()->PlatformImeData.WantTextInput;
        const bool  all  = keys && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false);
        const int   dx =
            keys ? int(ImGui::IsKeyPressed(ImGuiKey_RightArrow)) - int(ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) : 0;
        const int dy =
            keys ? int(ImGui::IsKeyPressed(ImGuiKey_DownArrow)) - int(ImGui::IsKeyPressed(ImGuiKey_UpArrow)) : 0;
        // ImGui may have already consumed Escape by closing the project menu this frame.
        if (keys && !Menu && ImGui::IsKeyPressed(ImGuiKey_Escape))
            ClearSelection();
        std::set<fs::path> retained;
        bool               anchored = false;
        const int          count    = int(pinned.size() + recent.size());
        for (int i = 0; i < count; ++i)
        {
            const auto& file = (i < int(pinned.size()) ? pinned[i] : recent[i - pinned.size()])->File;
            if (all || SelectedFiles.count(file))
                retained.insert(file);
            anchored |= Anchor == file;
            if (dx || dy)
            {
                ImGui::PushID(file.u8string().c_str());
                const bool focused = ImGui::GetFocusID() == ImGui::GetID("project");
                ImGui::PopID();
                if (focused)
                {
                    const int target = dy ? VerticalTarget(i,
                                                           dy,
                                                           int(pinned.size()),
                                                           count,
                                                           List ? 1 : Columns(Span, true),
                                                           List ? 1 : Columns(Span, false)) :
                                            std::clamp(i + dx, 0, count - 1);
                    MoveFocus = (target < int(pinned.size()) ? pinned[target] : recent[target - pinned.size()])->File;
                    ImGui::NavMoveRequestCancel();
                }
            }
        }
        SelectedFiles.swap(retained);
        if (keys && !SelectedFiles.empty() && ImGui::IsKeyPressed(ImGuiKey_Delete, false))
            Command = [this, items = Selection()] { ForgetProjects(items); };
        if (!anchored)
            Anchor.clear();
    }

    void Pages::ProjectsPage()
    {
        const float right  = Left + Span;
        const bool  narrow = Span < Style::ToolsBreak;
        const float create = right - Style::CreateWidth, browse = create - Style::Pad - Style::OpenWidth;
        float       y        = Style::Section + (narrow ? Style::TabHeight : 0);
        const bool  multiple = SelectedFiles.size() > 1;
        const float views    = (narrow ? right : browse - 2 * Style::Gutter) - Style::SwitchWidth;
        const float sort     = views - Style::Pad - Style::SortWidth;
        const float start    = narrow ? Left : sort - Style::Pad - Style::FieldWidth;
        Text(Left, Style::TitleY, "Projects", Style::Title, Ink, true);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {Style::Gap * Scale, Style::Gap * Scale});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, 0});
        if (multiple)
        {
            const auto  label = std::to_string(SelectedFiles.size()) + " selected";
            const bool  unpin = AllPinned();
            const float clear = views - 76, remove = clear - 148, pin = remove - 84;
            Text(start, y + 10, label, Style::Body, Accent, true, pin - start - Style::Gap);
            if (Button("batch pin", pin, y, 76, unpin ? "Unpin" : "Pin"))
                Command = [this, items = Selection()] { PinProjects(items); };
            if (Button("batch remove", remove, y, 140, "Remove from list"))
                Command = [this, items = Selection()] { ForgetProjects(items); };
            if (Button("clear", clear, y, 64, "Clear"))
                ClearSelection();
        }
        else
        {
            Input("##search", start, y, sort - start - Style::Pad, Search, "Search projects");
            if (Button("sort",
                       sort,
                       y,
                       Style::SortWidth,
                       ByName ? "Name" : "Last opened",
                       ByName ? Icon::Up : Icon::Down,
                       Quiet,
                       Style::Control,
                       Ink,
                       Icon::Expand))
                ImGui::OpenPopup("order");
            ImGui::SetNextWindowPos(At(sort, y + Style::Control + Style::Unit));
            if (ImGui::BeginPopup("order"))
            {
                for (bool name : {false, true})
                {
                    if (MenuAction(
                            name ? "Name" : "Last opened", name == ByName ? Icon::Check : Icon::None, Style::SortWidth))
                    {
                        ByName  = name;
                        Command = [this] { SavePreferences(); };
                    }
                }
                ImGui::EndPopup();
            }
        }
        Box(views, y, Style::SwitchWidth, Style::Control, Dark);
        for (int i = 0; i < 2; ++i)
        {
            if (Button(i ? "list" : "gallery",
                       views + Style::SwitchPad + i * Style::SwitchItem,
                       y + 2,
                       Style::SwitchItem,
                       "",
                       i ? Icon::List : Icon::Grid,
                       List == bool(i) ? Selected : 0,
                       Style::Control - 2 * Style::SwitchPad,
                       Muted))
            {
                List    = i != 0;
                Command = [this] { SavePreferences(); };
            }
            Tip(i ? "List" : "Gallery");
        }
        if (!narrow)
            Box(browse - Style::Gutter, Style::Section + Style::Gap, 1 / Scale, Style::Gutter, Line, 0);
        if (Button("browse", browse, Style::Section, Style::OpenWidth, "Open project…", Icon::Open))
            BrowseProject();
        ImGui::OpenPopupOnItemClick("folder");
        Tip("Right-click to open a project folder");
        ImGui::SetNextWindowPos(At(browse, Style::Section + Style::Control + Style::Unit));
        if (ImGui::BeginPopup("folder"))
        {
            if (MenuAction("Open project folder…", Icon::Folder, Style::FieldWidth))
                Command = [this] { BrowseProject(true); };
            ImGui::EndPopup();
        }
        if (Button("new", create, Style::Section, Style::CreateWidth, "New project", Icon::Add, Blue))
            NewProject();
        ImGui::PopStyleVar(2);
        y += Style::Control + Style::Section;
        const auto favorites = Group(true);
        const auto recent    = Group(false);
        ProjectNavigation(favorites, recent);
        if (!ImGui::IsPopupOpen("project menu") && !ImGui::IsPopupOpen("choose engine"))
            Menu.reset();
        if (ImGui::GetMouseClickedCount(ImGuiMouseButton_Left) == 1)
            PictureClick = 0;
        if (Projects.empty())
        {
            Empty(y,
                  Icon::Folder,
                  Busy() ? "Loading projects…" : "No projects yet",
                  Busy() ? "Checking your recent projects." : "Open an existing project or create your first one.");
            y += Style::DownloadHeight + Style::Gutter;
            if (!Busy() && Versions.empty() && Button("engine", Left, y, 164, "Add an engine", Icon::Cube, Blue))
                Configure();
        }
        else
        {
            bool any = false;
            for (bool pinned : {true, false})
            {
                const auto& group = pinned ? favorites : recent;
                if (group.empty())
                    continue;
                any              = true;
                auto       label = pinned ? "Pinned" : "Recent projects";
                const auto size  = List ? Style::Body : Style::Group;
                if (List)
                {
                    Box(Left, y, Span, Style::Control, Style::Header, Style::Radius);
                    Text(Left + Span * Style::EngineColumn, y + 12, "Engine version", Style::Detail, Style::Secondary);
                    if (Span > Style::DateBreak)
                    {
                        const auto column = Left + Span * Style::DateColumn;
                        Text(column, y + 12, "Last opened", Style::Detail, Style::Secondary);
                        if (!ByName)
                            Symbol(column + Measure("Last opened", Style::Detail) + Style::Gap,
                                   y + 10,
                                   Icon::Down,
                                   Style::SmallSymbol,
                                   Muted);
                    }
                }
                const float x       = Left + (List ? Style::PinColumn : 0);
                const float heading = y + (List ? 11 : 4);
                const float detail  = List ? Style::Detail : Style::Body;
                const float ascent  = Bold->GetFontBaked(std::round(size * Scale))->Ascent;
                const float offset  = (ascent - Regular->GetFontBaked(std::round(detail * Scale))->Ascent) / Scale;
                Text(x, heading, label, size, Ink, true);
                const auto  count  = std::to_string(group.size());
                const float countX = x + Measure(label, size, true) + Style::Gap;
                Text(countX, heading + offset, count, detail, Muted);
                if (List && ByName)
                    Symbol(countX + Measure(count, detail) + Style::Gap, y + 10, Icon::Up, Style::SmallSymbol, Muted);
                y += List ? Style::Control : Style::HeadingHeight;
                const int   cols  = List ? 1 : Columns(Span, pinned);
                const float width = (Span + Style::Gutter) / cols - Style::Gutter;
                // Leave room for the removal notice without shrinking the text strip.
                const float height = List ? Style::Row : width * (Removed ? .465f : 9.f / 16) + Style::Footer;
                int         i      = 0;
                for (auto item : group)
                {
                    const float row = y + (i / cols) * (height + (List ? 0 : Style::Gutter));
                    ImGui::PushID(item->File.u8string().c_str());
                    Card(*item, Left + (i % cols) * (width + Style::Gutter), row, width, height);
                    ImGui::PopID();
                    ++i;
                }
                y += ((i + cols - 1) / cols) * (height + (List ? 0 : Style::Gutter)) +
                     (List ? Style::Section : Style::Gap);
            }
            if (!any)
                Empty(y, Icon::Search, "No matching projects", "Try a different name or clear the search field.");
        }
        if (!ProjectDialogOpen() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ImGui::IsWindowHovered() &&
            ImGui::GetHoveredID() == 0 && ImGui::GetActiveID() == 0)
            ClearSelection();
        EndContent(y + (Removed ? Style::NoticeHeight : 0), Style::Unit);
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
        const float right = x + width, foot = y + height - Style::Footer;
        const bool  visible = ImGui::IsRectVisible(At(x, y), At(right, y + height));
        ImGui::SetNextItemAllowOverlap();
        const bool clicked = Hit("project", x, y, width, height);
        const auto body    = ImGui::GetItemID();
        if (MoveFocus == item.File)
        {
            auto* window = ImGui::GetCurrentWindow();
            ImGui::SetFocusID(body, window);
            ImGui::SetNavCursorVisible(true);
            ImGui::ScrollToRect(window, {At(x, y), At(right, y + height)});
            Redraw = true;
        }
        if (!visible)
            return;
        auto        state   = ItemState();
        const auto& io      = ImGui::GetIO();
        const bool  focused = ImGui::IsItemFocused() && ProjectKeys() && !state.Disabled;
        bool        open =
            focused && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
        const bool selected = SelectedFiles.count(item.File) != 0;
        const bool context  = Menu && Menu->File == item.File;
        const auto action   = ImGui::GetID("open");
        state.Hovered |= context || ImGui::GetActiveID() == ImGui::GetID("check") || ImGui::GetActiveID() == action ||
                         (ImGui::GetFocusID() == action && ImGui::GetIO().NavVisible);
        const bool hover = !state.Disabled && (selected || state.Hovered || state.Focused);
        bool       menu =
            ImGui::IsItemClicked(ImGuiMouseButton_Right) || (state.Focused && ImGui::IsKeyPressed(ImGuiKey_Menu));
        // Keep keyboard focus on the project, but start each layout with its own paint.
        auto paint = Animate(Style::Colors(List ? Style::Kind::Row : Style::Kind::Card, state, List ? 0 : Surface),
                             ImGui::GetID(List ? "project row" : "project card"));
        if (selected && !state.Disabled)
        {
            paint.Fill   = Selected;
            paint.Edge   = state.Focused ? Accent : Style::Indicator;
            paint.Reveal = 1;
        }
        const float tx = List ? x + Style::NameColumn : x + Style::Inset;
        const float ty = List ? y + Style::Gutter : foot + Style::Inset;
        const float px = List ? x + Style::PinColumn : x, py = List ? y + (height - Style::Thumbnail) / 2 : y;
        const float pw = List ? Style::PreviewWidth : width, ph = List ? Style::Thumbnail : height - Style::Footer;
        if (!List)
        {
            // Concentric fills keep the rounded corners continuous while the outer pixel fades.
            auto outline = [&](float size, ImU32 color) {
                const float edge = std::round(size * Scale) / Scale;
                Box(x - edge, y - edge, width + 2 * edge, height + 2 * edge, color, Style::CardRadius + edge);
            };
            if (paint.Reveal > 0)
                outline(Style::CardHoverEdge, Style::Fade(paint.Edge, paint.Reveal));
            outline(Style::CardEdge, paint.Edge);
        }
        Box(x, y, width, height, paint.Fill, List ? Style::Radius : Style::CardRadius);
        if (List)
        {
            Box(x, y + height - 1 / Scale, width, 1 / Scale, Line, 0);
            if (paint.Mark)
                Box(x, y, Style::RowMark, height, paint.Mark, 1);
        }
        if (!Picture(item.Picture, px, py, pw, ph, List ? Style::Radius : Style::CardRadius, !List))
        {
            Box(px, py, pw, ph, Style::Placeholder, Style::Radius);
            const float side = List ? Style::Section : 40;
            Symbol(px + (pw - side) / 2, py + (ph - side) / 2, Icon::Cube, side, Accent);
        }
        if (state.Disabled)
            Box(px, py, pw, ph, Style::Scrim, Style::Radius);
        else if (selected)
            Box(px, py, pw, ph, IM_COL32(69, 151, 255, 32), List ? Style::Radius : Style::CardRadius);
        if (List && paint.Edge)
            Box(x, y, width, height, 0, Style::Radius, paint.Edge);
        float nameWidth = List ? Span * Style::EngineColumn - Style::NameColumn - Style::Gutter :
                                 width - Style::PinInset - Style::Gutter;
        Text(tx, ty, item.Name, Style::Name, paint.Text, true, nameWidth);
        Text(tx,
             ty + (List ? Style::Section : Style::PathOffset),
             DisplayPath(item.File.parent_path()),
             Style::Detail,
             state.Disabled ? Style::Disabled : Muted,
             false,
             List ? nameWidth : width - 2 * Style::Inset);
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
        auto       engine     = item.Engine.empty() ? "Choose version" : item.Engine;
        const bool showEngine = !List && problem.empty() && !item.Engine.empty();
        if (showEngine)
            engine = "Kans3D " + engine;
        const float baseline  = List ? y + 30 : foot + Style::MetaOffset;
        auto        opened    = Launcher::FormatLastOpened(std::time(nullptr), item.LastOpened);
        const float textSize  = List ? Style::Body : Style::Detail;
        const float dateWidth = Measure(opened, textSize);
        const bool  date      = List ? Span > Style::DateBreak : width > dateWidth + Style::CardDateSpace;
        const float leading   = showEngine ? Style::Section : 0;
        const ImU32 detail    = state.Disabled ? Style::Disabled : List ? Ink : Style::Secondary;
        if (showEngine)
            Symbol(tx, baseline - 3, Icon::Cube, Style::Symbol, detail);
        Text(List ? x + Span * Style::EngineColumn : tx + leading,
             baseline,
             problem.empty() ? engine : problem,
             textSize,
             problem.empty() ? detail : Danger,
             false,
             List ? (date ? Span * (Style::DateColumn - Style::EngineColumn) - Style::Pad :
                            Span * (1 - Style::EngineColumn) - Style::RowActions) :
                    width - 2 * Style::Inset - leading - (date ? dateWidth + Style::Gap : 0));
        if (date)
            Text(List ? x + Span * Style::DateColumn : right - Style::Inset,
                 baseline,
                 opened,
                 textSize,
                 detail,
                 false,
                 List ? Span * (1 - Style::DateColumn) - Style::RowActions : 0,
                 !List);
        const float actionY = List ? y + Style::Gutter : foot + Style::Unit;
        if ((hover || paint.Reveal > 0) && !item.Missing && SelectedFiles.size() < 2 &&
            Button("open",
                   right - (List ? Style::RowOpenInset : Style::OpenInset),
                   List ? actionY : foot - Style::Control - Style::Pad,
                   Style::OpenAction,
                   "Open",
                   Icon::Open,
                   Blue,
                   Style::Control,
                   Ink,
                   Icon::None,
                   selected ? 1.f : paint.Reveal,
                   hover))
        {
            // The first click can reduce a group to one and reveal Open under the pointer.
            if (PictureClick != body || !ImGui::IsMouseReleased(ImGuiMouseButton_Left))
                open = true;
        }
        if (Button("pin",
                   List ? x + 32 : right - Style::PinInset,
                   actionY,
                   Style::Control,
                   "",
                   item.Pinned ? Icon::PinFilled : Icon::Pin,
                   0,
                   Style::Control,
                   item.Pinned ? Accent : Muted))
        {
            open    = false;
            Command = [this, item] { Pin(item); };
        }
        Tip(item.Pinned ? "Unpin project" : "Pin project");
        if (Button("more", right - Style::MoreInset, actionY, Style::Control, "", Icon::More, 0, Style::Control, Muted))
            menu = true;
        bool check = false;
        if (hover || !SelectedFiles.empty())
        {
            const float cx = x + (List ? Style::Gap : Style::Pad);
            const float cy = y + (List ? (height - 20) / 2 : Style::Pad);
            ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
            check = Hit("check", cx - 4, cy - 4, 28, 28);
            menu |= ImGui::IsItemClicked(ImGuiMouseButton_Right);
            ImGui::PopItemFlag();
            Box(cx, cy, 20, 20, selected ? Blue : Dark, 3, Style::Outline);
            if (selected)
                Symbol(cx + 1, cy + 1, Icon::Check, Style::ButtonSymbol, Style::White);
        }
        if (menu)
        {
            if (!selected)
                Select(item.File, false, false);
            Menu     = item;
            ShowMenu = true;
        }
        else if (open && SelectedFiles.size() < 2)
            Command = [this, item] { Open(item.File); };
        else if (check || (clicked && !open) || (focused && ImGui::IsKeyPressed(ImGuiKey_Space, false)))
        {
            if (clicked && ImGui::IsMouseReleased(ImGuiMouseButton_Left))
                PictureClick = body;
            Select(item.File, check || io.KeyCtrl, !check && io.KeyShift);
            if (check)
                ImGui::SetFocusID(body, ImGui::GetCurrentWindow());
            Redraw = true;
        }
    }

    void Pages::MenuHeading(const char* label, float width)
    {
        const auto  pos = ImGui::GetCursorScreenPos();
        const float x = pos.x / Scale, y = (pos.y - Origin) / Scale;
        ImGui::Dummy({(width - 2 * Style::Gap) * Scale, Style::Control * Scale});
        float offset = Style::Pad;
        for (const char* letter = label; *letter; ++letter)
        {
            std::string character(1, *letter);
            Text(x + offset, y + Style::Pad, character, Style::CaptionText, Muted, true);
            offset += Measure(character, Style::CaptionText, true) + 1;
        }
        float rule = offset + Style::Pad;
        Box(x + rule, y + 18, width - rule - 2 * Style::Gap - Style::Pad, 1 / Scale, Style::Outline, 0);
    }

    bool Pages::MenuAction(const std::string& label, Icon icon, float width, bool enabled, bool match, bool submenu)
    {
        const float height = Style::MenuRow + (match ? Style::Gutter : 0);
        const auto  pos    = ImGui::GetCursorScreenPos();
        const float x = pos.x / Scale, y = (pos.y - Origin) / Scale;
        const float content = width - 2 * Style::Gap;
        // Keep ImGui's pointer corridor, dismissal and arrow-key routing. Paint the
        // full hit rectangle ourselves, including the version's second line.
        const float padding = std::round(height * Scale) - ImGui::GetFontSize();
        ImGui::SetCursorScreenPos({pos.x, pos.y + std::floor(padding / 2)});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, padding});
        for (auto color :
             {ImGuiCol_Header, ImGuiCol_HeaderHovered, ImGuiCol_HeaderActive, ImGuiCol_Text, ImGuiCol_NavCursor})
            ImGui::PushStyleColor(color, ImU32(0));
        auto id      = "##" + label;
        bool clicked = submenu ? ImGui::BeginMenu(id.c_str()) : ImGui::MenuItem(id.c_str(), nullptr, false, enabled);
        if (!submenu && icon == Icon::Check)
            ImGui::SetItemDefaultFocus();
        ImGui::PopStyleColor(5);
        ImGui::PopStyleVar();
        auto state     = ItemState();
        state.Disabled = !enabled;
        auto paint     = Animate(Style::Colors(Style::Kind::Menu, state, 0, Ink, submenu && clicked));
        if (submenu && clicked)
        {
            EngineChoices();
            ImGui::EndMenu();
        }
        ImGui::SetCursorScreenPos({pos.x, pos.y + std::round(height * Scale)});
        ImGui::Dummy({content * Scale, 0});
        Box(x, y, content, height, paint.Fill, Style::Radius, paint.Edge);
        Symbol(x + Style::Pad, y + (height - Style::Symbol) / 2, icon, Style::Symbol, match ? Accent : paint.Text);
        const float indent =
            !enabled && icon == Icon::None && Versions.empty() ? Style::Pad : Style::Pad + Style::Symbol + Style::Gap;
        const auto tx = x + indent;
        Text(tx,
             y + (Style::MenuRow - Style::Body) / 2,
             label,
             Style::Body,
             paint.Text,
             match,
             content - indent - Style::Pad - (submenu ? Style::Gutter : 0));
        if (match)
            Text(tx, y + Style::Control, "Project version", Style::Detail, Muted);
        if (submenu)
            Symbol(x + content - 28, y + (height - Style::SmallSymbol) / 2, Icon::Next, Style::SmallSymbol, paint.Text);
        return clicked;
    }

    void Pages::EngineChoices()
    {
        const float paddingX  = 3 * Style::Gap + 2 * Style::Pad + Style::Symbol;
        float       menuWidth = Style::VersionWidth;
        for (const auto& version : Versions)
            menuWidth = std::max(
                menuWidth, paddingX + Measure("Kans3D " + version.Id, Style::Body, Menu->Engine == version.Release()));
        menuWidth = std::min(Width - 2 * Style::Gap, std::ceil(menuWidth));
        MenuHeading("ENGINE VERSION", menuWidth);
        if (Versions.empty())
            MenuAction("No versions installed", Icon::None, menuWidth, false);
        for (const auto& version : Versions)
        {
            bool active = Menu->Engine == version.Release();
            if (MenuAction("Kans3D " + version.Id,
                           active ? Icon::Check : Icon::None,
                           menuWidth,
                           version.Problem.empty(),
                           active))
                Command = [this, item = *Menu, id = version.Id] { Open(item.File, id); };
        }
    }

    void Pages::ProjectMenu()
    {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {Style::Gap * Scale, Style::Gap * Scale});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, 0});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, {0, 0});
        auto* background = ImGui::GetWindowDrawList();
        if (!ProjectChoice.empty() && !Working())
        {
            for (const auto& project : Projects)
                if (project.File == ProjectChoice)
                {
                    Menu = project;
                    ImGui::OpenPopup("choose engine");
                    Redraw = true;
                    break;
                }
            ProjectChoice.clear();
        }
        const bool choosing = Menu && ImGui::BeginPopup("choose engine");
#ifdef _WIN32
        Redraw |= ChoosingEngine && !choosing;
        ChoosingEngine = choosing;
#endif
        if (choosing)
        {
            auto origin = Origin;
            Origin      = 0;
            ImGui::TextUnformatted(Menu->Name.c_str());
            EngineChoices();
            if (MenuAction("Add an engine", Icon::Add, Style::VersionWidth))
                Command = [this] { Configure(); };
            Origin = origin;
            ImGui::EndPopup();
        }
        if (Menu && ImGui::BeginPopup("project menu"))
        {
            const auto pos = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
            background->PushClipRectFullScreen();
            for (int i = 1; i <= Style::ShadowSize; ++i)
            {
                const float d = i * Scale;
                background->AddRectFilled({pos.x - d, pos.y - d * .6f},
                                          {pos.x + size.x + d, pos.y + size.y + d * 1.4f},
                                          Style::Shadow(i),
                                          Style::CardRadius * Scale + d);
            }
            background->PopClipRect();
            auto origin      = Origin;
            Origin           = 0;
            const auto& item = *Menu;
            if (SelectedFiles.size() > 1)
            {
                const auto count = std::to_string(SelectedFiles.size());
                const bool unpin = AllPinned();
                MenuHeading("PROJECT LIST", Style::MenuWidth);
                if (MenuAction((unpin ? "Unpin " : "Pin ") + count + " projects",
                               unpin ? Icon::PinFilled : Icon::Pin,
                               Style::MenuWidth))
                    Command = [this, items = Selection()] { PinProjects(items); };
                if (MenuAction("Remove " + count + " from list", Icon::Minus, Style::MenuWidth))
                    Command = [this, items = Selection()] { ForgetProjects(items); };
            }
            else
            {
                MenuHeading("PROJECT", Style::MenuWidth);
                MenuAction("Open with another version", Icon::Cube, Style::MenuWidth, true, false, true);
                if (MenuAction("Open", Icon::Open, Style::MenuWidth, !item.Missing))
                    Command = [this, item] { Open(item.File); };
#ifdef _WIN32
                const char* show = "Show in File Explorer";
#else
                const char* show = "Show in file manager";
#endif
                if (MenuAction(show, Icon::Open, Style::MenuWidth))
                    Command = [this, item] {
                        if (auto error = EditorProcess::OpenInFileManager(item.File.parent_path()))
                            Notify(*error);
                    };
                ImGui::Dummy({0, Style::Gap * Scale});
                MenuHeading("PROJECT LIST", Style::MenuWidth);
                if (MenuAction(item.Pinned ? "Unpin project" : "Pin project",
                               item.Pinned ? Icon::PinFilled : Icon::Pin,
                               Style::MenuWidth))
                    Command = [this, item] { Pin(item); };
                if (MenuAction("Remove from list", Icon::Minus, Style::MenuWidth))
                    Command = [this, item] { Forget(item); };
            }
            Origin = origin;
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar(3);
    }
} // namespace Kans::Hub
