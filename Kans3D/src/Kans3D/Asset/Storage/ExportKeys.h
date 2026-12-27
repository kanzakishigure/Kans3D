#pragma once
#include "Package.h"
namespace Kans
{
    enum class KeyStatus
    {
        Missing,
        Unreadable,
        Ready
    };
    class ExportKeys
    {
    public:
        ExportKeys();
        explicit ExportKeys(std::filesystem::path folder) : m_Folder(std::move(folder)) {}
        KeyStatus   GetKeyStatus(const std::string& identity) const;
        ProjectKey  Load(const std::string& identity) const;
        std::string CreateKey() const;
        std::string RotateKey(const std::string& current, bool confirmed) const;
        void
        BackupKey(const std::string& identity, const std::filesystem::path& path, const std::string& password) const;
        std::string ImportKey(const std::filesystem::path& path,
                              const std::string&           password,
                              const std::string&           current,
                              bool                         confirmed) const;

    private:
        void                  Store(const ProjectKey& project) const;
        std::filesystem::path m_Folder;
    };
    void       PersonalizePlayer(const std::filesystem::path& executable, const PackageKey& key, bool development);
    PackageKey ReadPlayerKey(bool& development);
} // namespace Kans
