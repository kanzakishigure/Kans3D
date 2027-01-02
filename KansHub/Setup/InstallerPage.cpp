#include <GLFW/glfw3.h>
#include "App/Pages.h"
#include "Maintenance.h"
#include "Registration.h"
namespace Kans::Hub
{
    void Pages::BeginInstaller(Setup::Maintenance& job)
    {
        Installer  = &job;
        Package    = &job.Bundle;
        FirstStart = true;
        Current    = Page::Setup;
        FolderPath = DisplayPath(job.Folder);
        Repair     = job.Existing || !job.Mode.empty();
        Id         = job.Engine.empty() ? job.Bundle.Version : job.Engine;
        if (job.Mode == "/uninstall")
            return;
        if (job.Online)
        {
            Versions = Client.Installed();
            Configure(Id, true);
        }
        else
        {
            auto release        = job.Bundle.Release;
            release["id"]       = Id;
            Catalog["versions"] = Json::array({release});
            Components          = std::set<std::string>(job.Components.begin(), job.Components.end());
            Components.insert("engine");
            Validate();
        }
        if (job.ManageHub)
            job.Foreign = Setup::OtherAssociation();
    }

    void Pages::StartInstaller()
    {
        auto& job  = *Installer;
        job.Folder = fs::u8path(FolderPath);
        job.Components.assign(Components.begin(), Components.end());
        job.Cancel = false;
        job.Status = {};
        job.Work   = std::async(std::launch::async, [&job] {
            job.Run([&](const Progress& progress) {
                std::lock_guard<std::mutex> guard(job.Guard);
                if (job.Cancel)
                    return Action::Cancel;
                job.Status = progress;
                return Action::Continue;
            });
        });
        Current    = Page::Installing;
        Redraw     = true;
    }

    void Pages::PollInstaller()
    {
        auto& job = *Installer;
        if (!job.Work.valid())
            return;
        if (job.Work.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            try
            {
                job.Work.get();
                job.Result = 0;
                glfwSetWindowShouldClose(Window, 1);
            }
            catch (const std::exception& error)
            {
                Current      = Page::Setup;
                auto failure = dynamic_cast<const Error*>(&error);
                job.Result   = int(failure ? failure->Reason : Code::Io);
                job.WriteLog(error.what());
                if (job.Result == int(Code::Cancelled))
                    glfwSetWindowShouldClose(Window, 1);
                else if (job.Result == int(Code::Paused) && job.ManageHub)
                    job.ConfirmPause = true;
                else
                    Notify(error.what());
            }
            Redraw = true;
        }
    }

    bool Pages::InstallerStatus()
    {
        auto&      job      = *Installer;
        const bool removing = job.Mode == "/uninstall";
        const auto title    = job.Engine.empty() ? std::string("Kans Hub") : "Kans3D " + Id;
        if (job.Work.valid())
        {
            Progress progress;
            bool     canCancel;
            {
                std::lock_guard<std::mutex> guard(job.Guard);
                progress  = job.Status;
                canCancel = job.CanCancel();
            }
            Text(Left, Style::TitleY, (removing ? "Removing " : "Installing ") + title, Style::Title, Ink, true);
            auto label = progress.Stage == "commit" ? "Updating Installed apps and removing old files" :
                         progress.Stage == "join"   ? "Joining package parts" :
                         progress.Stage == "unpack" ? "Unpacking files" :
                         progress.Stage == "verify" ? "Checking files" :
                         removing                   ? "Removing installed files" :
                                                      "Preparing files";
            Text(Left, 124, label, Style::Name, Ink, true);
            if (progress.Total)
                Text(Left + Span,
                     124,
                     Bytes(progress.Bytes) + " of " + Bytes(progress.Total),
                     Style::Body,
                     Muted,
                     false,
                     0,
                     true);
            Box(Left, 165, Span, 6, Surface, 3);
            if (progress.Total && progress.Bytes)
                Box(Left, 165, Span * float(progress.Bytes) / float(progress.Total), 6, Accent, 3);
            Text(Left, 194, fs::u8path(progress.File).filename().u8string(), Style::Body, Muted, false, Span);
            if (!removing && Button("stop",
                                    Left + Span - 120,
                                    246,
                                    120,
                                    job.Cancel ? "Cancelling" : "Cancel",
                                    Icon::None,
                                    Quiet,
                                    Style::Control,
                                    Ink,
                                    Icon::None,
                                    canCancel ? 1.f : .45f,
                                    canCancel))
            {
                std::lock_guard<std::mutex> guard(job.Guard);
                if (job.CanCancel())
                    job.Cancel = true;
            }
            return true;
        }
        if (job.ConfirmPause)
        {
            if (auto answer = Confirm("Pause the download?",
                                      "Kans Hub is downloading an engine. You can resume it later.",
                                      "Pause the download and quit Kans Hub to continue.",
                                      "Continue"))
            {
                job.ConfirmPause = false;
                if (*answer)
                {
                    job.AllowPause = true;
                    StartInstaller();
                    return true;
                }
            }
        }
        if (removing)
        {
            Text(Left, Style::TitleY, "Remove " + title + "?", Style::Title, Ink, true);
            Text(Left, 112, "Only installed files will be removed.", Style::Name, Ink);
            Text(Left, 152, "Your projects, settings, recent list and personal files will stay.", Style::Body, Muted);
            Text(Left, 190, FolderPath, Style::Body, Muted, false, Span);
            if (Button("closeSetup", Left + Span - 260, 260, 120, "Cancel"))
                glfwSetWindowShouldClose(Window, 1);
            if (Button("removeSetup", Left + Span - 128, 260, 128, "Uninstall", Icon::Minus, Style::Remove))
                StartInstaller();
            return true;
        }
        if (job.Confirming)
        {
            if (auto answer = Confirm("Install an older Hub?",
                                      "Your projects, engines and settings will stay.",
                                      "Replace " + job.Previous + " with " + job.Bundle.Version,
                                      "Replace",
                                      true))
            {
                job.Confirming = false;
                if (*answer)
                {
                    job.AllowOlder = true;
                    StartInstaller();
                }
            }
        }
        return false;
    }
    void Pages::ManageHub(bool remove)
    {
        const auto& program = remove && fs::is_regular_file(HubUninstall) ? HubUninstall : HubSetup;
        if (!fs::is_regular_file(program))
        {
            Notify("Setup is missing. Run the original Kans Hub setup again.");
            return;
        }
        Setup::Launch(program, remove ? L"/uninstall" : L"/change");
        if (!Transferring())
            glfwSetWindowShouldClose(Window, 1);
    }
} // namespace Kans::Hub
