#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <vector>
#include "Kans3D/Asset/AssetError.h"

namespace Kans
{
    struct RecentProjectEntry
    {
        std::filesystem::path ProjectFile;
        std::string           Name;
        int64_t               LastOpened = 0;
    };

    class RecentProjects
    {
    public:
        explicit RecentProjects(std::filesystem::path storageFile,
                                size_t                visible      = 20,
                                std::filesystem::path pinDirectory = {});
        [[nodiscard]] std::optional<AssetError> Load();
        [[nodiscard]] std::optional<AssetError> Save(std::string* warning = nullptr) const;
        // Lock all histories before publishing a change that spans multiple engine versions.
        using Edit = std::function<bool(const std::filesystem::path&, std::vector<RecentProjectEntry>&)>;
        [[nodiscard]] static std::optional<AssetError>
        EditLists(const std::vector<std::filesystem::path>& files, const std::filesystem::path& home, const Edit& edit);
        void                         Touch(const std::filesystem::path& kproj, const std::string& name, int64_t now);
        static std::filesystem::path Identity(const std::filesystem::path& file);
        static std::string           ProjectKey(const std::filesystem::path& resolved);
        void                         Remove(const std::filesystem::path& kproj);
        const std::vector<RecentProjectEntry>& Entries() const { return m_Entries; }
        static bool                            Exists(const RecentProjectEntry& entry);
        static std::filesystem::path           StorageDirectory();
        static std::filesystem::path           DefaultStorageFile();
        static void                            SortAndDeduplicate(std::vector<RecentProjectEntry>& entries);

    private:
        std::optional<AssetError> Read(bool* damaged = nullptr);
        std::filesystem::path     m_StorageFile, m_PinDirectory;
        size_t                    m_Visible;
        // Only replay this client's edits. An empty name denotes removal.
        mutable std::vector<RecentProjectEntry> m_Changes;
        std::vector<RecentProjectEntry>         m_Entries;
    };
} // namespace Kans
