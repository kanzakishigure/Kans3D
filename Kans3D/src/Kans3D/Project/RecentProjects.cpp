#include "RecentProjects.h"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include "Kans3D/Core/Engine.h"
#include "Kans3D/Core/FileSystem/PathResolution.h"
#include "Paths.h"
#include "ProjectFile.h"
#include "ProjectYaml.h"
#ifdef _WIN32
#include <windows.h>
#endif

namespace Kans
{
    namespace fs = std::filesystem;
    fs::path RecentProjects::Identity(const fs::path& file)
    {
        std::error_code ec;
        auto            path = ResolvePath(file, ec);
        return Hub::Absolute(ec ? fs::absolute(file).lexically_normal() : path);
    }

    std::string RecentProjects::ProjectKey(const fs::path& path)
    {
#ifdef _WIN32
        // Preserve filesystem equivalence (case aliases and hard links)
        // without comparing every pair in a large list.
        auto handle = CreateFileW(path.c_str(),
                                  0,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr,
                                  OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL,
                                  nullptr);
        if (handle != INVALID_HANDLE_VALUE)
        {
            BY_HANDLE_FILE_INFORMATION info {};
            auto                       valid = GetFileInformationByHandle(handle, &info);
            CloseHandle(handle);
            if (valid && (info.nFileIndexHigh || info.nFileIndexLow))
                return std::to_string(info.dwVolumeSerialNumber) + ":" + std::to_string(info.nFileIndexHigh) + ":" +
                       std::to_string(info.nFileIndexLow);
        }
#endif
        return path.u8string();
    }

    namespace
    {
        auto Lock(const fs::path& file)
        {
            auto path = file;
            path += ".lock";
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            for (;;)
            {
                bool busy   = false;
                auto result = ProductStoreLock::Acquire(path, &busy);
                if (!busy || std::chrono::steady_clock::now() >= deadline)
                    return result;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
    } // namespace

    RecentProjects::RecentProjects(fs::path storageFile, size_t visible, fs::path pinDirectory) :
        m_StorageFile(std::move(storageFile)), m_PinDirectory(std::move(pinDirectory)), m_Visible(visible)
    {
        if (m_PinDirectory.empty())
        {
            m_PinDirectory = m_StorageFile.parent_path();
            // An installed editor may be the first writer after an upgrade.
            if (m_PinDirectory.parent_path() == StorageDirectory())
                m_PinDirectory = m_PinDirectory.parent_path();
        }
    }

    std::optional<AssetError> RecentProjects::Load()
    {
        m_Changes.clear();
        // Atomic replacement lets readers take a snapshot without holding up a writer.
        return Read();
    }

    std::optional<AssetError> RecentProjects::Read(bool* damaged)
    {
        m_Entries.clear();
        try
        {
            if (!fs::exists(m_StorageFile))
                return std::nullopt;
            std::ifstream input(m_StorageFile);
            if (!input)
                return ProjectYaml::Error(AssetErrorCode::IoError, m_StorageFile, "Cannot read recent projects");
            const auto node = YAML::Load(input);
            if (input.bad())
                return ProjectYaml::Error(AssetErrorCode::IoError, m_StorageFile, "Cannot read recent projects");
            input.close();
            if (!node.IsSequence())
                return ProjectYaml::Error(
                    AssetErrorCode::InvalidData, m_StorageFile, "Expected recent projects sequence");
            const bool                             shared = m_StorageFile.filename() == "recent-projects.yaml";
            RecentProjects                         legacyPins(m_PinDirectory / "pinned-projects.yaml", 0);
            std::unordered_map<fs::path, fs::path> parents;
            for (const auto& item : node)
            {
                try
                {
                    if (!item.IsMap() || !item["ProjectFile"].IsScalar() || !item["Name"].IsScalar() ||
                        !item["LastOpened"].IsScalar())
                    {
                        if (damaged)
                            *damaged = true;
                        continue;
                    }
                    RecentProjectEntry entry {fs::u8path(item["ProjectFile"].as<std::string>()),
                                              item["Name"].as<std::string>(),
                                              item["LastOpened"].as<int64_t>()};
                    if (entry.ProjectFile.empty() || entry.Name.empty() || !IsProjectFileName(entry.ProjectFile))
                    {
                        if (damaged)
                            *damaged = true;
                        continue;
                    }
                    auto& file = entry.ProjectFile;
                    file.make_preferred();
                    // Many projects may share a parent. Resolve that prefix once,
                    // retaining canonical identities for individual file links.
                    if (file.has_parent_path())
                    {
                        auto parent   = file.parent_path();
                        auto inserted = parents.try_emplace(parent);
                        if (inserted.second)
                            inserted.first->second = Identity(parent);
                        file = Hub::Absolute(inserted.first->second / file.filename());
                    }
                    std::error_code ec;
                    if (!file.is_absolute() || fs::is_symlink(file, ec))
                        file = Identity(file);
                    if (shared && item["Pinned"].as<bool>(false))
                        legacyPins.m_Changes.push_back(entry);
                    m_Entries.push_back(std::move(entry));
                }
                catch (const YAML::Exception&)
                {
                    if (damaged)
                        *damaged = true;
                }
                catch (const fs::filesystem_error&)
                {
                    if (damaged)
                        *damaged = true;
                }
            }
            SortAndDeduplicate(m_Entries);
            if (m_Visible && m_Entries.size() > m_Visible)
                m_Entries.resize(m_Visible);
            if (!legacyPins.m_Changes.empty())
            {
                // Re-read under the writer lock and retire the legacy flags only
                // after storing the pins. Otherwise a later load can undo an unpin.
                if (!damaged)
                    return Save();
                // Failure to store pins must never be treated as a damaged recent list.
                if (auto error = legacyPins.Save())
                    return ProjectYaml::Error(AssetErrorCode::IoError, legacyPins.m_StorageFile, error->Message);
            }
            return std::nullopt;
        }
        catch (const YAML::Exception& e)
        {
            return ProjectYaml::Error(AssetErrorCode::InvalidData, m_StorageFile, e.what());
        }
        catch (const fs::filesystem_error& e)
        {
            return ProjectYaml::Error(AssetErrorCode::IoError, m_StorageFile, e.what());
        }
    }

    void RecentProjects::SortAndDeduplicate(std::vector<RecentProjectEntry>& entries)
    {
        std::stable_sort(
            entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.LastOpened > b.LastOpened; });
        std::unordered_set<std::string> seen;
        entries.erase(std::remove_if(entries.begin(),
                                     entries.end(),
                                     [&](const RecentProjectEntry& entry) {
                                         return !seen.insert(ProjectKey(entry.ProjectFile)).second;
                                     }),
                      entries.end());
    }

