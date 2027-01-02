#include "kspch.h"
#include "RuntimeFiles.h"
#include "Kans3D/Core/Engine.h"
#include "Kans3D/Core/WorkCancellation.h"
#ifdef _WIN32
#include <Windows.h>
#include <fstream>
#include <sstream>
#include "Kans3D/Script/Interop/ScriptInterop.h"
#include "../../../vendor/json/single_include/nlohmann/json.hpp"

namespace Kans
{
    namespace
    {
        namespace fs = std::filesystem;
        using Path   = fs::path;
        using Json   = nlohmann::json;
        std::string Lower(std::string text)
        {
            for (auto& ch : text)
                if (ch >= 'A' && ch <= 'Z')
                    ch = char(ch - 'A' + 'a');
            return text;
        }
        // Ask Windows to map the x64 image without running its entry point or resolving imports.
        std::vector<std::string> Imports(const Path& file)
        {
            auto handle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            if (handle == INVALID_HANDLE_VALUE)
                throw std::runtime_error("Cannot read " + file.u8string());
            auto mapping = CreateFileMappingW(handle, nullptr, PAGE_READONLY | SEC_IMAGE_NO_EXECUTE, 0, 0, nullptr);
            CloseHandle(handle);
            if (!mapping)
                throw std::runtime_error("Invalid Windows image: " + file.u8string());
            auto view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
            CloseHandle(mapping);
            std::unique_ptr<const void, decltype(&UnmapViewOfFile)> owner(view, UnmapViewOfFile);
            auto                                                    base = static_cast<const char*>(view);
            if (!base)
                throw std::runtime_error("Cannot map " + file.u8string());
            auto header = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
                base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
            if (header->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64)
                throw std::runtime_error("Expected Windows x64: " + file.u8string());
            auto&                    directory = header->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
            std::vector<std::string> names;
            if (!directory.Size)
                return names;
            auto size = header->OptionalHeader.SizeOfImage;
            if (directory.VirtualAddress >= size || directory.Size > size - directory.VirtualAddress)
                throw std::runtime_error("Invalid imports in " + file.u8string());
            auto entries = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + directory.VirtualAddress);
            for (size_t i = 0; i < directory.Size / sizeof(*entries) && entries[i].Name; ++i)
            {
                auto offset = entries[i].Name;
                if (offset >= size || !std::memchr(base + offset, 0, size - offset))
                    throw std::runtime_error("Invalid import in " + file.u8string());
                auto name = Lower(base + offset);
                if (name.find_first_of("/\\:") != name.npos || fs::u8path(name).extension() != ".dll")
                    throw std::runtime_error("Invalid library name in " + file.u8string());
                names.push_back(name);
            }
            return names;
        }
        Path Redist()
        {
            const auto& paths = EngineInstallation();
            if (!paths.Source)
                return paths.Root;
            auto root = paths.VisualStudio / "VC/Redist/MSVC";
            Path result;
            if (fs::is_directory(root))
                for (const auto& version : fs::directory_iterator(root))
                {
                    auto x64 = version.path() / "x64";
                    if (!fs::is_directory(x64))
                        continue;
                    for (const auto& entry : fs::directory_iterator(x64))
                        if (entry.path().extension() == ".CRT" && entry.path() > result)
                            result = entry.path();
                }
            return result.empty() ? root : result;
        }

