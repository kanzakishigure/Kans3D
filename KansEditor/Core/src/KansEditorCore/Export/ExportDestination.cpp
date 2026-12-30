#include "kspch.h"
#include "ExportDestination.h"
#include "Kans3D/Core/Engine.h"
#include "Kans3D/Core/FileSystem/UserCache.h"
#include "Kans3D/Project/ProjectFile.h"
#ifdef _WIN32
#include <Windows.h>
#include <nlohmann/json.hpp>
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Project/PlayerAssets.h"
#include "Kans3D/Project/PlayerSettings.h"

namespace Kans
{
    namespace fs = std::filesystem;
    struct ExportDestination::Protection
    {
        std::vector<std::unique_ptr<void, decltype(&CloseHandle)>> Files;
        std::vector<Path>                                          Directories;
    };
    namespace
    {
        using Path            = fs::path;
        using Json            = nlohmann::json;
        constexpr auto Marker = ".kans-export.json";
        std::string    Digest(const std::string& text) { return ComputeContentDigest(text.data(), text.size()); }
        std::string    ReadText(const Path& file)
        {
            auto bytes = Player::Require(ReadProductFile(file), file);
            return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
        }
        std::string Identity(const Path& path)
        {
            auto                       handle = CreateFileW(path.c_str(),
                                      FILE_READ_ATTRIBUTES,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr,
                                      OPEN_EXISTING,
                                      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                                      nullptr);
            BY_HANDLE_FILE_INFORMATION info {};
            bool                       ok = handle != INVALID_HANDLE_VALUE && GetFileInformationByHandle(handle, &info);
            if (handle != INVALID_HANDLE_VALUE)
                CloseHandle(handle);
            if (!ok || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                throw std::runtime_error("Cannot identify this folder safely: " + path.u8string());
            return std::to_string(info.dwVolumeSerialNumber) + "/" + std::to_string(info.nFileIndexHigh) + "/" +
                   std::to_string(info.nFileIndexLow);
        }
        bool Inside(const Path& child, const Path& parent)
        {
            auto it = child.begin();
            for (const auto& part : parent)
            {
                if (it == child.end() || CompareStringOrdinal(it->c_str(), -1, part.c_str(), -1, TRUE) != CSTR_EQUAL)
                    return false;
                ++it;
            }
            return true;
        }
        bool Exists(const Path& path)
        {
            auto flags = GetFileAttributesW(path.c_str());
            if (flags == INVALID_FILE_ATTRIBUTES)
            {
                const auto error = GetLastError();
                if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
                    return false;
                throw std::runtime_error("Cannot inspect " + path.u8string());
            }
            if (flags & FILE_ATTRIBUTE_REPARSE_POINT)
                throw std::runtime_error("Choose a folder without links or junctions: " + path.u8string());
            return true;
        }
        void CheckStreams(const Path& path)
        {
            WIN32_FIND_STREAM_DATA stream {};
            auto                   handle = FindFirstStreamW(path.c_str(), FindStreamInfoStandard, &stream, 0);
            if (handle == INVALID_HANDLE_VALUE)
            {
                if (GetLastError() == ERROR_HANDLE_EOF)
                    return;
                throw std::runtime_error("Cannot check file streams: " + path.u8string());
            }
            bool extra = wcscmp(stream.cStreamName, L"::$DATA") != 0 || FindNextStreamW(handle, &stream);
            auto error = GetLastError();
            FindClose(handle);
            if (extra || error != ERROR_HANDLE_EOF)
                throw std::runtime_error("The folder contains extra data: " + path.u8string());
        }
        Json Inventory(const Path&                          folder,
                       const ExportDestination::Checkpoint& poll,
                       ExportDestination::Protection*       protection = nullptr,
                       bool                                 readOnly   = false)
        {
            Json              files = Json::object();
            std::vector<char> buffer(1024 * 1024);
            CheckStreams(folder);
            for (const auto& entry : fs::recursive_directory_iterator(folder))
            {
                poll();
                const auto& file = entry.path();
                Exists(file);
                CheckStreams(file);
                auto name = file.lexically_relative(folder).generic_u8string();
                if (entry.is_directory())
                {
                    if (protection)
                        protection->Directories.push_back(file);
                    files[name + "/"] = nullptr;
                    continue;
                }
                if (!entry.is_regular_file() || fs::hard_link_count(file) != 1)
                    throw std::runtime_error("The folder contains a linked or special file: " + name);
                auto handle = CreateFileW(file.c_str(),
                                          protection ? GENERIC_READ | DELETE : GENERIC_READ,
                                          protection ? 0 : FILE_SHARE_READ,
                                          nullptr,
                                          OPEN_EXISTING,
                                          FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT,
                                          nullptr);
                if (handle == INVALID_HANDLE_VALUE)
                    throw std::runtime_error("Close the running game or unlock this file: " + file.u8string());
                std::unique_ptr<void, decltype(&CloseHandle)> owner(handle, CloseHandle);
                ContentHasher                                 hash;
                uint64_t                                      size = 0;
                for (;;)
                {
                    poll();
                    DWORD count = 0;
                    if (!ReadFile(handle, buffer.data(), DWORD(buffer.size()), &count, nullptr))
                        throw std::runtime_error("Cannot read " + file.u8string());
                    if (!count)
                        break;
                    hash.Update(buffer.data(), count);
                    size += count;
                }
                if (protection)
                {
                    protection->Files.push_back(std::move(owner));
                    if (name != Marker)
                        files[name] = {{"bytes", size}, {"sha256", hash.Finish()}};
                    else
                        files[name] = hash.Finish();
                    continue;
                }
                owner.reset();
                if (readOnly)
                {
                    if (name != Marker)
                        files[name] = {{"bytes", size}, {"sha256", hash.Finish()}};
                    continue;
                }
                // Do not exclude a player starting up during a long package read.
                // Its package handle denies write access until the game exits.
                auto probe = CreateFileW(file.c_str(),
                                         GENERIC_WRITE | DELETE,
                                         0,
                                         nullptr,
                                         OPEN_EXISTING,
                                         FILE_FLAG_OPEN_REPARSE_POINT,
                                         nullptr);
                if (probe == INVALID_HANDLE_VALUE)
                    throw std::runtime_error("Close the running game or unlock this file: " + file.u8string());
                CloseHandle(probe);
                if (name != Marker)
                    files[name] = {{"bytes", size}, {"sha256", hash.Finish()}};
            }
            return files;
        }
        void Move(const Path& from, const Path& to)
        {
            if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH))
                throw std::runtime_error("Cannot move " + from.u8string() + " to " + to.u8string() +
                                         ". Close the game and unlock its files.");
        }
    } // namespace
    void ExportScratch::Create(const fs::path& folder)
    {
        if (!fs::create_directory(folder))
            throw std::runtime_error("Cannot create the build folder: " + folder.u8string());
        m_Path     = folder;
        m_Identity = Identity(folder);
    }

    void ExportScratch::Clean(std::vector<std::string>& warnings) const
    {
        if (m_Path.empty())
            return;
        try
        {
            if (Identity(m_Path) != m_Identity)
                throw std::runtime_error("The build folder changed");
            fs::remove_all(m_Path);
        }
        catch (const std::exception& error)
        {
            warnings.push_back("Cannot remove " + m_Path.u8string() + ": " + error.what());
        }
    }

    void WriteExportFile(const fs::path& file, const std::string& text, bool replace)
    {
        auto bytes = reinterpret_cast<const std::byte*>(text.data());
        auto temp  = file;
        if (replace)
            temp += "." + SourceAssetID::Generate().ToString() + ".tmp";
        Player::Require(WriteProductFile(temp, {bytes, bytes + text.size()}), temp);
        if (replace)
        {
            auto result = ReplaceProductCatalog(temp, file);
            if (auto error = std::get_if<AssetError>(&result))
            {
                fs::remove(temp);
                throw std::runtime_error(error->Message);
            }
        }
    }

    void ExportDestination::CheckLocation() const
    {
        const auto& output = m_Output;
        if (output == output.root_path() || output.root_name().native().size() != 2 ||
            GetDriveTypeW(output.root_path().c_str()) != DRIVE_FIXED)
            throw std::runtime_error("Choose a game folder on a local drive");
        Path current = output.root_path();
        for (const auto& part : output.relative_path())
        {
            if (!IsValidProjectName(part.u8string()))
                throw std::runtime_error("Choose a valid folder name: " + part.u8string());
            current /= part;
            if (Exists(current) && !fs::is_directory(current))
                throw std::runtime_error("This path is a file: " + current.u8string());
        }
        auto resolved = fs::weakly_canonical(output);
        auto check    = [&](const Path& protectedPath, const char* reason) {
            auto path = fs::weakly_canonical(protectedPath);
            if (Inside(resolved, path) || Inside(path, resolved))
                throw std::runtime_error(reason);
        };
        check(m_Root, "Choose a folder outside the project");
        if (auto cache = GetUserCacheDirectory(); !cache.empty())
            check(cache, "Choose a folder outside the user cache");
        check(m_Player.parent_path(), "Choose a folder outside the game player installation");
        check(KansFileSystem::GetExecutableDirectory(), "Choose a folder outside the engine installation");
        check(Player::UserDirectory("Kans3D"), "Choose a folder outside the engine data folder");
        for (auto key : {L"SystemRoot", L"ProgramFiles", L"ProgramFiles(x86)", L"ProgramData"})
            if (auto path = _wgetenv(key); path && *path)
                check(path, "Choose a folder outside system folders");
        if (auto error = ProjectAncestorProblem(output))
            throw std::runtime_error(error->Message);
        for (auto dir = resolved; dir != dir.root_path(); dir = dir.parent_path())
            if (fs::exists(dir / "KansEditor.ini") || (fs::exists(dir / "KansPlayer.exe") && dir != resolved) ||
                (fs::exists(dir / "Kans3D") && fs::exists(dir / "KansEditor") &&
                 (dir == resolved || Inside(resolved, dir / "Kans3D") || Inside(resolved, dir / "KansEditor") ||
                  Inside(resolved, dir / "KansPlayer") || Inside(resolved, dir / "build") ||
                  Inside(resolved, dir / "KansCLI") || Inside(resolved, dir / "plugins") ||
                  Inside(resolved, dir / "test") || Inside(resolved, dir / "KansScriptCore") ||
                  Inside(resolved, dir / ".git") || Inside(resolved, dir / "script"))))
                throw std::runtime_error("Choose a folder outside the engine installation");
    }

    // The per-user receipt binds the actual directory and manifest. A copied or edited
    // marker cannot authorize removal, even if it describes every foreign file.
    std::string ExportDestination::Inspect(const Path& folder, Protection* protection) const
    {
        if (!Exists(folder))
            return {};
        auto id = Identity(folder);
        if (fs::is_empty(folder))
        {
            CheckStreams(folder);
            return id;
        }
        auto marker = folder / Marker;
        if (!Exists(marker) || !fs::is_regular_file(marker))
            throw std::runtime_error("This folder has other files. Choose an empty folder.");
        auto text  = ReadText(marker);
        auto proof = id + "-" + Digest(text);
        if (!fs::exists(m_Receipt))
            throw std::runtime_error("This folder is not a verified export of this project");
        auto receipt = Json::parse(ReadText(m_Receipt));
        if (proof != receipt.at("previous") && proof != receipt.at("current"))
            throw std::runtime_error("The game folder or its export record changed");
        auto record = Json::parse(text);
        if (record.at("project") != m_Project)
            throw std::runtime_error("This game belongs to a different project");
        auto files = Inventory(folder, m_Poll, protection);
        if (protection)
        {
            if (!files.contains(Marker) || files.at(Marker) != Digest(text))
                throw std::runtime_error("The export record changed");
            files.erase(Marker);
        }
        if (files != record.at("files"))
        {
            auto changes = Json::diff(record.at("files"), files);
            throw std::runtime_error("Files in the game folder changed: " +
                                     changes.front().at("path").get<std::string>());
        }
        return proof;
    }

    std::string ExportDestination::ProjectIdentity(const Path& project, const std::string& key)
    {
        // Ordinary saves replace the file. Its containing directory survives.
        return key.empty() ? Digest("folder/" + Identity(fs::canonical(project.parent_path())) + "/" +
                                    project.filename().u8string()) :
                             Digest("project/" + key);
    }

    ExportDestination::Path
    ExportDestination::ValidateFolder(const Path& project, const Path& folder, const Path& player)
    {
        ExportDestination preview;
        preview.Resolve(project, folder, player);
        return preview.Folder();
    }

    ExportDestination::Path ExportDestination::VerifyGame(const Path& folder)
    {
        auto record = Json::parse(ReadText(folder / Marker));
        if (record.at("producer") != "Kans3D" || record.at("format") != 1)
            throw std::runtime_error("Unknown game manifest");
        auto        actual   = Inventory(folder, [] {}, nullptr, true);
        const auto& expected = record.at("files");
        for (const auto& [name, entry] : expected.items())
        {
            if (!actual.contains(name))
                throw std::runtime_error("Missing game file: " + name);
            if (actual.at(name) != entry)
                throw std::runtime_error("Changed game file: " + name);
        }
        if (actual.size() != expected.size())
            throw std::runtime_error("Unexpected files in the game folder");
        if (!actual.contains("Game.kpak"))
            throw std::runtime_error("Missing Game.kpak");
        Path program;
        for (const auto& [name, entry] : actual.items())
        {
            auto path = fs::u8path(name);
            if (path.has_parent_path() || path.extension() != ".exe")
                continue;
            if (!program.empty())
                throw std::runtime_error("Ambiguous game executable");
            program = folder / path;
        }
        if (program.empty())
            throw std::runtime_error("Missing game executable");
        return program;
    }
    void ExportDestination::Resolve(const Path& project, const Path& folder, const Path& player)
    {
        m_Player = fs::absolute(player);
        m_Root   = fs::canonical(project.parent_path());
        if (folder.empty() || folder.has_root_name() != folder.has_root_directory() ||
            folder.native().find(L'\0') != std::wstring::npos)
            throw std::runtime_error("Choose a game folder");
        auto selected = m_Root / folder;
        Path prefix   = selected.root_path();
        for (const auto& part : selected.relative_path())
        {
            prefix /= part;
            if (part != "." && part != ".." && !part.empty())
            {
                if (!IsValidProjectName(part.u8string()))
                    throw std::runtime_error("Choose a valid folder name");
                Exists(prefix);
            }
        }
        m_Output = selected.lexically_normal();
        if (!m_Output.has_filename())
            m_Output = m_Output.parent_path();
        CheckLocation();
    }

    ExportDestination::ExportDestination(const Path& project, const Path& folder, const Path& player, Checkpoint poll) :
        m_Build(SourceAssetID::Generate().ToString()), m_Poll(std::move(poll))
    {
        Resolve(project, folder, player);
        const auto settings = Player::Require(LoadProjectFile(project), project);
        if (auto error = ProjectVersionProblem(settings))
            throw std::runtime_error(error->Message);
        m_Project           = ProjectIdentity(project, settings.ExportKeyId);
        auto parent         = m_Output.parent_path();
        if (!fs::exists(parent))
        {
            m_Poll();
            fs::create_directories(parent);
            CheckLocation();
        }
        m_Parent  = Identity(parent);
        auto slot = Digest(m_Parent + "/" + m_Output.filename().u8string());
        m_Receipt = Player::UserDirectory("Kans3D") / "Export" / (slot + ".json");
        m_Backup  = parent / (".kans-previous-" + slot);
        m_Before  = Inspect(m_Output);
        if (Exists(m_Backup))
        {
            if (!m_Before.empty() || !fs::exists(m_Receipt) ||
                Json::parse(ReadText(m_Receipt)).at("previous") != Inspect(m_Backup))
                throw std::runtime_error("Check the previous game at " + m_Backup.u8string());
            Move(m_Backup, m_Output);
            m_Before = Inspect(m_Output);
        }
    }

    void ExportDestination::Publish(const Path& stage, std::vector<std::string>& warnings)
    {
        auto files = Inventory(stage, m_Poll);
        if (!files.contains("Game.kpak"))
            throw std::runtime_error("The staged game is incomplete");
        for (const auto& item : files.items())
            if (!item.value().is_null())
                Sizes[item.key()] = item.value().at("bytes");
        Json record = {{"format", 1},
                       {"producer", "Kans3D"},
                       {"engineVersion", EngineVersion},
                       {"engineBuild", EngineBuildId()},
                       {"project", m_Project},
                       {"buildId", m_Build},
                       {"files", std::move(files)}};
        auto text   = record.dump();
        WriteExportFile(stage / Marker, text, false);
        Sizes[Marker] = text.size();
        auto proof    = Identity(stage) + "-" + Digest(text);
        CheckLocation();
        Protection protection;
        if (Identity(m_Output.parent_path()) != m_Parent || Inspect(m_Output) != m_Before || Exists(m_Backup))
            throw std::runtime_error("The destination changed during export");
        fs::create_directories(m_Receipt.parent_path());
        WriteExportFile(m_Receipt, Json {{"previous", m_Before}, {"current", proof}}.dump(), true);
        m_Poll();
        if (!m_Before.empty())
            Move(m_Output, m_Backup);
        try
        {
            // Windows can refuse a directory rename with open descendants. Seal the
            // backup before committing, and delete only through those same handles.
            if (!m_Before.empty() && Inspect(m_Backup, &protection) != m_Before)
                throw std::runtime_error("The previous game changed during export");
            m_Poll();
            Move(stage, m_Output);
        }
        catch (...)
        {
            protection.Files.clear();
            if (!m_Before.empty())
                Move(m_Backup, m_Output);
            throw;
        }
        if (!m_Before.empty())
        {
            try
            {
                // Never recursively erase an unrecognized file added during the exchange.
                if (Identity(m_Backup) != m_Before.substr(0, m_Before.find('-')))
                    throw std::runtime_error("The previous game changed");
                FILE_DISPOSITION_INFO disposition {TRUE};
                for (auto& file : protection.Files)
                    if (!SetFileInformationByHandle(file.get(), FileDispositionInfo, &disposition, sizeof(disposition)))
                        throw std::runtime_error("Cannot remove a previous game file");
                protection.Files.clear();
                for (auto it = protection.Directories.rbegin(); it != protection.Directories.rend(); ++it)
                    if (!RemoveDirectoryW(it->c_str()))
                        throw std::runtime_error("Cannot remove " + it->u8string());
                if (!RemoveDirectoryW(m_Backup.c_str()))
                    throw std::runtime_error("The previous folder is no longer empty");
            }
            catch (const std::exception& error)
            {
                warnings.push_back("Cannot remove " + m_Backup.u8string() + ": " + error.what());
            }
        }
    }
} // namespace Kans
#endif
