#include "PluginBinary.h"
#include "Kans3D/RHI/PipelineDiagnostics.h"
#include <algorithm>
#include <cstring>
#include <fstream>
#include <set>
#include <stdexcept>
#include "Kans3D/Core/Engine.h"
#include "PluginStamp.h"
#ifdef _WIN32
#include <Windows.h>
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Project/ExportPlan.h"
#else
#include <dlfcn.h>
#include <elf.h>
#endif

namespace Kans
{
    namespace fs = std::filesystem;
    namespace
    {
        // Use file offsets throughout. Neither the loader nor any plugin constructor
        // participates in checking the exported data.
        class Image
        {
        public:
            explicit Image(const fs::path& file)
            {
                std::ifstream stream(file, std::ios::binary | std::ios::ate);
                if (!stream)
                    throw std::runtime_error("cannot read " + file.filename().u8string());
                const auto length = stream.tellg();
                if (length < 0)
                    throw std::runtime_error("cannot read the size of " + file.filename().u8string());
                Bytes.resize(static_cast<size_t>(length));
                stream.seekg(0);
                if (!stream.read(Bytes.data(), Bytes.size()))
                    throw std::runtime_error("cannot read " + file.filename().u8string());
            }

            template<class T>
            T Read(size_t offset) const
            {
                if (offset > Bytes.size() || Bytes.size() - offset < sizeof(T))
                    throw std::runtime_error("has an invalid binary");
                T result;
                std::memcpy(&result, Bytes.data() + offset, sizeof(result));
                return result;
            }

            std::string String(size_t offset) const
            {
                if (offset < Bytes.size())
                {
                    const auto* start = Bytes.data() + offset;
                    if (const auto* end = static_cast<const char*>(std::memchr(start, 0, Bytes.size() - offset)))
                        return {start, end};
                }
                throw std::runtime_error("has an invalid binary");
            }

#ifdef _WIN32
            IMAGE_NT_HEADERS64 Headers() const
            {
                const auto dos     = Read<IMAGE_DOS_HEADER>(0);
                const auto headers = Read<IMAGE_NT_HEADERS64>(dos.e_lfanew);
                if (dos.e_magic != IMAGE_DOS_SIGNATURE || headers.Signature != IMAGE_NT_SIGNATURE ||
                    headers.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
                    !(headers.FileHeader.Characteristics & IMAGE_FILE_DLL))
                    throw std::runtime_error("is not a 64-bit DLL");
                return headers;
            }

            size_t Offset(DWORD rva) const
            {
                const auto   headers = Headers();
                const size_t table = Read<IMAGE_DOS_HEADER>(0).e_lfanew + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) +
                                     headers.FileHeader.SizeOfOptionalHeader;
                for (size_t i = 0; i < headers.FileHeader.NumberOfSections; ++i)
                {
                    const auto section = Read<IMAGE_SECTION_HEADER>(table + i * sizeof(IMAGE_SECTION_HEADER));
                    if (rva >= section.VirtualAddress && rva - section.VirtualAddress < section.SizeOfRawData)
                        return size_t(section.PointerToRawData) + (rva - section.VirtualAddress);
                }
                throw std::runtime_error("has an invalid binary");
            }

            std::string Stamp() const
            {
                const auto directory = Headers().OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
                if (!directory.VirtualAddress)
                    return {};
                const auto exports = Read<IMAGE_EXPORT_DIRECTORY>(Offset(directory.VirtualAddress));
                if (!exports.NumberOfNames)
                    return {};
                const auto names = Offset(exports.AddressOfNames);
                for (size_t i = 0; i < exports.NumberOfNames; ++i)
                    if (String(Offset(Read<DWORD>(names + i * sizeof(DWORD)))) == "KansPluginStamp")
                    {
                        const auto ordinal = Read<WORD>(Offset(exports.AddressOfNameOrdinals) + i * sizeof(WORD));
                        if (ordinal < exports.NumberOfFunctions)
                            return String(
                                Offset(Read<DWORD>(Offset(exports.AddressOfFunctions) + ordinal * sizeof(DWORD))));
                    }
                return {};
            }

            std::string Digest() const { return ComputeContentDigest(Bytes.data(), Bytes.size()); }