        struct Inventory
        {
            std::map<std::string, RuntimeFile> Files;
            std::vector<Path>                  Libraries;
            void                               Add(const Path&        source,
                                                   const Path&        destination,
                                                   const std::string& reason,
                                                   const Path&        notice = {},
                                                   bool               native = false)
            {
                WorkCancellation::Check();
                if (!fs::is_regular_file(source))
                    throw std::runtime_error("Missing " + reason + ": " + source.u8string());
                auto [it, added] =
                    Files.emplace(Lower(destination.generic_u8string()),
                                  RuntimeFile {source, destination, reason, notice, fs::file_size(source)});
                if (!added && !fs::equivalent(it->second.Source, source))
                    throw std::runtime_error("Two runtime files named " + destination.u8string());
                if (added && native)
                    Libraries.push_back(source);
            }
            void Managed(const PublishedScripts& scripts)
            {
                const auto& root   = scripts.Dotnet;
                const Path  notice = "Licenses/Dotnet.txt";
                Add(root / "LICENSE.txt", notice, ".NET licence");
                Add(root / "ThirdPartyNotices.txt", "Licenses/DotnetThirdParty.txt", ".NET third-party notices");
                const auto& version = scripts.Version;
                auto        host    = Path("host/fxr") / version / "hostfxr.dll";
                auto        shared  = Path("shared/Microsoft.NETCore.App") / version;
                auto        deps    = shared / "Microsoft.NETCore.App.deps.json";
                auto        file    = [&](const Path& relative, bool native = false) {
                    Add(root / relative, Path("dotnet") / relative, "private .NET runtime", notice, native);
                };
                file(host, true);
                file(deps);
                file(shared / "Microsoft.NETCore.App.runtimeconfig.json");
                auto        manifest = Json::parse(std::ifstream(root / deps));
                const auto& target =
                    manifest.at("targets").at(manifest.at("runtimeTarget").at("name").get<std::string>());
                const auto& app = target.at("Microsoft.NETCore.App.Runtime.win-x64/" + version);
                for (auto group : {"runtime", "native"})
                    for (const auto& item : app.at(group).items())
                    {
                        auto name = item.key();
                        if (name.rfind("mscord", 0) == 0 || name == "createdump.exe" ||
                            name == "Microsoft.DiaSymReader.Native.amd64.dll")
                            continue;
                        if (fs::u8path(name).filename() != fs::u8path(name))
                            throw std::runtime_error("Invalid .NET runtime file: " + name);
                        file(shared / fs::u8path(name), std::string_view(group) == "native");
                    }
                Add(root / "packs/Microsoft.NETCore.App.Host.win-x64" / version / "runtimes/win-x64/native/nethost.dll",
                    "nethost.dll",
                    ".NET host",
                    notice,
                    true);
                Add(scripts.RuntimeConfig, "ScriptCore.runtimeconfig.json", ".NET version", notice);
            }
        };
    } // namespace

    std::vector<RuntimeFile> RuntimeFiles(const fs::path&         player,
                                          const ExportPlan&       plan,
                                          const PublishedScripts& scripts,
                                          PlayerConfiguration     configuration)
    {
        if (!plan.Errors.empty())
            throw std::runtime_error(plan.Errors.front());
        if (Lower(player.filename().u8string()) != "kansplayer.exe")
            throw std::runtime_error("Select KansPlayer.exe");
        Inventory list;
        list.Add(player, player.filename(), "game player", {}, true);
        auto module = LoadLibraryExW(fs::absolute(player).c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
        if (!module)
            throw std::runtime_error("Cannot read player template " + player.u8string());
        auto data       = reinterpret_cast<const uint32_t*>(GetProcAddress(module, "KansPlayerTemplate"));
        bool compatible = data && data[0] == PlayerTemplateVersion && data[1] == Scripting::ApiVersion &&
                          data[2] == uint32_t(configuration) &&
                          (scripts.Backend != ScriptBackend::CoreCLR || data[3]) &&
                          (scripts.Backend != ScriptBackend::NativeAot || data[4]);
        const bool cooked = compatible && data[5];
        FreeLibrary(module);
        if (!compatible)
            throw std::runtime_error("Player version, configuration or scripting support does not match " +
                                     player.u8string());
        const auto folder = player.parent_path();
        // An installed template shares its directory with the authoring engine.
        // In the game the player and SDK modules must import the same image.
        const auto engine = cooked && fs::exists(folder / "KansEditorCore.dll") ? "KansCooked.dll" : "Kans3D.dll";
        list.Add(folder / engine, "Kans3D.dll", "game engine", {}, true);
        std::set<Path> pluginLibraries;
        for (const auto& file : plan.PluginFiles)
        {
            list.Add(file.Source, file.Destination, "plugin " + file.Plugin, {}, true);
            pluginLibraries.insert(file.Source);
        }
        auto vendor   = EngineInstallation().Vendor;
        auto licenses = vendor / "json/LICENSES";
        list.Add(vendor / "imgui/LICENSE.txt", "Licenses/ImGui.txt", "ImGui licence");
        list.Add(vendor / "yaml-cpp/LICENSE", "Licenses/yaml-cpp.txt", "yaml-cpp licence");
        for (const auto& license : {"assimp/LICENSE",
                                    "bc7enc_rdo/LICENSE",
                                    "entt/LICENSE",
                                    "GLFW/LICENSE.md",
                                    "glm/copying.txt",
                                    "harfbuzz/COPYING",
                                    "json/LICENSE.MIT",
                                    "meshoptimizer/LICENSE.md",
                                    "miniaudio/LICENSE",
                                    "msdfgen/LICENSE.txt",
                                    "PhysX/LICENSE.md",
                                    "VulkanMemoryAllocator/LICENSE.txt",
                                    "FidelityFX-FSR3/LICENSE.txt"})
            list.Add(vendor / license, Path("Licenses") / license, "Linked library licence");
        auto uses = [&](AssetType type) {
            return std::any_of(plan.Entries.begin(), plan.Entries.end(), [&](const ExportEntry& item) {
                return item.Kind == AssetTypeName(type);
            });
        };
        if (uses(AssetType::VideoClip))
        {
            const Path         notice = "Licenses/FFmpeg.txt";
            std::istringstream names(KANS_VIDEO_FILES);
            if (names.str().empty())
                throw std::runtime_error("This player was built without FFmpeg video support");
            for (std::string name; std::getline(names, name, '|');)
                list.Add(folder / name, name, "video playback", notice, true);
            list.Add(EngineInstallation().Video / "LICENSE.txt", notice, "FFmpeg licence");
            list.Add(licenses / "GPL-3.0-only.txt", "Licenses/GPL-3.0.txt", "FFmpeg licence terms");
        }
#if KANS_HAS_STEAM_AUDIO
        if (plan.UsesHrtf || plan.HasAudioGenerator || uses(AssetType::AudioClip) || uses(AssetType::AudioHRTF))
        {
            const Path notice = "Licenses/SteamAudio.md";
            list.Add(folder / "phonon.dll", "phonon.dll", "spatial sound", notice, true);
            list.Add(vendor / "steamaudio-bin/THIRDPARTY.md", notice, "Steam Audio notices");
        }
#endif
        if (scripts.Backend == ScriptBackend::CoreCLR)
            list.Managed(scripts);
        if (scripts.Backend == ScriptBackend::NativeAot)
        {
            list.Add(scripts.Library, "KansScripts.dll", "native game scripts", "Licenses/Dotnet.txt", true);
            list.Add(scripts.Dotnet / "LICENSE.txt", "Licenses/Dotnet.txt", ".NET licence");
            list.Add(
                scripts.Dotnet / "ThirdPartyNotices.txt", "Licenses/DotnetThirdParty.txt", ".NET third-party notices");
        }
        for (const auto& dependency : scripts.NativeDependencies)
            list.Add(dependency, dependency.filename(), "script dependency", {}, true);
        wchar_t directory[MAX_PATH];
        auto    count = GetSystemDirectoryW(directory, MAX_PATH);
        if (!count || count >= MAX_PATH)
            throw std::runtime_error("Cannot locate the Windows system directory");
        const Path                         system = directory;
        const auto                         crt    = Redist();
        static const std::set<std::string> windows {"advapi32.dll", "bcrypt.dll",     "bcryptprimitives.dll",
                                                    "cabinet.dll",  "cfgmgr32.dll",   "comctl32.dll",
                                                    "comdlg32.dll", "crypt32.dll",    "d2d1.dll",
                                                    "d3d11.dll",    "dbghelp.dll",    "dnsapi.dll",
                                                    "dwmapi.dll",   "dwrite.dll",     "dxgi.dll",
                                                    "gdi32.dll",    "imm32.dll",      "iphlpapi.dll",
                                                    "kernel32.dll", "kernelbase.dll", "msimg32.dll",
                                                    "msvcrt.dll",   "ncrypt.dll",     "ntdll.dll",
                                                    "ole32.dll",    "oleaut32.dll",   "powrprof.dll",
                                                    "tdh.dll",      "psapi.dll",      "rpcrt4.dll",
                                                    "secur32.dll",  "sspicli.dll",    "setupapi.dll",
                                                    "shell32.dll",  "shlwapi.dll",    "ucrtbase.dll",
                                                    "user32.dll",   "userenv.dll",    "usp10.dll",
                                                    "version.dll",  "winhttp.dll",    "winmm.dll",
                                                    "ws2_32.dll",   "wintrust.dll",   "wldap32.dll",
                                                    "normaliz.dll", "shcore.dll",     "wininet.dll",
                                                    "wtsapi32.dll"};
        for (size_t i = 0; i < list.Libraries.size(); ++i)
        {
            WorkCancellation::Check();
            auto library = list.Libraries[i];
            for (const auto& name : Imports(library))
            {
                if (list.Files.count(name) || name.rfind("api-ms-", 0) == 0 || name.rfind("ext-ms-", 0) == 0)
                    continue;
                if (name == "vulkan-1.dll")
                {
                    const Path notice = "Licenses/VulkanLoader.txt";
                    list.Add(system / name, name, "Vulkan graphics loader", notice, true);
                    list.Add(licenses / "Apache-2.0.txt", notice, "Vulkan loader licence");
                }
                else if (name.rfind("msvcp14", 0) == 0 || name.rfind("vcruntime14", 0) == 0 || name == "concrt140.dll")
                    list.Add(crt / name, name, "Visual C++ runtime", {}, true);
                else if (name == "vcomp140.dll")
                {
                    auto openmp = crt;
                    if (EngineInstallation().Source)
                        openmp.replace_extension(".OpenMP");
                    list.Add(openmp / name, name, "Visual C++ OpenMP runtime", {}, true);
                }
                else if (pluginLibraries.count(library) && fs::is_regular_file(system / name))
                    continue;
                else if (!windows.count(name) &&
                         std::none_of(list.Libraries.begin(), list.Libraries.end(), [&](const Path& dependency) {
                             return dependency.parent_path() == library.parent_path() &&
                                    Lower(dependency.filename().u8string()) == name;
                         }))
                    throw std::runtime_error("Missing " + name + " required by " + library.u8string());
            }
        }
        std::vector<RuntimeFile> result;
        for (auto& [name, file] : list.Files)
            result.push_back(std::move(file));
        return result;
    }
} // namespace Kans
#endif
