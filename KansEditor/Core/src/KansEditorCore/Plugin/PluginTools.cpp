#include <fstream>
#include <regex>
#include <sstream>
#include "PluginBuild.h"
#include "KansEditorCore/Launcher/EditorProcess.h"
#ifdef _WIN32
#include <windows.h>
#endif

namespace Kans::PluginBuild
{
    namespace fs = std::filesystem;
    namespace
    {
        bool File(const fs::path& path)
        {
            std::error_code ec;
            return fs::is_regular_file(path, ec);
        }

#ifdef _WIN32
        bool Compiler(const fs::path& vs)
        {
            if (vs.empty() || !File(vs / "MSBuild/Current/Bin/MSBuild.exe") ||
                !File(vs / "MSBuild/Microsoft/VC/v180/Platforms/x64/PlatformToolsets/v145/Toolset.props"))
                return false;
            std::ifstream version(vs / "VC/Auxiliary/Build/Microsoft.VCToolsVersion.default.txt");
            std::string   tools;
            version >> tools;
            return tools.rfind("14.5", 0) == 0 && File(vs / "VC/Tools/MSVC" / tools / "bin/Hostx64/x64/cl.exe") &&
                   File(vs / "VC/Tools/MSVC" / tools / "bin/Hostx64/x64/link.exe");
        }

        fs::path FindWindowsKits()
        {
            wchar_t path[32768];
            DWORD bytes = sizeof(path);
            if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows Kits\\Installed Roots",
                             L"KitsRoot10", RRF_RT_REG_SZ, nullptr, path, &bytes) != ERROR_SUCCESS)
                return {};
            return path;
        }

        bool WindowsSDK(const fs::path& root)
        {
            if (root.empty())
                return false;
            std::error_code ec;
            fs::directory_iterator it(root / "Include", ec);
            for (; !ec && it != fs::directory_iterator(); it.increment(ec))
            {
                const auto version = it->path().filename();
                if (File(it->path() / "um/Windows.h") && File(it->path() / "ucrt/stdio.h") &&
                    File(root / "Lib" / version / "um/x64/kernel32.lib") &&
                    File(root / "Lib" / version / "ucrt/x64/ucrt.lib") &&
                    File(root / "bin" / version / "x64/rc.exe") && File(root / "bin" / version / "x64/mt.exe"))
                    return true;
            }
            return false;
        }

        fs::path FindVS(const EnginePaths& engine)
        {
            if (Compiler(engine.VisualStudio))
                return engine.VisualStudio;
            auto folder = _wgetenv(L"ProgramFiles(x86)");
            if (!folder)
                return {};
            const auto where = fs::path(folder) / "Microsoft Visual Studio/Installer/vswhere.exe";
            if (!File(where))
                return {};
            auto               result = ScriptBuild::RunProcess({where.u8string(),
                                                                 "-products",
                                                                 "*",
                                                                 "-version",
                                                                 "[18.0,19.0)",
                                                                 "-requires",
                                                                 "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                                                                 "-property",
                                                                 "installationPath",
                                                                 "-utf8"},
                                                                {},
                                                                {},
                                                                nullptr);
            fs::path           found;
            std::istringstream lines(result.Output);
            for (std::string line; std::getline(lines, line);)
            {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                auto path = fs::u8path(line);
                if (Compiler(path))
                {
                    found = path;
                    if (File(path / "Common7/IDE/devenv.exe"))
                        break;
                }
            }
            return found;
        }

        fs::path FindCMake(const fs::path& vs)
        {
            std::vector<fs::path> candidates;
            if (!vs.empty())
                candidates.push_back(vs / "Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe");
            if (auto base = _wgetenv(L"ProgramFiles"))
                candidates.push_back(fs::path(base) / "CMake/bin/cmake.exe");
            if (auto path = _wgetenv(L"PATH"))
            {
                std::wistringstream paths(path);
                for (std::wstring item; std::getline(paths, item, L';');)
                    if (fs::path(item).is_absolute())
                        candidates.push_back(fs::path(item) / "cmake.exe");
            }
            for (const auto& file : candidates)
                if (File(file))
                {
                    const auto  result = ScriptBuild::RunProcess({file.u8string(), "--version"}, {}, {}, nullptr);
                    std::smatch version;
                    if (result.Success &&
                        std::regex_search(result.Output, version, std::regex(R"(cmake version (\d+)\.(\d+))")) &&
                        (std::stoi(version[1]) > 4 || (version[1] == "4" && std::stoi(version[2]) >= 2)))
                        return file;
                }
            return {};
        }