    static std::optional<AssetError> WriteEntries(const fs::path& file, const std::vector<RecentProjectEntry>& entries)
    {
        YAML::Emitter out;
        out << YAML::BeginSeq;
        for (const auto& entry : entries)
            out << YAML::BeginMap << YAML::Key << "ProjectFile" << YAML::Value << entry.ProjectFile.u8string()
                << YAML::Key << "Name" << YAML::Value << entry.Name << YAML::Key << "LastOpened" << YAML::Value
                << entry.LastOpened << YAML::EndMap;
        out << YAML::EndSeq;
        return ProjectYaml::Save(file, out);
    }

    std::optional<AssetError>
    RecentProjects::EditLists(const std::vector<fs::path>& files, const fs::path& home, const Edit& edit)
    {
        struct Change
        {
            fs::path                        File;
            std::vector<RecentProjectEntry> Before, After;
        };
        std::vector<Change>                  changes;
        std::vector<Scope<ProductStoreLock>> locks;
        for (const auto& file : files)
        {
            fs::create_directories(file.parent_path());
            auto lock = Lock(file);
            if (auto error = std::get_if<AssetError>(&lock))
                return *error;
            locks.push_back(std::move(std::get<Scope<ProductStoreLock>>(lock)));
            RecentProjects list(file, 0, home);
            bool           damaged = false;
            if (auto error = list.Read(&damaged))
                return error;
            if (damaged)
                return ProjectYaml::Error(AssetErrorCode::InvalidData, file, "Cannot edit a damaged project list");
            auto entries = list.m_Entries;
            if (edit(file, entries))
                changes.push_back({file, std::move(list.m_Entries), std::move(entries)});
        }
        for (auto it = changes.begin(); it != changes.end(); ++it)
        {
            if (auto error = WriteEntries(it->File, it->After))
            {
                while (it != changes.begin())
                {
                    --it;
                    if (auto rollback = WriteEntries(it->File, it->Before))
                        error->Message += "\n" + rollback->Message;
                }
                return error;
            }
        }
        return {};
    }

