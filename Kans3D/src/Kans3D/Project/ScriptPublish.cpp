#include "kspch.h"
#include "ScriptPublish.h"
#include "Kans3D/Core/Engine.h"
#ifdef _WIN32
#include <Windows.h>
#include <fstream>
#include <regex>
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "../../../vendor/json/single_include/nlohmann/json.hpp"

namespace Kans
{
    namespace fs = std::filesystem;
    namespace
    {
        using Json = nlohmann::json;
        fs::path RequireFile(const fs::path& path)
        {
            if (!fs::is_regular_file(path))
                throw std::runtime_error("Missing script file: " + path.u8string());
            return path;
        }
        void WriteJson(const fs::path& file, const Json& value)
        {
            std::ofstream out(file);
            out << value.dump(2);
            out.close();
            if (!out)
                throw std::runtime_error("Cannot write " + file.u8string());
        }
        std::string Latest(const fs::path& root, const fs::path& marker)
        {
            std::string      result;
            const std::regex version(R"(10\.0\.([0-9]+))");
            if (fs::is_directory(root))
                for (const auto& entry : fs::directory_iterator(root))
                {
                    auto name = entry.path().filename().u8string();
                    if (std::regex_match(name, version) && fs::is_regular_file(entry.path() / marker) &&
                        (name.size() > result.size() || (name.size() == result.size() && name > result)))
                        result = name;
                }
            if (result.empty())
                throw std::runtime_error("Missing .NET 10 " + marker.u8string() + " under " + root.u8string());
            return result;
        }
    } // namespace

    std::string ScriptRuntimeVersion(const fs::path& sdk)
    {
        std::ifstream    input(RequireFile(sdk / "Microsoft.NETCoreSdk.BundledVersions.props"));
        std::string      line;
        const std::regex patch(R"xml(LatestRuntimeFrameworkVersion="(10\.0\.[0-9]+)")xml");
        std::smatch      match;
        while (std::getline(input, line))
            if (std::regex_search(line, match, patch))
                return match[1];
        throw std::runtime_error("Missing .NET 10 runtime version in " + sdk.u8string());
    }

    std::string NativeScriptIssue(const fs::path& projectRoot)
    {
        try
        {
            auto args =
                ScriptBuild::Arguments(projectRoot / "Scripts/GameScripts.csproj", ScriptBuild::Config::Release);
            if (args.empty())
                return EngineInstallation().Source ? "Install the .NET 10 SDK from dotnet.microsoft.com/download." :
                                                     "Restore the bundled .NET SDK in the engine's dotnet folder.";
            auto dotnet  = fs::u8path(args.front()).parent_path();
            auto version = ScriptRuntimeVersion(dotnet / "sdk" / Latest(dotnet / "sdk", "MSBuild.dll"));
            auto env     = [](const wchar_t* key) -> fs::path {
                if (auto value = _wgetenv(key))
                    return value;
                return {};
            };
            auto       packages = dotnet / "nativeaot";
            const bool bundled  = fs::is_directory(packages);
            if (!bundled)
                packages = env(L"NUGET_PACKAGES");
            if (packages.empty())
                packages = env(L"USERPROFILE") / ".nuget/packages";
            if (bundled)
            {
                for (const auto* pack : {"microsoft.netcore.app.runtime.nativeaot.win-x64",
                                         "microsoft.windowsdesktop.app.runtime.win-x64",
                                         "microsoft.aspnetcore.app.runtime.win-x64"})
                    if (!fs::is_regular_file(packages / pack / version / "data/RuntimeList.xml"))
                        return "Repair the NativeAOT export component in Kans Hub.";
            }
            if (!fs::is_regular_file(packages / "microsoft.dotnet.ilcompiler" / version /
                                     "build/Microsoft.NETCore.Native.targets") ||
                !fs::is_regular_file(packages / "runtime.win-x64.microsoft.dotnet.ilcompiler" / version /
                                     "tools/ilc.exe") ||
                !fs::is_regular_file(packages / "microsoft.netcore.app.runtime.win-x64" / version /
                                     "data/RuntimeList.xml") ||
                (bundled && !fs::is_regular_file(packages / "microsoft.net.illink.tasks" / version /
                                                 "build/Microsoft.NET.ILLink.targets")))
                return bundled ?
                           "Repair the NativeAOT export component in Kans Hub." :
                           "Restore the NativeAOT compiler and win-x64 runtime packs " + version + " from NuGet.org.";
            auto vs = env(L"VSINSTALLDIR");
            if (vs.empty())
                vs = EngineInstallation().VisualStudio;
            auto tools    = vs / "VC/Tools/MSVC";
            bool compiler = false;
            if (!vs.empty() && fs::is_directory(tools))
                for (const auto& entry : fs::directory_iterator(tools))
                {
                    auto bin = entry.path() / "bin/Hostx64/x64";
                    compiler |= fs::is_regular_file(bin / "cl.exe") && fs::is_regular_file(bin / "link.exe");
                }
            if (!compiler)
                return "Install Desktop development with C++ in Visual Studio Installer and start the editor from the "
                       "x64 Developer Command Prompt.";
            auto kits = env(L"WindowsSdkDir");
            if (kits.empty())
            {
                wchar_t path[32768];
                DWORD   size = sizeof(path);
                if (RegGetValueW(HKEY_LOCAL_MACHINE,
                                 LR"(SOFTWARE\Microsoft\Windows Kits\Installed Roots)",
                                 L"KitsRoot10",
                                 RRF_RT_REG_SZ,
                                 nullptr,
                                 path,
                                 &size) == ERROR_SUCCESS)
                    kits = path;
            }
            if (fs::is_directory(kits / "Lib"))
                for (const auto& entry : fs::directory_iterator(kits / "Lib"))
                    if (fs::is_regular_file(entry.path() / "um/x64/kernel32.lib") &&
                        fs::is_regular_file(entry.path() / "ucrt/x64/ucrt.lib"))
                        return {};
            return "Install the x64 Windows SDK from Visual Studio Installer.";
        }
        catch (const std::exception& error)
        {
            return error.what();
        }
    }

