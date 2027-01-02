#include "kspch.h"
#include "PlayerResources.h"
#ifdef _WIN32
#include <Windows.h>
#include <fstream>
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/Engine.h"
#include "Kans3D/Project/PlayerAssets.h"

namespace Kans
{
    namespace fs = std::filesystem;
    namespace
    {
        // The Release template includes source locations from tracing, plugin defaults
        // and CodeView. Keep offsets intact, including pooled substring references.
        void RemoveBuildRoot(const fs::path& executable)
        {
            // Distribute.ps1 already cleaned and checked the installed template.
            const auto& paths = EngineInstallation();
            if (!paths.Source)
                return;
            const auto root = paths.Vendor.parent_path().parent_path();
            if (!root.is_absolute() || root == root.root_path())
                throw std::runtime_error("Cannot identify the player build folder");
            auto             data = Player::Require(ReadProductFile(executable), executable);
            std::string_view bytes(reinterpret_cast<const char*>(data.data()), data.size());
            std::fstream     file(executable, std::ios::binary | std::ios::in | std::ios::out);
            file.exceptions(std::ios::failbit | std::ios::badbit);
            auto replace = [&](const std::string& prefix, const std::string& padding) {
                for (auto offset = bytes.find(prefix); offset != bytes.npos;
                     offset      = bytes.find(prefix, offset + prefix.size()))
                {
                    file.seekp(offset);
                    file.write(padding.data(), padding.size());
                }
            };
            for (auto prefix : {root.u8string(), root.generic_u8string()})
            {
                replace(prefix, std::string(prefix.size(), '.'));
                auto         wide = fs::u8path(prefix).wstring();
                std::wstring dots(wide.size(), L'.');
                replace({reinterpret_cast<const char*>(wide.data()), wide.size() * 2},
                        {reinterpret_cast<const char*>(dots.data()), dots.size() * 2});
            }
            file.close();
        }
        // Each VERSIONINFO block begins on a DWORD boundary. Text lengths include the terminating NUL.
        struct VersionInfo
        {
            std::vector<WORD> Words;
            void              Align()
            {
                if (Words.size() % 2)
                    Words.push_back(0);
            }
            void Text(const std::wstring& text)
            {
                Words.insert(Words.end(), text.begin(), text.end());
                Words.push_back(0);
            }
            size_t Begin(const std::wstring& key, WORD length = 0, WORD type = 1)
            {
                Align();
                auto start = Words.size();
                Words.insert(Words.end(), {0, length, type});
                Text(key);
                Align();
                return start;
            }
            void End(size_t start) { Words[start] = WORD((Words.size() - start) * 2); }
            void Field(const wchar_t* key, const std::wstring& value)
            {
                auto start = Begin(key, WORD(value.size() + 1));
                Text(value);
                End(start);
            }
            explicit VersionInfo(const ExportSettings& settings)
            {
                auto             parts = settings.VersionNumbers();
                DWORD            high  = MAKELONG(parts[1], parts[0]);
                DWORD            low   = MAKELONG(parts[3], parts[2]);
                VS_FIXEDFILEINFO info {VS_FFI_SIGNATURE,
                                       VS_FFI_STRUCVERSION,
                                       high,
                                       low,
                                       high,
                                       low,
                                       VS_FFI_FILEFLAGSMASK,
                                       0,
                                       VOS_NT_WINDOWS32,
                                       VFT_APP};
                auto             top    = Begin(L"VS_VERSION_INFO", sizeof(info), 0);
                auto             offset = Words.size();
                Words.resize(offset + sizeof(info) / 2);
                memcpy(Words.data() + offset, &info, sizeof(info));
                auto strings = Begin(L"StringFileInfo");
                auto table   = Begin(L"040904B0");
                auto name    = fs::u8path(settings.Name).wstring();
                auto version = fs::u8path(settings.Version).wstring();
                Field(L"FileDescription", name);
                Field(L"ProductName", name);
                Field(L"OriginalFilename", name + L".exe");
                Field(L"ProductVersion", version);
                Field(L"FileVersion", version);
                End(table);
                End(strings);
                auto vars        = Begin(L"VarFileInfo");
                auto translation = Begin(L"Translation", 4, 0);
                Words.insert(Words.end(), {0x409, 1200});
                End(translation);
                End(vars);
                End(top);
            }
        };

        void Resource(HANDLE handle, WORD type, WORD id, void* data, size_t size)
        {
            if (!UpdateResourceW(handle, MAKEINTRESOURCEW(type), MAKEINTRESOURCEW(id), 0, data, DWORD(size)))
                throw std::runtime_error("Cannot update the game program");
        }
        void Icon(HANDLE handle, const fs::path& file)
        {
            auto data    = Player::Require(ReadProductFile(file), file);
            auto invalid = [&] { throw std::runtime_error("Choose a valid Windows icon: " + file.u8string()); };
            if (data.size() < 6)
                invalid();
            WORD header[3];
            memcpy(header, data.data(), 6);
            const unsigned count = header[2];
            if (header[0] || header[1] != 1 || !count || data.size() < 6 + 16 * count)
                invalid();
            std::vector<std::byte> group(data.begin(), data.begin() + 6);
            for (unsigned i = 0; i < count; ++i)
            {
                auto  entry = data.data() + 6 + i * 16;
                DWORD size, offset;
                memcpy(&size, entry + 8, 4);
                memcpy(&offset, entry + 12, 4);
                if (offset > data.size() || size > data.size() - offset || !size)
                    invalid();
                auto image = reinterpret_cast<BYTE*>(data.data() + offset);
                auto icon  = CreateIconFromResourceEx(image, size, TRUE, 0x30000, 0, 0, LR_DEFAULTCOLOR);
                if (!icon)
                    invalid();
                DestroyIcon(icon);
                WORD id = WORD(i + 1);
                if (handle)
                    Resource(handle, 3, id, image, size);
                group.insert(group.end(), entry, entry + 12);
                group.push_back(std::byte(id));
                group.push_back(std::byte(id >> 8));
            }
            if (handle)
                Resource(handle, 14, 1, group.data(), group.size());
        }
    } // namespace
    void ValidatePlayerIcon(const fs::path& file) { Icon(nullptr, file); }
    void WritePlayerResources(const fs::path&       executable,
                              const fs::path&       root,
                              const ExportSettings& settings,
                              const ProjectFile*    project)
    {
        RemoveBuildRoot(executable);
        VersionInfo version(settings);
        auto        handle = BeginUpdateResourceW(executable.c_str(), FALSE);
        if (!handle)
            throw std::runtime_error("Cannot edit " + executable.u8string());
        try
        {
            Resource(handle, 16, 1, version.Words.data(), version.Words.size() * 2);
            if (!settings.Icon.empty())
                Icon(handle, root / settings.Icon);
            if (project)
            {
                // Only the placement and splash need to be readable before Game.kpak.
                YAML::Node node;
                node["Name"]   = settings.Name;
                node["Width"]  = project->GameResolution.x;
                node["Height"] = project->GameResolution.y;
                node["Mode"]   = unsigned(project->WindowMode);
                auto splash    = settings.Splash;
                if (!splash.Picture.empty())
                    splash.Picture = "Picture";
                node["Splash"] = splash.Save();
                auto text      = YAML::Dump(node);
                Resource(handle, 10, 303, text.data(), text.size());
            }
        }
        catch (...)
        {
            EndUpdateResourceW(handle, TRUE);
            throw;
        }
        if (!EndUpdateResourceW(handle, FALSE))
            throw std::runtime_error("Cannot save " + executable.u8string());
    }
} // namespace Kans
#endif
