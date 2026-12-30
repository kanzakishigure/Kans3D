#include "KansEditorCore/Launcher/LauncherModel.h"
#include "Pages.h"

namespace Kans::Hub
{
    void Pages::SetupPage()
    {
        float x = Left, right = Left + Span;
        auto  cancel = [this] {
            FirstStart = false;
            Navigate(Page::Engines);
            SavePreferences(false);
        };
        if (Current == Page::Ready)
        {
            Text(x, 32, "Kans3D is ready", 24, Ink, true);
            Text(x, 89, "Open an existing project or choose a template to start a new one.", 16, Muted);
            if (Button("open", x, 146, 150, "Open project...", Icon::Open))
                BrowseProject();
            if (Button("openFolder", x + 162, 146, 150, "Open folder...", Icon::Folder))
                BrowseProject(true);
            if (Button("create", x + 324, 146, 150, "New project", Icon::Add, Blue))
                NewProject();
            if (Button("back", x, 222, 150, "Go to projects", Icon::None, 0, 34, Accent))
                Navigate(Page::Projects);
            return;
        }
        if (Current == Page::Installing)
        {
            Text(x, 32, "Download and install", 24, Ink, true);
            Downloads(91);
            if (Button("all", x, 218, 160, "View all downloads"))
            {
                FirstStart = false;
                Navigate(Page::Downloads);
            }
            return;
        }
        const float tight = std::clamp((486 - (Height - Top)) / 66.f, 0.f, 1.f);
        const float field = 107 - 25 * tight, cards = 198 - 35 * tight, pitch = 82 - 13 * tight,
                    cardHeight = 69 - 8 * tight;
        Text(x, 30 - 16 * tight, Repair ? "Manage components" : "Install Kans3D", 24, Ink, true);
        if (!Release())
        {
            Text(x,
                 104,
                 LoadingCatalog() ? "Checking available versions..." :
                 !Offline.empty() ? "Cannot load versions" :
                 Repair           ? "This version is unavailable." :
                                    "No new versions are available.",
                 18,
                 Ink,
                 true);
            Text(x, 140, Offline, 15, Danger, false, Span);
            if (!LoadingCatalog() && Button("retry", x, 191, 138, "Check again", Icon::None, Blue))
                CheckUpdates();
            if (Button("cancel", right - 140, 191, 140, "Go to engines"))
                cancel();
            EndContent(250);
            return;
        }
        Text(x, field - 25, "Engine version", 15, Ink, true);
        Text(x + 250, field - 25, "Install folder", 15, Ink, true);
        if (Space.Problem.empty())
            Text(right, field - 25, Bytes(Space.Free) + " free", 14, Muted, false, 0, true);
        ImGui::SetCursorScreenPos(At(x, field));
        ImGui::SetNextItemWidth(230 * Scale);
        std::string selection;
        ImGui::BeginDisabled(Repair);
        if (ImGui::BeginCombo("##version", Id.c_str()))
        {
            for (const auto& release : Catalog.at("versions"))
            {
                auto id = release.at("id").get<std::string>();
                if (!HasRelease(id) && ImGui::Selectable(id.c_str(), id == Id))
                    selection = id;
            }
            ImGui::EndCombo();
        }
        FolderPath   = DisplayPath(fs::u8path(FolderPath));
        bool changed = Input("##install", x + 250, field, Span - 369, FolderPath);
        if (Button("browse", right - 110, field, 110, "Browse...", Icon::Open))
        {
            Folder(FolderPath);
            changed = true;
        }
        ImGui::EndDisabled();
        if (!selection.empty())
            SelectVersion(selection);
        if (changed)
            Validate();
        if (!Space.Problem.empty())
            Text(x + 250, field + 38, Space.Problem, 14, Danger, false, Span - 250);
        Text(x, cards - 25, "Components", 16, Ink, true);
        const auto& components = Release()->at("components");
        Names       keys       = {"engine", "symbols", "samples", "nativeaot"};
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
            if (Button(key.c_str(), px, py, w, "", Icon::None, on ? IM_COL32(34, 51, 71, 255) : 0, cardHeight) &&
                key != "engine")
            {
                if (on)
                    Components.erase(key);
                else
                    Components.insert(key);
                Validate();
            }
            Box(px, py, w, cardHeight, 0, 5, on ? IM_COL32(69, 120, 173, 255) : Line);
            Box(px + 13, py + 25, 19, 19, Dark, 3);
            if (on)
                Symbol(px + 16, py + 29, Icon::Check, 12, key == "engine" ? Muted : Accent);
            Text(px + 45, py + 16, ComponentName(key), 15, Ink, true, w - 136);
            auto help = key == "engine"    ? "Required to open and create projects" :
                        key == "symbols"   ? "Debug code and read crash reports" :
                        key == "samples"   ? "Example projects for Kans3D" :
                        key == "nativeaot" ? "Build native executables with NativeAOT" :
                                             "Optional component";
            Text(px + 45, py + 40, help, 14, Muted, false, w - 115);
            Text(px + w - 14, py + 28, Bytes(size), 14, Muted, false, 0, true);
            ++i;
        }
        float y = cards + ((i + 1) / 2) * pitch + 10 - 6 * tight;
        Text(x, y, "Download", 15, Muted);
        Text(x + 79, y, Bytes(Space.Download), 15, Ink, true);
        Text(right - 103, y, "Space required", 15, Muted, false, 0, true);
        Text(right, y, Bytes(Space.Required), 15, Ink, true, 0, true);
        y = std::max(y + 46 - 13 * tight, Height - Top - 68);
        Box(0, y, Width, 68, IM_COL32(25, 25, 28, 255), 0);
        Box(0, y, Width, 1, Line, 0);
        if (Button("cancel", right - 276, y + 17, 72, "Cancel"))
            cancel();
        ImGui::BeginDisabled(!Space.Problem.empty() || Busy());
        if (Button("install", right - 194, y + 17, 194, "Download and install", Icon::Download, Blue))
            Command = [this] {
                Validate();
                if (!Space.Problem.empty())
                    return;
                Jobs.push_back({Id, FolderPath, Names(Components.begin(), Components.end()), Repair});
                Run(Jobs.size() - 1);
                Navigate(Page::Installing);
            };
        ImGui::EndDisabled();
        EndContent(y + 30);
    }

    void Pages::NewPage()
    {
        float x = Left, right = Left + Span;
        Text(x, 32, "New project", 24, Ink, true);
        if (Button("cancel", right - 100, 26, 100, "Cancel"))
            Navigate(Page::Projects);
        if (Id.empty())
        {
            Text(x, 100, "Add an engine to create a project.", 17, Muted);
            if (Button("engines", x, 156, 154, "Go to engines", Icon::None, Blue))
                Navigate(Page::Engines);
            return;
        }
        Text(x, 102, "Engine version", 15, Ink, true);
        ImGui::SetCursorScreenPos(At(x + 160, 92));
        ImGui::SetNextItemWidth((Span - 160) * Scale);
        bool changed = false;
        if (ImGui::BeginCombo("##version", Id.c_str()))
        {
            for (const auto& version : Versions)
                if (version.Problem.empty() && ImGui::Selectable(version.Id.c_str(), Id == version.Id))
                {
                    Id      = version.Id;
                    changed = true;
                }
            ImGui::EndCombo();
        }
        if (changed)
            LoadTemplates();
        Text(x, 158, "Project name", 15, Ink, true);
        Input("##name", x + 160, 148, Span - 160, Name);
        Text(x, 214, "Project folder", 15, Ink, true);
        Parent = DisplayPath(fs::u8path(Parent));
        Input("##folder", x + 160, 204, Span - 282, Parent);
        if (Button("browse", right - 110, 204, 110, "Browse...", Icon::Open))
            Folder(Parent);
        Text(x, 267, "Template", 17, Ink, true);
        if (Templates.empty())
            Text(x, 314, "No templates found in this version.", 15, Muted);
        int   cols = std::max(1, int(Span / 240));
        float w    = (Span + 14) / cols - 14;
        int   i    = 0;
        for (const auto& item : Templates)
        {
            auto px = x + (i % cols) * (w + 14), py = 303.f + (i / cols) * 80;
            if (Button(item.Folder.u8string().c_str(),
                       px,
                       py,
                       w,
                       item.Name,
                       Icon::Cube,
                       item.Folder == Source ? Selected : Surface,
                       66))
                Source = item.Folder;
            if (item.Folder == Source)
                Box(px, py, w, 66, 0, 5, Accent);
            ++i;
        }
        float y       = 323 + std::max(1, (i + cols - 1) / cols) * 80;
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
        EndContent(y + 54);
    }
} // namespace Kans::Hub