            template<class Visit>
            void Imports(Visit visit) const
            {
                const auto imports = Headers().OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
                if (!imports.VirtualAddress)
                    return;
                const auto table = Offset(imports.VirtualAddress);
                for (size_t offset = table;; offset += sizeof(IMAGE_IMPORT_DESCRIPTOR))
                {
                    const auto descriptor = Read<IMAGE_IMPORT_DESCRIPTOR>(offset);
                    if (!descriptor.Name)
                        break;
                    visit(String(Offset(descriptor.Name)));
                }
            }

            void CheckImports(const fs::path& directory, std::set<fs::path>& visited, PluginReport* report) const
            {
                Imports([&](const std::string& name) {
                    const auto loaded = GetModuleHandleA(name.c_str());
                    if ((loaded && (!report || report->Type != PluginType::Runtime)) ||
                        name.rfind("api-ms-", 0) == 0 || name.rfind("ext-ms-", 0) == 0)
                        return;
                    const auto sibling = directory / fs::u8path(name);
                    if (fs::is_regular_file(sibling))
                    {
                        if (visited.insert(sibling).second)
                        {
                            // Windows may reuse an editor plugin's helper. Compare the runtime
                            // sibling at export with the image selected at startup.
                            auto source = sibling;
                            if (loaded)
                            {
                                std::wstring path(32768, L'\0');
                                const auto   length = GetModuleFileNameW(loaded, path.data(), DWORD(path.size()));
                                if (!length || length >= path.size())
                                    throw std::runtime_error("cannot locate the loaded DLL " + name);
                                path.resize(length);
                                source = path;
                            }
                            Image image(source);
                            if (report)
                                report->Binaries.emplace(sibling, image.Digest());
                            image.CheckImports(directory, visited, report);
                        }
                        return;
                    }
                    if (loaded)
                        return;
                    wchar_t system[MAX_PATH];
                    if (GetSystemDirectoryW(system, MAX_PATH) && fs::is_regular_file(fs::path(system) / name))
                        return;
                    if (!fs::is_regular_file(EngineInstallation().Root / name))
                        throw std::runtime_error("needs the missing DLL " + name);
                });
            }
#else
            std::string Stamp() const
            {
                const auto header = Read<Elf64_Ehdr>(0);
                if (std::memcmp(header.e_ident, ELFMAG, SELFMAG) || header.e_type != ET_DYN ||
                    header.e_ident[EI_CLASS] != ELFCLASS64 || header.e_shentsize != sizeof(Elf64_Shdr))
                    throw std::runtime_error("is not a 64-bit shared library");
                auto section = [&](size_t index) {
                    if (index >= header.e_shnum || header.e_shoff > Bytes.size())
                        throw std::runtime_error("has an invalid section table");
                    return Read<Elf64_Shdr>(header.e_shoff + index * sizeof(Elf64_Shdr));
                };
                for (size_t i = 0; i < header.e_shnum; ++i)
                {
                    const auto symbols = section(i);
                    if (symbols.sh_type != SHT_DYNSYM)
                        continue;
                    const auto names = section(symbols.sh_link);
                    if (symbols.sh_offset > Bytes.size() || names.sh_offset > Bytes.size())
                        throw std::runtime_error("has an invalid symbol table");
                    for (size_t j = 0; j < symbols.sh_size / sizeof(Elf64_Sym); ++j)
                    {
                        const auto symbol = Read<Elf64_Sym>(symbols.sh_offset + j * sizeof(Elf64_Sym));
                        if (ELF64_ST_TYPE(symbol.st_info) == STT_OBJECT && symbol.st_shndx &&
                            String(names.sh_offset + symbol.st_name) == "KansPluginStamp")
                        {
                            const auto data = section(symbol.st_shndx);
                            if (data.sh_offset <= Bytes.size() && symbol.st_value - data.sh_addr < Bytes.size())
                                return String(data.sh_offset + (symbol.st_value - data.sh_addr));
                        }
                    }
                }
                return {};
            }
#endif
        private:
            std::vector<char> Bytes;
        };

