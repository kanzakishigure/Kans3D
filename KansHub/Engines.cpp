#include "Kans3D/Core/FileSystem/Picker.h"
#include "KansEditorCore/Launcher/EditorProcess.h"
#include "Pages.h"

namespace Kans::Hub
{
    void Pages::EnginesPage()
    {
        const float right = Left + Span;
        Text(Left, 31, "Installed versions", 24, Ink, true);
        if (Button("locate", right - 299, 26, 155, "Locate engine...", Icon::Open))
        {
            if (auto path = PickPath(fs::u8path(DefaultFolder), "Locate engine", "", Message))
                LocateEngine(*path);
        }
        if (Button("add", right - 132, 26, 132, "Add version", Icon::Add, Blue))
            Configure();
        float y     = 86;
        int   cols  = Columns(Span, true);
        float width = (Span + 20) / cols - 20;
        int   i     = 0;
        if (Versions.empty())
        {
            Text(Left, y + 15, "No engines yet. Locate an existing engine or add a version.", 17, Muted);
            y += 65;
        }
        for (const auto& version : Versions)
        {
            ImGui::PushID(&version);
            auto x = Left + (i % cols) * (width + 20), top = y + (i / cols) * 344;
            Box(x, top, width, 322, Surface, 6, Line);
            Symbol(x + 22, top + 23, Icon::Cube, 30, Accent);
            Text(x + 70, top + 30, "Kans3D " + version.Id, 19, Ink, true, width - 125);
            Text(x + 22, top + 66, DisplayPath(version.Folder), 15, Muted, false, width - 44);
            Box(x + 22, top + 101, width - 44, 1, Line);
            if (Button("options", x + width - 50, top + 21, 38, "", Icon::More, 0))
                ImGui::OpenPopup("options");
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {14 * Scale, 12 * Scale});
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {12 * Scale, 16 * Scale});
            if (ImGui::BeginPopup("options"))
            {
                ImGui::SeparatorText("ENGINE");
                if (ImGui::MenuItem("Show folder"))
                    Command = [this, folder = version.Folder] {
                        if (auto error = EditorProcess::OpenInFileManager(folder))
                            Message = *error;
                    };
                if (ImGui::MenuItem("Check files"))
                    Command = [this] { Refresh(true); };
                if (ImGui::MenuItem(version.Managed ? "Remove version..." : "Remove from list..."))
                    RemoveId = version.Id;
                ImGui::EndPopup();
            }
            ImGui::PopStyleVar(2);
            if (!version.Problem.empty())
            {
                Text(x + 22, top + 133, "Missing or damaged", 17, Danger, true);
                Text(x + 22, top + 172, version.Problem, 14, Muted, false, width - 44);
            }
            else
            {
                int row = 0;
                for (std::string name : {"engine", "symbols", "samples", "nativeaot"})
                {
                    bool present = std::find(version.Components.begin(), version.Components.end(), name) !=
                                   version.Components.end();
                    Symbol(x + 24, top + 125 + 35 * row, present ? Icon::Check : Icon::Minus, 13, Accent);
                    Text(x + 52, top + 123 + 35 * row, ComponentName(name), 15, present ? Ink : Muted);
                    for (const auto& job : Jobs)
                        if (job.Id == version.Id && !job.Done && !present &&
                            std::find(job.Components.begin(), job.Components.end(), name) != job.Components.end())
                            Text(x + width - 22,
                                 top + 123 + 35 * row,
                                 job.Running         ? "Downloading" :
                                 job.Failure.empty() ? "Paused" :
                                                       "Failed",
                                 14,
                                 Muted,
                                 false,
                                 0,
                                 true);
                    ++row;
                }
            }
            if (Button("components",
                       x + 22,
                       top + 269,
                       width - 44,
                       version.Managed ? (version.Problem.empty() ? "Manage components" : "Repair version") :
                                         "Show folder"))
                Command = [this, version] {
                    if (version.Managed)
                        Configure(version.Id, true);
                    else if (auto error = EditorProcess::OpenInFileManager(version.Folder))
                        Message = *error;
                };
            ImGui::PopID();
            ++i;
        }
        y += ((i + cols - 1) / cols) * 344 + 16;
        Text(Left, y, "Downloads", 19, Ink, true);
        Downloads(y + 38);
        if (!RemoveId.empty())
        {
            ImGui::OpenPopup("Remove version?");
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {22 * Scale, 20 * Scale});
            if (ImGui::BeginPopupModal("Remove version?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            {
                auto version = Find(RemoveId);
                ImGui::Text("Remove Kans3D %s?", RemoveId.c_str());
                ImGui::TextUnformatted(version && version->Managed ? "Installed engine files will be deleted." :
                                                                     "The files will stay on disk.");
                if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
                {
                    RemoveId.clear();
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("Remove"))
                {
                    Command = [this, id = RemoveId] { RemoveVersion(id); };
                    RemoveId.clear();
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
            ImGui::PopStyleVar();
        }
    }

    void Pages::Downloads(float y)
    {
        if (Jobs.empty())
            Text(Left, y + 16, "No downloads", 16, Muted);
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
            bool        finishing = p.Stage == "publish" || p.Stage == "commit";
            float       ratio     = job.Done || finishing ? 1.f :
                                    p.Total               ? std::clamp(float(p.Bytes) / float(p.Total), 0.f, 1.f) :
                                                            0.f;
            float       x = Left + 72, right = Left + Span - 152;
            const bool  failed = !job.Failure.empty();
            Box(Left, y, Span, 101, Surface);
            Box(Left, y + 100, Span, 1, Line);
            Symbol(Left + 23, y + 37, Icon::Cube, 25, Accent);
            std::string status  = failed                ? "Download failed" :
                                  job.Done              ? "Installed" :
                                  !job.Running          ? "Paused" :
                                  p.Stage == "download" ? "Downloading" :
                                  p.Stage == "unpack"   ? "Unpacking" :
                                  p.Stage == "verify"   ? "Checking files" :
                                  finishing             ? "Finishing" :
                                                          "Preparing";
            const bool  samples = job.Repair && std::find(job.Components.begin(), job.Components.end(), "samples") !=
                                                    job.Components.end();
            Text(x, y + 20, (samples ? "Samples · " : "Kans3D ") + job.Id, 15, Ink, true, 125);
            Text(x + 132, y + 20, status, 15, failed ? Danger : Muted);
            if (p.Total)
                Text(right - 55, y + 21, Bytes(p.Bytes) + " of " + Bytes(p.Total), 14, Muted, false, 0, true);
            if (p.Total || job.Done)
            {
                int percent = job.Done || p.Bytes >= p.Total ? 100 : std::min(99, int(ratio * 100));
                Text(right, y + 20, std::to_string(percent) + "%", 15, job.Running ? Accent : Muted, true, 0, true);
            }
            Box(x, y + 48, right - x, 6, Dark);
            Box(x, y + 48, (right - x) * ratio, 6, job.Running ? Blue : Muted);
            Text(x,
                 y + 67,
                 failed ? job.Failure : DisplayPath(fs::u8path(job.Folder)),
                 14,
                 failed ? Danger : Muted,
                 false,
                 right - x - (!failed && job.Running ? 168 : 0));
            if (p.Stage == "download" && p.BytesPerSecond && job.Running)
                Text(right,
                     y + 67,
                     Bytes(p.BytesPerSecond) + "/s · " + std::to_string((p.Total - p.Bytes) / p.BytesPerSecond) +
                         " s left",
                     14,
                     Muted,
                     false,
                     0,
                     true);
            if (!job.Running && Current != Page::Installing &&
                Button("dismiss", right + 128, y + 33, 22, "", Icon::Close, 0))
                Command = [this, index] { Dismiss(index); };
            if (!job.Done && Button("action",
                                    right + 16,
                                    y + 33,
                                    108,
                                    job.Running ? "Pause" :
                                    failed      ? "Retry" :
                                                  "Resume",
                                    job.Running ? Icon::Pause :
                                    failed      ? Icon::None :
                                                  Icon::Play))
                Command = [this, index] {
                    if (Jobs[index].Running)
                        Pause();
                    else
                        Run(index);
                };
            ImGui::PopID();
            y += 101;
            ++index;
        }
        EndContent(y);
    }

    void Pages::SamplesPage()
    {
        Text(Left, 32, "Samples", 24, Ink, true);
        if (Samples.empty())
        {
            Text(Left, 102, "Install the Samples component to start with an example project.", 17, Muted);
            if (Button("manage", Left, 156, 166, "Manage engines", Icon::None, Blue))
                Navigate(Page::Engines);
        }
        int   cols = Columns(Span, true), i = 0;
        float w = (Span + 20) / cols - 20;
        for (const auto& sample : Samples)
        {
            auto x = Left + (i % cols) * (w + 20), y = 86.f + (i / cols) * 245;
            Box(x, y, w, 225, Surface, 6, Line);
            if (!Picture(sample.Folder / "Cache/Thumbnail.png", x, y, w, 125, 6))
            {
                Box(x, y, w, 125, Selected, 6);
                Symbol(x + w / 2 - 18, y + 44, Icon::Board, 36, Accent);
            }
            Text(x + 20, y + 150, sample.Name, 18, Ink, true, w - 155);
            Text(x + 20, y + 181, "Kans3D " + sample.Engine, 14, Muted);
            if (Button(sample.Folder.u8string().c_str(), x + w - 130, y + 159, 110, "Create copy", Icon::None, Blue))
                NewProject(sample);
            ++i;
        }
        EndContent(86 + ((i + cols - 1) / cols) * 245);
    }

    void Pages::UpdatesPage()
    {
        Text(Left, 32, "Updates", 24, Ink, true);
        if (Button("check", Left + Span - 177, 26, 177, "Check for updates", Icon::Sync, Blue))
            CheckUpdates();
        Text(Left,
             85,
             LoadingCatalog() ? "Checking versions..." :
             Offline.empty()  ? "Choose which versions to install." :
                                "Cannot load versions. " + Offline,
             15,
             Offline.empty() ? Muted : Danger,
             false,
             Span);
        float y = 133;
        if (Catalog.contains("versions"))
        {
            if (Catalog.at("versions").empty())
                Text(Left, y, "No releases available.", 17, Muted);
            for (const auto& release : Catalog.at("versions"))
            {
                auto id = release.at("id").get<std::string>();
                Box(Left, y, Span, 98, Surface, 6, Line);
                Text(Left + 23, y + 21, "Kans3D " + id, 18, Ink, true, Span - 220);
                Text(Left + 23, y + 57, release.at("notes").get<std::string>(), 15, Muted, false, Span - 220);
                if (HasRelease(id))
                {
                    Symbol(Left + Span - 124, y + 41, Icon::Check, 16, Accent);
                    Text(Left + Span - 100, y + 41, "Installed", 15, Accent);
                }
                else if (Button(id.c_str(), Left + Span - 162, y + 32, 140, "Add version", Icon::None, Blue))
                    Configure(id);
                y += 114;
            }
        }
        EndContent(y);
    }

    void Pages::SettingsPage()
    {
        Text(Left, 32, "Settings", 24, Ink, true);
        auto  x = Left + 193, right = Left + Span;
        float y = 101;
        for (auto field : {&Draft.Engines, &Draft.Projects})
        {
            Text(Left, y + 9, field == &Draft.Engines ? "Engine folder" : "Project folder", 15, Ink, true);
            ImGui::PushID(field);
            *field = DisplayPath(fs::u8path(*field));
            Input("##location", x, y, Span - 316, *field);
            if (Button("browse", right - 110, y, 110, "Browse...", Icon::Open))
                Folder(*field);
            ImGui::PopID();
            y += 60;
        }
        Text(Left, y + 9, "Release address", 15, Ink, true);
        Input("##base", x, y, Span - 193, Draft.Url);
        Text(x, y + 50, "The Hub only installs versions you choose.", 15, Muted);
        if (Button("save", right - 138, y + 105, 138, "Save settings", Icon::None, Blue))
            SaveSettings();
        EndContent(y + 146);
    }
} // namespace Kans::Hub