#endif
    } // namespace

    Tools Detect(const EnginePaths& engine)
    {
        Tools tools;
        tools.Editor = engine.Root / "KansEditor.exe";
        tools.Source = engine.Source;
        tools.SDK    = engine.Root / "SDK";
        if (engine.Source && !File(tools.SDK / "include/KansBuild.h"))
            tools.SDK = engine.Root.parent_path().parent_path() / "SDK";
#ifdef _WIN32
        tools.VisualStudio = FindVS(engine);
        tools.CMake        = FindCMake(tools.VisualStudio);
        tools.WindowsKits  = FindWindowsKits();
#endif
        return tools;
    }

    fs::path Tools::IDE() const
    {
        const auto file = VisualStudio / "Common7/IDE/devenv.exe";
        return !VisualStudio.empty() && File(file) ? file : fs::path {};
    }

    std::vector<std::string> Tools::HubCommand(ReadLocation read) const
    {
        auto hub = EditorProcess::HubExecutable(Editor.parent_path());
#ifdef _WIN32
        if (hub.empty())
        {
            if (!read)
                read = [](const wchar_t* key, const wchar_t* value) {
                    wchar_t path[32768];
                    DWORD bytes = sizeof(path);
                    if (RegGetValueW(HKEY_CURRENT_USER, key, value, RRF_RT_REG_SZ, nullptr, path, &bytes) == ERROR_SUCCESS)
                        return fs::path(path);
                    return fs::path {};
                };
            const auto folder = read(L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\KansHub",
                                     L"InstallLocation");
            if (folder.is_absolute())
                hub = EditorProcess::HubExecutable(folder);
        }
#endif
        if (hub.empty())
            return {};
        return {hub.u8string(), "--components", EngineVersion};
    }

    fs::path Tools::Installer() const
    {
#ifdef _WIN32
        if (auto folder = _wgetenv(L"ProgramFiles(x86)"))
        {
            const auto installer = fs::path(folder) / "Microsoft Visual Studio/Installer/vs_installer.exe";
            if (File(installer))
                return installer;
        }
#endif
        return {};
    }

    Missing Tools::Check() const
    {
#ifdef _WIN32
        std::ifstream header(SDK / "include/KansBuild.h");
        std::string   stamp;
        std::getline(header, stamp);
        if (SDK.empty() || stamp.find(std::string("\"") + EngineBuildId() + "\"") == stamp.npos ||
            !File(SDK / "lib/cmake/Kans3D/Kans3DConfig.cmake") || !File(SDK / "lib/Kans3D.lib") ||
            !File(SDK / "lib/KansEditorCore.lib") || !File(SDK / "include/Kans3D/Plugin/PluginModule.h"))
            return Missing::SDK;
        if (!Compiler(VisualStudio))
            return Missing::Compiler;
        if (!WindowsSDK(WindowsKits))
            return Missing::WindowsSDK;
        if (!File(CMake))
            return Missing::CMake;
        return Missing::None;
#else
        return Missing::Platform;
#endif
    }

    std::string Tools::Problem() const
    {
        switch (Check())
        {
            case Missing::SDK:
                if (Source)
                    return "Install this build's SDK with cmake --install \"" +
                           Editor.parent_path().parent_path().parent_path().u8string() +
                           "\" --component SDK --config " +
#if defined(KS_DEBUG)
                           "Debug"
#elif defined(KS_DIST)
                           "Dist"
#else
                           "Release"
#endif
                           " --prefix \"" +
                           SDK.parent_path().u8string() + "\".";
                return "Install the C++ plugin SDK for Kans3D " + std::string(EngineVersion) + " in Kans Hub.";
            case Missing::Compiler:
                return "Install the Visual Studio 2026 C++ x64 tools (v145) with Visual Studio Installer.";
            case Missing::WindowsSDK:
                return "Install the Windows SDK for x64 with Visual Studio Installer.";
            case Missing::CMake:
                return "Install CMake 4.2 or later with the Visual Studio C++ CMake tools.";
            case Missing::Platform:
                return "Building C++ plugins in the editor is available on Windows only.";
            default:
                return {};
        }
    }
} // namespace Kans::PluginBuild
