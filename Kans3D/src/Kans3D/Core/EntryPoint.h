#pragma once
#include "Kans3D/Core/Application.h"
#include "Kans3D/Core/Base/Base.h"
#include "Kans3D/Core/Debug/FatalError.h"
#include "Kans3D/Core/Debug/Profiler.h"
#include "Kans3D/RHI/Backend.h"
#include "Kans3D/Scene/Runtime/ScenePlaySession.h"

extern Kans::Application* Kans::createApplication(int argc, char** argv);

namespace Kans
{
    int Main(int argc, char** argv)
    {
        KANS_PROFILE_THREAD("Main");
        Log::Init();
        Log::StartFileLogging();
        FatalError::Install();
        RenderHardware::SetStartupArguments(argc, argv);

        int        exitCode  = 0;
        const auto lifecycle = [&] {
            Application* app;
            {
                KANS_PROFILE_SCOPE("Startup");
                app = Kans::createApplication(argc, argv);
            }
            app->run();
            exitCode = app->ExitCode();
            {
                KANS_PROFILE_SCOPE("Shutdown");
                delete app;
            }
        };
        // No catch here: an exception nothing handles reaches std::terminate (FatalError's handler)
        // before the stack unwinds, so the report and the minidump show the throw site, and a
        // debugger still stops there.
#ifdef KANS_ENTRY_HOOK
        if (const auto result = KANS_ENTRY_HOOK(argc, argv))
            exitCode = *result;
        else
#endif
            lifecycle();

        ScenePlaySession::ShutdownReader();
        FatalError::Shutdown();
        Log::ShutDown();
        return exitCode;
    }
} // namespace Kans

#ifdef PLATFORM_WINDOWS

#if defined(KS_DIST) || defined(KANS_WINDOW_ENTRY)
#include "Kans3D/Platform/Windows/ConsoleOutput.h"
INT APIENTRY WinMain(HINSTANCE hINSTANCE, HINSTANCE hPrevINSTANCE, PSTR lpCmdLine, INT nCmdshow)
{
    Kans::AttachParentOutput();
    return Kans::Main(__argc, __argv);
}
#else
int main(int argc, char** argv) { return Kans::Main(argc, argv); }
#endif
#endif
#ifdef PLATFORM_LINUX

int main(int argc, char** argv) { return Kans::Main(argc, argv); }

#endif