        void CheckStamp(const std::string& stamp, const std::string& module)
        {
            std::vector<std::string> fields;
            size_t                   start = 0;
            for (size_t i = 0; i <= stamp.size(); ++i)
                if (i == stamp.size() || stamp[i] == '|')
                {
                    fields.emplace_back(stamp.substr(start, i - start));
                    start = i + 1;
                }
            if (fields.size() != 7 || fields[0] != "Kans")
                throw std::runtime_error("has no valid plugin stamp");
            if (fields[1] != EngineVersion)
                throw std::runtime_error("requires a different engine version");
            if (fields[2] != EngineBuildId())
                throw std::runtime_error("requires a different engine build");
            if (fields[3] != KANS_PLUGIN_TOOLSET)
                throw std::runtime_error("requires a different compiler toolset (expected " KANS_PLUGIN_TOOLSET ")");
            if (fields[4] != KANS_PLUGIN_CONFIG)
                throw std::runtime_error("requires a different configuration (expected " KANS_PLUGIN_CONFIG ")");
            if (fields[5] != KANS_PLUGIN_INTERFACE)
                throw std::runtime_error("requires a different plugin interface");
            if (fields[6] != module)
                throw std::runtime_error("contains a different module");
        }
    } // namespace

    fs::path PluginBinaryPath(const fs::path& directory, const std::string& module)
    {
#ifdef _WIN32
        return directory / "Binaries/Win64" / (module + ".dll");
#else
        return directory / "Binaries/Linux" / (module + ".so");
#endif
    }

#ifdef _WIN32
    static PlayerPluginLibraries* playerLibraries = nullptr;
    PlayerPluginLibraries::PlayerPluginLibraries() { playerLibraries = this; }
    PlayerPluginLibraries::~PlayerPluginLibraries() { playerLibraries = nullptr; }

    void PlayerPluginLibraries::Add(const std::shared_ptr<void>& library, const std::string& plugin)
    {
        if (!playerLibraries)
            return;
        const auto* base = static_cast<const char*>(library.get());
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        playerLibraries->Modules.push_back({library, plugin, nt->OptionalHeader.SizeOfImage});
    }
#endif

    const std::string* PipelinePlugin(const void* caller)
    {
#ifdef _WIN32
        if (playerLibraries)
            for (const auto& module : playerLibraries->Modules)
                if (uintptr_t(caller) - uintptr_t(module.Library.get()) < module.Bytes)
                    return &module.Plugin;
#else
        (void)caller;
#endif
        return nullptr;
    }

