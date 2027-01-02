#include <cstdio>
#include "Kans3D/Core/Engine.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Window.h"
#ifdef _WIN32
#include <windows.h>

#include <shellapi.h>
#include "Instance.h"
#include "Engines/Distribution.h"
#include "Setup/Maintenance.h"
#include "Setup/Registration.h"
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
#else
int main()
#endif
{
    namespace fs = std::filesystem;
    try
    {
        using namespace Kans::Hub;
        const auto    resources = Kans::KansFileSystem::GetExecutableDirectory() / "HubResources";
        WindowOptions options;
#ifdef _WIN32
        int  count = 0;
        auto argv  = CommandLineToArgvW(GetCommandLineW(), &count);
        if (!argv)
            throw std::runtime_error("Cannot read Hub arguments.");
        Names args;
        for (int i = 1; i < count; ++i)
            args.push_back(fs::path(argv[i]).u8string());
        LocalFree(argv);
        if (args.size() >= 2 && args[0] == "/bundle")
            return Setup::Start(fs::u8path(args[1]), resources, Names(args.begin() + 2, args.end()));
        if (args == Names {"--version"})
        {
            std::puts(Kans::EngineLabel().c_str());
            return 0;
        }
        options.OneFrame = args == Names {"--one-frame"};
        auto test        = Setup::TestRoot();
        if (!test.empty())
            options.Home = test / "Home";
        if (args.size() == 1 && _wcsicmp(fs::u8path(args.front()).extension().c_str(), L".kproj") == 0)
            args.insert(args.begin(), "--project");
        if (args.size() == 2 && args[0] == "--project")
            args[1] = fs::absolute(fs::u8path(args[1])).u8string();
        std::optional<Instance> instance;
        if (!options.OneFrame)
        {
            instance.emplace(Kans::KansFileSystem::GetExecutablePath());
            if (instance->Activate(args))
                return 0;
            options.InstanceProperty = instance->Property;
        }
        if (args.size() == 2 && args[0] == "--project")
        {
            Library    client(options.Home);
            const auto file  = fs::u8path(args[1]);
            if (client.OpenSaved(file, Distribution::ProjectVersion(file)))
                return 0;
            client.Add(file);
            options.ProjectChoice = file;
        }
        if (args.size() == 2 && args[0] == "--components")
            options.ComponentsVersion = args[1];
        if (args.size() == 2 && args[0] == "/ready")
            options.ReadyVersion = args[1];
#endif
        return RunWindow(resources, {}, 0, options);
    }
    catch (const std::exception& e)
    {
#ifdef _WIN32
        MessageBoxW(nullptr, fs::u8path(e.what()).c_str(), L"Kans Hub", MB_ICONERROR);
#else
        std::fprintf(stderr, "Kans Hub: %s\n", e.what());
#endif
        return 1;
    }
}