    PublishedScripts PublishScripts(const fs::path&            projectRoot,
                                    const fs::path&            scratch,
                                    ScriptBackend              backend,
                                    ScriptBuild::LineCallback  progress,
                                    ScriptBuild::Cancellation* cancel)
    {
        PublishedScripts result;
        auto             project = projectRoot / "Scripts/GameScripts.csproj";
        if (!fs::exists(project))
            return result;
        if (backend == ScriptBackend::NativeAot)
        {
            auto issue = NativeScriptIssue(projectRoot);
            if (!issue.empty())
                throw std::runtime_error(issue);
        }
        else if (backend != ScriptBackend::CoreCLR)
            throw std::runtime_error("Select an available script backend");
        auto core                   = KansFileSystem::GetExecutableDirectory() / "Resources/Scripts/Game";
        result.Images["ScriptCore"] = RequireFile(core / "ScriptCore.dll");
        RequireFile(core / "KansScriptCore.Generators.dll");
        auto args = ScriptBuild::Arguments(project, ScriptBuild::Config::Release, core);
        if (args.empty())
            throw std::runtime_error(EngineInstallation().Source ?
                                         "Install the .NET 10 SDK to build GameScripts.csproj" :
                                         "Restore the bundled .NET SDK in the engine's dotnet folder.");
        result.Dotnet  = fs::u8path(args.front()).parent_path();
        auto sdk       = Latest(result.Dotnet / "sdk", "MSBuild.dll");
        result.Version = ScriptRuntimeVersion(result.Dotnet / "sdk" / sdk);
        auto work      = fs::weakly_canonical(scratch);
        auto relative  = work.lexically_relative(fs::canonical(projectRoot));
        if ((!relative.empty() && *relative.begin() != "..") || !fs::create_directories(work))
            throw std::runtime_error("Use a new script build folder outside the project: " + work.u8string());
        WriteJson(work / "global.json", {{"sdk", {{"version", sdk}, {"rollForward", "disable"}}}});
        ScriptBuild::Publication publication {work};
        auto build = ScriptBuild::Build(project, ScriptBuild::Config::Release, core, progress, cancel, &publication);
        if (!build.Success)
            throw std::runtime_error("Cannot publish GameScripts.csproj: " + build.Output);
        auto        output    = work / "publish";
        auto        deps      = Json::parse(std::ifstream(RequireFile(output / "GameScripts.deps.json")));
        const auto& libraries = deps.at("targets").at(deps.at("runtimeTarget").at("name").get<std::string>());
        for (const auto& library : libraries)
            for (auto group : {"runtime", "native"})
                if (library.contains(group))
                    for (const auto& item : library.at(group).items())
                    {
                        auto name = fs::u8path(item.key()).filename();
                        if (name == "ScriptCore.dll" || name == "_._")
                            continue;
                        auto path = RequireFile(output / name);
                        if (std::string_view(group) == "native")
                            result.NativeDependencies.push_back(path);
                        else
                            result.Images[name.stem().u8string()] = path;
                    }
        if (!result.Images.count("GameScripts"))
            throw std::runtime_error("Missing GameScripts.dll in " + output.u8string());
        result.Backend = backend;
        if (backend == ScriptBackend::NativeAot)
        {
            // Only pass managed images to ILC. RID-specific helpers ship beside the library.
            fs::create_directory(work / "images");
            for (const auto& [name, path] : result.Images)
                fs::copy_file(path, work / "images" / path.filename());
            publication.Directory = work / "native";
            fs::create_directory(publication.Directory);
            publication.NativeProject = RequireFile(core / "Aot/KansScriptAot.csproj");
            auto native =
                ScriptBuild::Build(project, ScriptBuild::Config::Release, core, progress, cancel, &publication);
            if (!native.Success || std::regex_search(native.Output, std::regex("warning IL[23][0-9]{3}")))
                throw std::runtime_error("Native script build failed: " + native.Output);
            result.Library = RequireFile(publication.Directory / "publish/KansScripts.dll");
            auto module    = LoadLibraryExW(result.Library.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
            if (!module)
                throw std::runtime_error("Cannot read x64 native library " + result.Library.u8string());
            auto initialize = GetProcAddress(module, "kans_scripts_initialize");
            FreeLibrary(module);
            if (!initialize)
                throw std::runtime_error("Missing kans_scripts_initialize in " + result.Library.u8string());
            result.Report = "KansScripts.dll is not encrypted.";
            return result;
        }
        auto config = Json::parse(std::ifstream(RequireFile(core / "ScriptCore.runtimeconfig.json")));
        config["runtimeOptions"]["rollForward"]          = "Disable";
        config["runtimeOptions"]["framework"]["version"] = result.Version;
        result.RuntimeConfig                             = work / "ScriptCore.runtimeconfig.json";
        WriteJson(result.RuntimeConfig, config);
        return result;
    }
} // namespace Kans
#endif
