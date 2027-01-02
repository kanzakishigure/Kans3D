#include "KansEditorCore/Launcher/EditorProcess.h"
#include "Pages.h"

namespace Kans::Hub
{
    void Pages::EnginesPage()
    {
        const float right = Left + Span;
        Text(Left, Style::TitleY, "Installed versions", Style::Title, Ink, true);
        if (Button("locate", right - 304, Style::Section, 156, "Locate engine…", Icon::Open))
        {
            Choose(DefaultFolder, "Locate engine", [this](const fs::path& path) { LocateEngine(path); });
        }
        if (Button("add", right - 136, Style::Section, 136, "Add version", Icon::Add, Blue))
            Configure();
        float       y     = Style::ContentY;
        const int   cols  = Columns(Span, true);
        const float width = (Span + Style::Gutter) / cols - Style::Gutter;
        const float pitch = Style::EngineHeight + Style::Gutter;
        int         i     = 0;
        if (Versions.empty())
        {
            Empty(y, Icon::Cube, "No engines installed", "Locate an existing engine or add a version.");
            y += Style::DownloadHeight + Style::Gutter;
        }
        for (const auto& version : Versions)
        {
            ImGui::PushID(&version);
            const float x = Left + (i % cols) * (width + Style::Gutter), top = y + (i / cols) * pitch;
            const float inset = x + Style::Gutter, inner = width - 2 * Style::Gutter;
            Box(x, top, width, Style::EngineHeight, Surface, Style::CardRadius, Line);
            Symbol(inset, top + 22, Icon::Cube, 34, Accent);
            Text(inset + 48, top + 30, "Kans3D " + version.Id, Style::Group, Ink, true, width - 124);
            Text(inset, top + 66, DisplayPath(version.Folder), Style::Body, Muted, false, inner);
            Box(inset, top + 102, inner, 1 / Scale, Line, 0);
            if (Button("options", x + width - 48, top + 20, Style::Control, "", Icon::More, 0))
                ImGui::OpenPopup("options");
            Tip("Version options");
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {Style::Gap * Scale, Style::Gap * Scale});
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, 0});
            if (ImGui::BeginPopup("options"))
            {
                MenuHeading("ENGINE", Style::FieldWidth);
                if (MenuAction("Show folder", Icon::Folder, Style::FieldWidth))
                    Command = [this, folder = version.Folder] {
                        if (auto error = EditorProcess::OpenInFileManager(folder))
                            Notify(*error);
                    };
                if (MenuAction("Check files", Icon::Check, Style::FieldWidth))
                    Command = [this] { Refresh(true); };
                if (!version.Managed && MenuAction("Remove from list…", Icon::Minus, Style::FieldWidth))
                    RemoveId = version.Id;
                ImGui::EndPopup();
            }
            ImGui::PopStyleVar(2);
            if (!version.Problem.empty())
            {
                Symbol(inset, top + 132, Icon::Warning, Style::Symbol, Danger);
                Text(inset + 28, top + 134, "Missing or damaged", Style::Name, Danger, true);
                Text(inset, top + 168, version.Problem, Style::Body, Muted, false, inner);
            }
            else
            {
                int row = 0;
                for (std::string name : {"engine", "symbols", "samples", "nativeaot", "SDK"})
                {
                    bool present = std::find(version.Components.begin(), version.Components.end(), name) !=
                                   version.Components.end();
                    Symbol(
                        inset, top + 122 + 25 * row, present ? Icon::Check : Icon::Minus, Style::ButtonSymbol, Accent);
                    Text(inset + 30, top + 124 + 25 * row, ComponentName(name), Style::Body, present ? Ink : Muted);
                    for (const auto& job : Jobs)
                        if (job.Id == version.Id && !job.Done && !present &&
                            std::find(job.Components.begin(), job.Components.end(), name) != job.Components.end())
                        {
                            Text(inset + inner,
                                 top + 124 + 25 * row,
                                 job.Running         ? "Downloading" :
                                 job.Failure.empty() ? "Paused" :
                                                       "Failed",
                                 Style::Detail,
                                 job.Failure.empty() ? Muted : Danger,
                                 false,
                                 0,
                                 true);
                            break;
                        }
                    ++row;
                }
            }
            if (version.Managed)
            {
                if (Button("uninstall", inset + inner - 116, top + 268, 116, "Uninstall", Icon::Minus))
                    RemoveId = version.Id;
            }
            else
                Text(inset,
                     top + 247,
                     "Nothing was installed. You can delete this folder.",
                     Style::Detail,
                     Muted,
                     false,
                     inner);
            if (Button("components",
                       inset,
                       top + 268,
                       version.Managed ? inner - 124 : inner,
                       version.Managed ? (version.Problem.empty() ? "Manage components" : "Repair version") :
                                         "Show folder"))
                Command = [this, version] {
                    if (version.Managed)
                        Configure(version.Id, true);
                    else if (auto error = EditorProcess::OpenInFileManager(version.Folder))
                        Notify(*error);
                };
            ImGui::PopID();
            ++i;
        }
        y += ((i + cols - 1) / cols) * pitch + Style::Inset;
        Text(Left, y, "Downloads", Style::Group, Ink, true);
        if (!FreeSpace.empty())
        {
            const float room = Span - 160;
            Text(right - std::min(room, Measure(FreeSpace, Style::Detail)),
                 y + 3,
                 FreeSpace,
                 Style::Detail,
                 Muted,
                 false,
                 room);
        }
        Downloads(y + Style::HeadingHeight);
        if (!RemoveId.empty())
        {
            const auto version = Find(RemoveId);
            const bool managed = version && version->Managed;
            if (auto remove = Confirm(managed ? "Uninstall engine?" : "Remove from list?",
                                      managed ? "Your projects, settings, recent list and own files stay." :
                                                "Nothing was installed. You can delete this folder.",
                                      "Kans3D " + RemoveId,
                                      managed ? "Uninstall" : "Remove",
                                      managed))
            {
                if (*remove)
                    Command = [this, id = RemoveId] { RemoveVersion(id); };
                RemoveId.clear();
            }
        }
    }

    void Pages::Downloads(float y)
    {
        if (Jobs.empty())
        {
            Empty(y, Icon::Download, "No downloads", "Engine and component downloads will appear here.");
            y += Style::DownloadHeight;
        }
        size_t index = 0;
        for (const auto& job : Jobs)
        {
            if (Current == Page::Installing && index != Active)
            {
                ++index;
                continue;
            }
            ImGui::PushID(&job);
            const auto& p         = job.Status;
            float       ratio     = job.Ratio();
            const float x = Left + 72, right = Left + Span - 168;
            const bool  failed = !job.Failure.empty();
            const ImU32 color  = failed ? Danger : job.Done ? Style::Complete : job.Running ? Accent : Muted;
            Box(Left, y, Span, Style::DownloadHeight, Surface, Style::CardRadius);
            if (Current != Page::Installing)
            {
                if (index)
                    Box(Left, y, Span, Style::Gap, Surface, 0);
                if (index + 1 < Jobs.size())
                {
                    Box(Left, y + Style::DownloadHeight - Style::Gap, Span, Style::Gap, Surface, 0);
                    Box(Left, y + Style::DownloadHeight - 1 / Scale, Span, 1 / Scale, Line, 0);
                }
            }
            std::string status  = failed                ? "Download failed" :
                                  job.Done              ? "Installed" :
                                  !job.Running          ? "Paused" :
                                  p.Stage == "download" ? "Downloading" :
                                  p.Stage == "unpack"   ? "Unpacking" :
                                  p.Stage == "verify"   ? "Checking files" :
                                  job.Finishing()       ? "Finishing" :
                                                          "Preparing";
            const bool  samples = job.Repair && std::find(job.Components.begin(), job.Components.end(), "samples") !=
                                                    job.Components.end();
            Symbol(Left + 22, y + 36, samples ? Icon::Board : Icon::Cube, 28, color);
            const auto  title  = (samples ? "Samples · " : "Kans3D ") + job.Id;
            const auto  amount = p.Total ? Bytes(p.Bytes) + " of " + Bytes(p.Total) : std::string {};
            const float labelWidth =
                std::min(Measure(title, Style::Body, true),
                         right - x - 80 - Measure(amount, Style::Detail) - Measure(status, Style::Body));
            Text(x, y + 20, title, Style::Body, Ink, true, labelWidth);
            Text(x + labelWidth + Style::Pad, y + 20, status, Style::Body, failed || job.Done ? color : Muted);
            if (p.Total)
                Text(right - 56, y + 21, amount, Style::Detail, Muted, false, 0, true);
            if (p.Total || job.Done)
            {
                int percent = job.Done || p.Bytes >= p.Total ? 100 : std::min(99, int(ratio * 100));
                Text(right, y + 20, std::to_string(percent) + "%", Style::Body, color, true, 0, true);
            }
            Box(x, y + 48, right - x, Style::TrackHeight, Style::Track, 3);
            Box(x,
                y + 48,
                (right - x) * ratio,
                Style::TrackHeight,
                failed || job.Done ? color :
                job.Running        ? Style::Indicator :
                                     Style::Paused,
                3);
            std::string rate;
            if (!failed && p.Stage == "download" && p.BytesPerSecond && job.Running)
            {
                rate = Bytes(p.BytesPerSecond) + "/s";
                if (p.Total > p.Bytes)
                {
                    auto seconds = (p.Total - p.Bytes) / p.BytesPerSecond;
                    rate += " · " + std::to_string(seconds >= 60 ? seconds / 60 : seconds) +
                            (seconds >= 60 ? " min left" : " s left");
                }
                Text(right, y + 66, rate, Style::Detail, Muted, false, 0, true);
            }
            Text(x,
                 y + 66,
                 failed ? job.Failure : DisplayPath(fs::u8path(job.Folder)),
                 Style::Detail,
                 failed ? Danger : Muted,
                 false,
                 right - x - Measure(rate, Style::Detail) - Style::Pad);
            if (!job.Running && Current != Page::Installing &&
                Button("dismiss", right + 128, y + 32, Style::Control, "", Icon::Close, 0, Style::Control, Muted))
                Command = [this, index] { Dismiss(index); };
            if (!job.Running && Current != Page::Installing)
                Tip("Dismiss download");
            if (!job.Done && Button("action",
                                    right + 16,
                                    y + 32,
                                    108,
                                    job.Running ? "Pause" :
                                    failed      ? "Retry" :
                                                  "Resume",
                                    job.Running ? Icon::Pause :
                                    failed      ? Icon::Sync :
                                                  Icon::Play))
                Command = [this, index] {
                    if (Jobs[index].Running)
                        Pause();
                    else
                        Run(index);
                };
            ImGui::PopID();
            y += Style::DownloadHeight;
            ++index;
        }
        EndContent(y);
    }

    void Pages::SamplesPage()
    {
        Text(Left, Style::TitleY, "Samples", Style::Title, Ink, true);
        if (Samples.empty())
        {
            Empty(Style::ContentY,
                  Icon::Board,
                  "No samples installed",
                  "Add the Samples component to an engine to get started.");
            if (Button("manage", Left, Style::ContentY + 120, 176, "Manage engines", Icon::Cube, Blue))
                Navigate(Page::Engines);
        }
        const int   cols    = Columns(Span, true);
        const float w       = (Span + Style::Gutter) / cols - Style::Gutter;
        const float preview = w * 9 / 16, pitch = preview + 96 + Style::Gutter;
        int         i = 0;
        for (const auto& sample : Samples)
        {
            const float x = Left + (i % cols) * (w + Style::Gutter), y = Style::ContentY + (i / cols) * pitch;
            Box(x, y, w, preview + 96, Surface, Style::CardRadius);
            if (!Picture(sample.Folder / "Cache/Thumbnail.png", x, y, w, preview, Style::CardRadius))
            {
                Box(x, y, w, preview, Style::Placeholder, Style::CardRadius);
                Box(x, y + preview - Style::Gap, w, Style::Gap, Style::Placeholder, 0);
                Symbol(x + w / 2 - 22, y + preview / 2 - 22, Icon::Board, 44, Accent);
            }
            Box(x, y, w, preview + 96, 0, Style::CardRadius, Line);
            Text(x + Style::Inset, y + preview + 23, sample.Name, Style::Name, Ink, true, w - 164);
            Text(x + Style::Inset, y + preview + 55, "Kans3D " + sample.Engine, Style::Detail, Muted, false, w - 164);
            if (Button(sample.Folder.u8string().c_str(),
                       x + w - 136,
                       y + preview + 30,
                       120,
                       "Create copy",
                       Icon::Add,
                       Blue))
                NewProject(sample);
            ++i;
        }
        EndContent(Style::ContentY + ((i + cols - 1) / cols) * pitch);
    }

    void Pages::UpdatesPage()
    {
        Text(Left, Style::TitleY, "Updates", Style::Title, Ink, true);
        if (Button("check", Left + Span - 188, Style::Section, 188, "Check for updates", Icon::Sync, Blue))
            CheckUpdates();
        float y = Style::ContentY;
        if (!Offline.empty() || LoadingCatalog())
        {
            Empty(y,
                  Offline.empty() ? Icon::Sync : Icon::Warning,
                  Offline.empty() ? "Checking for updates…" : "Cannot load versions",
                  Offline.empty() ? "Looking for available versions of Kans3D." : Offline);
            y += Style::DownloadHeight + Style::Gutter;
        }
        else if (!Catalog.contains("versions") || Catalog.at("versions").empty())
        {
            Empty(
                y, Icon::Sync, "No releases available", "Check again later or review the release address in Settings.");
            y += Style::DownloadHeight;
        }
        else
        {
            Text(Left, y, "Available versions", Style::Group, Ink, true);
            y += Style::HeadingHeight;
        }
        if (Catalog.contains("versions"))
            for (const auto& release : Catalog.at("versions"))
            {
                auto id = release.at("id").get<std::string>();
                Box(Left, y, Span, Style::DownloadHeight, Surface, Style::CardRadius, Line);
                Symbol(Left + 22, y + 36, Icon::Cube, 28, Accent);
                Text(Left + 72, y + 22, "Kans3D " + id, Style::Group, Ink, true, Span - 260);
                Text(Left + 72, y + 58, release.at("notes").get<std::string>(), Style::Body, Muted, false, Span - 260);
                if (HasRelease(id))
                {
                    Symbol(Left + Span - 134, y + 40, Icon::Check, Style::Symbol, Style::Complete);
                    Text(Left + Span - 106, y + 42, "Installed", Style::Body, Style::Complete);
                }
                else if (Button(id.c_str(), Left + Span - 156, y + 32, 136, "Add version", Icon::Add, Blue))
                    Configure(id);
                y += Style::DownloadHeight + Style::Inset;
            }
        EndContent(y);
    }

    void Pages::SettingsPage()
    {
        Text(Left, Style::TitleY, "Settings", Style::Title, Ink, true);
        const float x = Left + 160, right = Left + Span;
        Text(Left, Style::ContentY, "Default folders", Style::Group, Ink, true);
        float y = Style::ContentY + Style::HeadingHeight;
        for (auto field : {&Draft.Engines, &Draft.Projects})
        {
            Text(Left, y + 10, field == &Draft.Engines ? "Engine folder" : "Project folder", Style::Body, Ink, true);
            *field = DisplayPath(fs::u8path(*field));
            ImGui::PushID(field);
            Input("##location", x, y, Span - 284, *field);
            if (Button("browse", right - 112, y, 112, "Browse…", Icon::Open))
                Command = [this, field] { Folder(*field); };
            ImGui::PopID();
            y += 56;
        }
        Box(Left, y + Style::Gap, Span, 1 / Scale, Line, 0);
        Text(Left, y + 36, "Updates", Style::Group, Ink, true);
        y += 76;
        Text(Left, y + 10, "Release address", Style::Body, Ink, true);
        Input("##base", x, y, Span - 160, Draft.Url);
        Text(x, y + 48, "The Hub only installs versions you choose.", Style::Detail, Muted);
#ifdef _WIN32
        Box(Left, y + 88, Span, 1 / Scale, Line, 0);
        Text(Left, y + 116, "Window", Style::Group, Ink, true);
        if (Hit("keepRunning", x, y + 108, 376, Style::Control))
        {
            KeepRunning = !KeepRunning;
            SavePreferences();
        }
        auto state = ItemState();
        auto paint = Animate(Style::Colors(Style::Kind::Button, state, KeepRunning ? Blue : Quiet));
        Box(x, y + 115, 40, 22, paint.Fill, 11, state.Focused ? Accent : KeepRunning ? 0 : Style::Outline);
        ImGui::GetWindowDrawList()->AddCircleFilled(At(x + (KeepRunning ? 29 : 11), y + 126), 7 * Scale, Style::White);
        Text(x + 52, y + 118, "Keep running when the window is closed", Style::Body, Ink, true);
        Text(x,
             y + 152,
             "Downloads continue. To quit, right-click Kans Hub in the notification area.",
             Style::Detail,
             Muted);
        y += 112;
#endif
        if (Button("save", right - 144, y + 88, 144, "Save settings", Icon::None, Blue))
            SaveSettings();
#ifdef _WIN32
        if (!HubSetup.empty())
        {
            if (Button("manageHub", Left, y + 88, 168, "Change or repair", Icon::Settings))
                Command = [this] { ManageHub(false); };
            if (Button("removeHub", Left + 180, y + 88, 196, "Uninstall Kans Hub", Icon::Minus))
                Command = [this] { ManageHub(true); };
        }
        else
            Text(Left,
                 y + 99,
                 "This Hub was not installed. You can delete its folder.",
                 Style::Body,
                 Muted,
                 false,
                 Span - 160);
#endif
        EndContent(y + 124);
    }
} // namespace Kans::Hub
