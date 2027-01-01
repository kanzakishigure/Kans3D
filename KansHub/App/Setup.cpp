#include <GLFW/glfw3.h>
#include "KansEditorCore/Launcher/LauncherModel.h"
#include "Pages.h"
#include "Setup/Maintenance.h"

namespace Kans::Hub
{
    std::string Pages::VersionField(float x, float y, float width, const Names& options)
    {
        const auto start = At(x, y), end = At(x + width, y + Style::Control);
        ImGui::SetCursorScreenPos(start);
        ImGui::SetNextItemWidth(end.x - start.x);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                            {Style::Gap * Scale, (end.y - start.y - ImGui::GetFontSize()) / 2});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {Style::Gap * Scale, Style::Gap * Scale});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, 0});
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, Style::Navigation);
        ImGui::PushStyleColor(ImGuiCol_NavCursor, Accent);
        const float popupWidth = end.x - start.x;
        ImGui::SetNextWindowSizeConstraints({popupWidth, 0}, {popupWidth, Height * Scale});
        std::string selection;
        const bool  open = ImGui::BeginCombo("##version", nullptr, ImGuiComboFlags_NoArrowButton);
        if (open)
        {
            const float menuWidth = ImGui::GetContentRegionAvail().x / Scale + 2 * Style::Gap;
            for (const auto& option : options)
                if (MenuAction(option, option == Id ? Icon::Check : Icon::None, menuWidth))
                    selection = option;
            ImGui::EndCombo();
        }
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(3);
        const auto state = ItemState();
        const auto color = state.Disabled ? Style::Disabled : Ink;
        Text(x + Style::Pad, y + 10, Id, Style::Body, color, false, width - 2 * Style::Pad - Style::Control);
        Box(x + width - Style::Control, y, Style::Control, Style::Control, open || state.Hovered ? Quiet : Surface);
        Symbol(x + width - 26, y + 10, Icon::Expand, Style::SmallSymbol, color);
        return selection;
    }

    void Pages::SetupPage()
    {
        float x = Left, right = Left + Span;
#ifdef _WIN32
        if (Installer && InstallerStatus())
            return;
#endif
        const bool hubOnly  = Installer && Installer->Engine.empty();
        const bool packaged = LocalRelease.has_value() && Repair;
        auto       cancel   = [this] {
            if (Installer)
            {
                glfwSetWindowShouldClose(Window, 1);
                return;
            }
            FirstStart = false;
            Navigate(Page::Engines);
            SavePreferences(false);
        };
        if (Current == Page::Ready)
        {
            Symbol(x, Style::TitleY - 4, Icon::Check, 32, Style::Complete);
            Text(x + 44, Style::TitleY, "Kans3D is ready", Style::Title, Ink, true);
            Text(x, 84, "Open an existing project or choose a template to start a new one.", Style::Name, Muted);
            if (Button("open", x, 132, Style::OpenWidth, "Open project…", Icon::Open))
                BrowseProject();
            if (Button("openFolder", x + 164, 132, 144, "Open folder…", Icon::Folder))
                BrowseProject(true);
            if (Button("create", x + 320, 132, Style::CreateWidth, "New project", Icon::Add, Blue))
                NewProject();
            Box(x, 200, Span, 1 / Scale, Line, 0);
            if (Button("back", x - Style::Pad, 220, 120, "Go to projects", Icon::None, 0, Style::Control, Accent))
                Navigate(Page::Projects);
            EndContent(256);
            return;
        }
        if (Current == Page::Installing)
        {
            Text(x, Style::TitleY, "Download and install", Style::Title, Ink, true);
            Downloads(Style::ContentY);
            if (Button("all", x, 208, 192, "View all downloads", Icon::Download))
            {
                FirstStart = false;
                Navigate(Page::Downloads);
            }
            return;
        }
        const float tight = std::clamp((486 - (Height - Top)) / 66.f, 0.f, 1.f);
        const float field = 107 - 25 * tight, cards = 198 - 35 * tight, pitch = 82 - 13 * tight,
                    cardHeight = 69 - 8 * tight;
        const char* title      = hubOnly   ? (Repair ? "Manage Kans Hub" : "Install Kans Hub") :
                                 Repair    ? "Manage components" :
                                 Installer ? "Install Kans3D and Kans Hub" :
                                             "Install Kans3D";
        Text(x, Style::TitleY - 16 * tight, title, Style::Title, Ink, true);
        if (!Release())
        {
            Empty(Style::ContentY,
                  LoadingCatalog()             ? Icon::Sync :
                  (!Offline.empty() || Repair) ? Icon::Warning :
                                                 Icon::Info,
                  LoadingCatalog() ? "Checking available versions…" :
                  !Offline.empty() ? "Cannot load versions" :
                  Repair           ? "This version is unavailable" :
                                     "No new versions available",
                  !Offline.empty() ? Offline : "You can also locate an existing installation on the Engines page.");
            if (!LoadingCatalog() && Button("retry", x, 208, 148, "Check again", Icon::Sync, Blue))
                CheckUpdates();
            if (Button("cancel", right - 144, 208, 144, Installer ? "Cancel" : "Go to engines"))
                cancel();
            EndContent(244);
            return;
        }
        Text(x, field - 26, hubOnly ? "Hub version" : "Engine version", Style::Body, Ink, true);
        Text(x + 250, field - 26, "Install folder", Style::Body, Ink, true);
        if (Space.Problem.empty())
        {
            const auto drive = fs::u8path(FolderPath).root_name().u8string();
            Text(right,
                 field - 25,
                 Bytes(Space.Free) + " free" + (drive.size() == 2 ? " on " + drive : ""),
                 Style::Detail,
                 Muted,
                 false,
                 0,
                 true);
        }
        Names versions;
        if (!packaged)
            for (const auto& release : Catalog.at("versions"))
            {
                auto id = release.at("id").get<std::string>();
                if (!HasRelease(id))
                    versions.push_back(id);
            }
        FolderPath = DisplayPath(fs::u8path(FolderPath));
        ImGui::BeginDisabled(Repair || Installer != nullptr);
        auto selection = VersionField(x, field, 230, versions);
        ImGui::EndDisabled();
        ImGui::BeginDisabled(Repair);
        bool changed = Input("##install", x + 250, field, Span - 374, FolderPath);
        if (Button("browse", right - 112, field, 112, "Browse…", Icon::Open))
        {
            Command = [this] { Folder(FolderPath, [this] { Validate(); }); };
        }
        ImGui::EndDisabled();
        if (!selection.empty())
            SelectVersion(selection);
        if (changed)
            Validate();
        if (!Space.Problem.empty())
            Text(x + 250, field + 40, Space.Problem, 14, Danger, false, Span - 250);
        Text(x, cards - 28, "Components", Style::Name, Ink, true);
        const auto& components = Release()->at("components");
        Names       keys       = {"engine", "symbols", "samples", "nativeaot", "SDK"};
        for (const auto& pair : components.items())
            if (std::find(keys.begin(), keys.end(), pair.key()) == keys.end())
                keys.push_back(pair.key());
        int   i = 0;
        float w = (Span - 12) / 2;
        for (const auto& key : keys)
        {
            if (!components.contains(key))
                continue;
            float    px = x + (w + 12) * (i % 2), py = cards + (i / 2) * pitch;
            bool     on   = Components.count(key) != 0;
            uint64_t size = 0;
            for (const auto& part : components.at(key))
                size += part.at("size").get<uint64_t>();
            const bool   required = key == "engine";
            const bool   clicked  = !required && Hit(key.c_str(), px, py, w, cardHeight);
            Style::Paint paint {Style::Choice, Ink, Style::ChoiceEdge};
            if (!required)
            {
                const auto state = ItemState();
                paint            = Style::Colors(Style::Kind::Button, state, on ? Selected : 0);
                if (!state.Focused)
                    paint.Edge = on ? Style::ChoiceEdge : Style::Outline;
                if (on && !state.Hovered && !state.Pressed)
                    paint.Fill = Style::Choice;
                paint = Animate(paint);
            }
            Box(px, py, w, cardHeight, paint.Fill, Style::PopupRadius, paint.Edge);
            if (clicked)
            {
                if (on)
                    Components.erase(key);
                else
                    Components.insert(key);
                Validate();
            }
            const float center = py + cardHeight / 2;
            Box(px + Style::Pad, center - 10, 20, 20, Dark, 3);
            if (on)
                Symbol(px + 13, center - 9, Icon::Check, Style::ButtonSymbol, required ? Muted : Accent);
            const auto  amount    = Bytes(size);
            const float available = w - 68 - Measure(amount, Style::Detail);
            Text(px + 44, center - 19, hubOnly ? "Kans Hub" : ComponentName(key), Style::Body, Ink, true, available);
            auto help = hubOnly            ? "Manage engines and projects" :
                        key == "engine"    ? "Required to open and create projects" :
                        key == "symbols"   ? "Debug code and read crash reports" :
                        key == "samples"   ? "Example projects for Kans3D" :
                        key == "SDK"       ? "Build C++ plugins" :
                        key == "nativeaot" ? "Build native apps with NativeAOT" :
                                             "Optional component";
            Text(px + 44, center + 5, help, Style::Detail, Muted, false, available);
            Text(px + w - 14, center - 7, amount, Style::Detail, Muted, false, 0, true);
            ++i;
        }
        float y = cards + ((i + 1) / 2) * pitch + 10 - 6 * tight;
        if (Installer && Installer->ManageHub)
        {
            auto& enabled = Installer->Bundle.Desktop;
            if (Hit("desktop", x, y - 6, 222, 30))
                enabled = !enabled;
            Box(x, y - 2, 20, 20, enabled ? Blue : Dark, 3, Style::Outline);
            if (enabled)
                Symbol(x + 1, y - 1, Icon::Check, Style::ButtonSymbol, Style::White);
            Text(x + 30, y, "Hub desktop shortcut", Style::Body, Ink);
            if (Installer->Foreign)
                Text(x + 236, y, "Default app stays the same", Style::Detail, Muted);
        }
        else
        {
            auto label =
                Installer || (packaged && !components.at("engine").at(0).contains("url")) ? "Package" : "Download";
            Text(x, y, label, 15, Muted);
            Text(x + Measure(label, Style::Body) + Style::Pad, y, Bytes(Space.Download), Style::Body, Ink, true);
        }
        Text(right - Measure(Bytes(Space.Required), Style::Body, true) - Style::Pad,
             y,
             "Space required",
             Style::Body,
             Muted,
             false,
             0,
             true);
        Text(right, y, Bytes(Space.Required), 15, Ink, true, 0, true);
        y = std::max(y + 46 - 13 * tight, Height - Top - 68);
        Box(0, y, Width, 68, Style::FooterBg, 0);
        Box(0, y, Width, 1 / Scale, Line, 0);
        if (Button("cancel", right - 288, y + 16, 76, "Cancel"))
            cancel();
        ImGui::BeginDisabled(!Space.Problem.empty() || Busy());
        auto action = Installer || packaged ? (Repair ? "Apply and repair" : "Install") : "Download and install";
        if (Button("install", right - 200, y + 16, 200, action, Icon::Download, Blue))
            Command = [this] {
                Validate();
                if (!Space.Problem.empty())
                    return;
#ifdef _WIN32
                if (Installer)
                {
                    if (Installer->Older && !Installer->AllowOlder)
                        Installer->Confirming = true;
                    else
                        StartInstaller();
                    return;
                }
#endif
                Jobs.push_back({Id, FolderPath, Names(Components.begin(), Components.end()), Repair});
                Run(Jobs.size() - 1);
                Navigate(Page::Installing);
            };
        ImGui::EndDisabled();
        EndContent(y + 67, 1);
    }

    void Pages::NewPage()
    {
        float x = Left, right = Left + Span;
        Text(x, Style::TitleY, "New project", Style::Title, Ink, true);
        if (Button("cancel", right - 100, Style::Section, 100, "Cancel"))
            Navigate(Page::Projects);
        if (Id.empty())
        {
            Empty(Style::ContentY, Icon::Cube, "No engine selected", "Add an engine to create a project.");
            if (Button("engines", x, 208, 160, "Go to engines", Icon::Cube, Blue))
                Navigate(Page::Engines);
            return;
        }
        Text(x, 94, "Engine version", Style::Body, Ink, true);
        Names versions;
        for (const auto& version : Versions)
            if (version.Problem.empty())
                versions.push_back(version.Id);
        auto selection = VersionField(x + 160, Style::ContentY, Span - 160, versions);
        if (!selection.empty())
        {
            Id = selection;
            LoadTemplates();
        }
        Text(x, 150, "Project name", Style::Body, Ink, true);
        Input("##name", x + 160, 140, Span - 160, Name);
        Text(x, 206, "Project folder", Style::Body, Ink, true);
        Parent = DisplayPath(fs::u8path(Parent));
        Input("##folder", x + 160, 196, Span - 284, Parent);
        if (Button("browse", right - 112, 196, 112, "Browse…", Icon::Open))
            Folder(Parent);
        Text(x, 264, "Template", Style::Group, Ink, true);
        if (Templates.empty())
            Text(x, 320, "No templates found in this version.", Style::Body, Muted);
        int   cols = std::max(1, int(Span / 240));
        float w    = (Span + Style::Inset) / cols - Style::Inset;
        int   i    = 0;
        for (const auto& item : Templates)
        {
            auto       px = x + (i % cols) * (w + Style::Inset), py = 304.f + (i / cols) * 80;
            const bool selected = item.Folder == Source;
            if (Hit(item.Folder.u8string().c_str(), px, py, w, 64))
                Source = item.Folder;
            auto paint = Animate(Style::Colors(Style::Kind::Button, ItemState(), selected ? Selected : Surface));
            Box(px, py, w, 64, paint.Fill, Style::CardRadius, paint.Edge ? paint.Edge : Line);
            Symbol(px + Style::Inset, py + 20, Icon::Cube, 24, selected ? Accent : Muted);
            Text(px + 52, py + 24, item.Name, Style::Name, paint.Text, true, w - 96);
            if (selected)
                Symbol(px + w - 36, py + 22, Icon::Check, Style::Symbol, Accent);
            ++i;
        }
        float y       = 312 + std::max(1, (i + cols - 1) / cols) * 80;
        auto  problem = Launcher::NewProjectProblem(fs::u8path(Parent), Name);
        Text(x,
             y + 10,
             problem ? *problem : DisplayPath(fs::u8path(Parent) / fs::u8path(Name)),
             14,
             problem ? Danger : Muted,
             false,
             Span - 190);
        ImGui::BeginDisabled(bool(problem) || Source.empty() || Working());
        if (Button("create", right - 170, y, 170, "Create and open", Icon::Add, Blue))
            Command = [this] { Create(); };
        ImGui::EndDisabled();
        EndContent(y + Style::Control);
    }
} // namespace Kans::Hub