#ifdef _WIN32
    std::vector<PluginFile> RuntimePluginFiles(const DiscoveredPlugin& plugin,
                                               const std::vector<PluginFile>& earlier,
                                               const PluginReport* loaded)
    {
        std::vector<PluginFile> files;
        if (!plugin.Enabled || plugin.Manifest.Type != PluginType::Runtime || plugin.Manifest.Modules.empty())
            return files;

        const auto            compiled    = CompiledRuntimePluginModules();
        const auto&           name        = plugin.Manifest.Name;
        const auto            destination = fs::path("Plugins") / name / "Binaries/Win64";
        std::set<std::string> visited;
        auto                  lower = [](std::string value) {
            for (auto& c : value)
                if (c >= 'A' && c <= 'Z')
                    c += 'a' - 'A';
            return value;
        };
        wchar_t    system[MAX_PATH];
        const auto count = GetSystemDirectoryW(system, MAX_PATH);
        if (!count || count >= MAX_PATH)
            throw std::runtime_error("Cannot locate the Windows system directory.");

        // Never use the editor's loaded module list as evidence that a dependency
        // will exist on a different machine. Only earlier runtime imports can be reused.
        auto inspect = [&](auto&& self, const fs::path& source, const std::string& module) -> void {
            const auto leaf  = source.filename();
            const bool first = visited.insert(lower(leaf.u8string())).second;
            if (!first && module.empty())
                return;
            Image image(source);
            if (image.Headers().FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64)
                throw std::runtime_error("needs an x64 build of " + leaf.u8string());
            if (!module.empty())
                CheckStamp(image.Stamp(), module);
            else if (!image.Stamp().empty() &&
                     std::none_of(
                         plugin.Manifest.Modules.begin(), plugin.Manifest.Modules.end(), [&](const auto& declared) {
                             return lower(declared + ".dll") == lower(leaf.u8string());
                         }))
                throw std::runtime_error("imports an undeclared module " + leaf.u8string());
            if (!first)
                return;
            const auto digest = image.Digest();
            const auto previous = std::find_if(earlier.begin(), earlier.end(), [&](const auto& dll) {
                return lower(dll.Source.filename().u8string()) == lower(leaf.u8string());
            });
            if (previous != earlier.end() && previous->Digest != digest)
                throw std::runtime_error("requires a different version of " + leaf.u8string() + " than " + previous->Plugin);
            if (loaded && loaded->Error.empty())
            {
                const auto found = loaded->Binaries.find(source);
                if ((found != loaded->Binaries.end() && found->second != digest) ||
                    (found == loaded->Binaries.end() && previous == earlier.end()))
                    throw std::runtime_error("has changed on disk, so restart the editor before exporting");
            }
            files.push_back({name, digest, source, destination / leaf, fs::file_size(source)});
            image.Imports([&](const std::string& dependency) {
                const auto key = lower(dependency);
                if (key.find_first_of("/\\:") != key.npos || fs::u8path(key).extension() != ".dll")
                    throw std::runtime_error("has an invalid DLL import");
                if (key == "kanseditorcore.dll")
                    throw std::runtime_error("depends on the editor");
                if (key == "kans3d.dll" || key.rfind("api-ms-", 0) == 0 || key.rfind("ext-ms-", 0) == 0 ||
                    key.rfind("msvcp14", 0) == 0 || key.rfind("vcruntime14", 0) == 0 || key == "concrt140.dll" ||
                    key == "vcomp140.dll" || key == "vulkan-1.dll")
                    return;
                const auto sibling = source.parent_path() / fs::u8path(dependency);
                if (fs::is_regular_file(sibling))
                    self(self, sibling, {});
                else if (std::none_of(earlier.begin(), earlier.end(), [&](const auto& dll) {
                             return lower(dll.Source.filename().u8string()) == key;
                         }) && !fs::is_regular_file(fs::path(system) / fs::u8path(dependency)))
                    throw std::runtime_error("needs the missing DLL " + dependency);
            });
        };
        for (const auto& module : plugin.Manifest.Modules)
        {
            if (FindCompiledModule(plugin, module, compiled))
                continue;
            const auto source = PluginBinaryPath(plugin.Directory, module);
            try
            {
                if (!fs::is_regular_file(source))
                    throw std::runtime_error("has not been built or is missing " + source.filename().u8string());
                inspect(inspect, source, module);
            }
            catch (const std::exception& error)
            {
                throw std::runtime_error("Plugin " + name + "/" + module + " " + error.what() + ".");
            }
        }
        return files;
    }
#endif

    PluginModuleEntry LoadPluginBinary(const fs::path& path, const std::string& module,
                                       std::shared_ptr<void>& library, PluginReport* report)
    {
        const auto file = fs::absolute(path);
        Image      image(file);
        CheckStamp(image.Stamp(), module);
#ifdef _WIN32
        std::set<fs::path> visited {file};
        if (report)
            report->Binaries.emplace(file, image.Digest());
        image.CheckImports(file.parent_path(), visited, report);
        auto handle = LoadLibraryExW(file.c_str(),
                                     nullptr,
                                     LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_APPLICATION_DIR |
                                         LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!handle)
            throw std::system_error(
                GetLastError(), std::system_category(), "cannot load " + file.filename().u8string());
        library.reset(handle, [](void* value) { FreeLibrary(static_cast<HMODULE>(value)); });
        const auto entry = reinterpret_cast<PluginModuleEntry>(GetProcAddress(handle, "KansPluginEntry"));
#else
        (void)report;
        auto handle = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!handle)
            throw std::runtime_error(dlerror());
        library.reset(handle, dlclose);
        const auto entry = reinterpret_cast<PluginModuleEntry>(dlsym(handle, "KansPluginEntry"));
#endif
        if (!entry)
            throw std::runtime_error("has no plugin entry");
        return entry;
    }
} // namespace Kans