    std::optional<AssetError> RecentProjects::Save(std::string* warning) const
    {
        try
        {
            if (!m_StorageFile.parent_path().empty())
                fs::create_directories(m_StorageFile.parent_path());
            auto lock = Lock(m_StorageFile);
            if (auto error = std::get_if<AssetError>(&lock))
                return *error;
            RecentProjects current(m_StorageFile, 0, m_PinDirectory);
            bool           damaged = false;
            if (auto error = current.Read(&damaged))
            {
                if (error->Code != AssetErrorCode::InvalidData)
                    return error;
                damaged = true;
            }
            if (damaged)
            {
                auto backup = m_StorageFile;
                backup += ".damaged-" + SourceAssetID::Generate().ToString();
                fs::copy_file(m_StorageFile, backup);
                if (warning)
                    *warning = "Saved a copy of the damaged project list at " + backup.u8string();
            }
            std::unordered_map<std::string, size_t> changed;
            std::vector<RecentProjectEntry>         merged;
            for (auto it = m_Changes.rbegin(); it != m_Changes.rend(); ++it)
                if (changed.emplace(ProjectKey(it->ProjectFile), it->Name.empty() ? SIZE_MAX : merged.size()).second &&
                    !it->Name.empty())
                    merged.push_back(*it);
            for (const auto& entry : current.m_Entries)
            {
                const auto found = changed.find(ProjectKey(entry.ProjectFile));
                if (found == changed.end())
                    merged.push_back(entry);
                else if (found->second != SIZE_MAX)
                {
                    auto& update      = merged[found->second];
                    update.LastOpened = std::max(update.LastOpened, entry.LastOpened);
                }
            }
            auto error = WriteEntries(m_StorageFile, merged);
            if (!error)
                m_Changes.clear();
            return error;
        }
        catch (const fs::filesystem_error& e)
        {
            return ProjectYaml::Error(AssetErrorCode::IoError, m_StorageFile, e.what());
        }
    }

    void RecentProjects::Touch(const fs::path& kproj, const std::string& name, int64_t now)
    {
        const auto path = Identity(kproj);
        Remove(path);
        m_Entries.insert(m_Entries.begin(), {path, name, now});
        m_Changes.back() = m_Entries.front();
        if (m_Visible && m_Entries.size() > m_Visible)
            m_Entries.resize(m_Visible);
    }

    void RecentProjects::Remove(const fs::path& kproj)
    {
        const auto path = Identity(kproj);
        m_Changes.push_back({path, {}, 0});
        const auto key = ProjectKey(path);
        m_Entries.erase(std::remove_if(m_Entries.begin(),
                                       m_Entries.end(),
                                       [&](const auto& entry) { return ProjectKey(entry.ProjectFile) == key; }),
                        m_Entries.end());
    }

    bool RecentProjects::Exists(const RecentProjectEntry& entry)
    {
        std::error_code ec;
        return fs::is_regular_file(entry.ProjectFile, ec);
    }

    fs::path RecentProjects::DefaultStorageFile()
    {
        auto directory = StorageDirectory();
        if (!EngineInstallation().Source)
            directory /= EngineVersion;
        return directory / "recent-projects.yaml";
    }

    fs::path RecentProjects::StorageDirectory()
    {
        const fs::path relative = "Kans3D";
#ifdef _WIN32
        if (const auto* appdata = _wgetenv(L"APPDATA"); appdata && *appdata)
            return fs::path(appdata) / relative;
        if (const auto* home = _wgetenv(L"HOME"); home && *home)
            return fs::path(home) / ".config" / relative;
#else
        if (const auto* config = std::getenv("XDG_CONFIG_HOME"); config && *config)
            return fs::u8path(config) / relative;
        if (const auto* homeDirectory = std::getenv("HOME"); homeDirectory && *homeDirectory)
            return fs::u8path(homeDirectory) / ".config" / relative;
#endif
        return fs::path(".config") / relative;
    }
} // namespace Kans
