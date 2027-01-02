#pragma once
#include "Kans3D/Core/Base/Api.h"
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
        KANS_API ExportKeys();
        explicit ExportKeys(std::filesystem::path folder) : m_Folder(std::move(folder)) {}
        KANS_API KeyStatus  GetKeyStatus(const std::string& identity) const;
        KANS_API ProjectKey Load(const std::string& identity) const;
        KANS_API std::string CreateKey() const;
        KANS_API std::string RotateKey(const std::string& current, bool confirmed) const;
        KANS_API void
        BackupKey(const std::string& identity, const std::filesystem::path& path, const std::string& password) const;
        KANS_API std::string ImportKey(const std::filesystem::path& path,
                                       const std::string&           password,
                                       const std::string&           current,
                                       bool                         confirmed) const;

    private:
        void                  Store(const ProjectKey& project) const;
        std::filesystem::path m_Folder;
    };
    enum class PlayerContent : uint16_t
    {
        Game   = 301,
        Splash = 302
    };
    KANS_API void       PersonalizePlayer(const std::filesystem::path& executable,
                                          const PackageKey&            key,
                                          bool                         development,
                                          PlayerContent                content = PlayerContent::Game);
    KANS_API PackageKey ReadPlayerKey(bool& development, PlayerContent content = PlayerContent::Game);
} // namespace Kans
