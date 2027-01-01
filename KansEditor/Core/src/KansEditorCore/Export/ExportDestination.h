#pragma once
#include "Kans3D/Core/Base/Api.h"
#ifdef _WIN32
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>
namespace Kans
{
    class ExportScratch
    {
    public:
        void Create(const std::filesystem::path& folder);
        void Clean(std::vector<std::string>& warnings) const;

    private:
        std::filesystem::path m_Path;
        std::string           m_Identity;
    };

    class ExportDestination
    {
    public:
        struct Protection;
        static std::string ProjectIdentity(const std::filesystem::path& project, const std::string& key);
        using Path       = std::filesystem::path;
        using Checkpoint = std::function<void()>;
        static Path VerifyGame(const Path& folder);
        static KANS_EDITOR_API Path ValidateFolder(const Path& project, const Path& folder, const Path& player);
        ExportDestination(const Path& project, const Path& folder, const Path& player, Checkpoint poll);
        void                            Publish(const Path& stage, std::vector<std::string>& warnings);
        const Path&                     Folder() const { return m_Output; }
        const std::string&              ProjectID() const { return m_Project; }
        const std::string&              BuildID() const { return m_Build; }
        std::map<std::string, uint64_t> Sizes;

    private:
        Path        m_Output, m_Player, m_Root, m_Receipt, m_Backup;
        std::string m_Project, m_Build, m_Before, m_Parent;
        Checkpoint  m_Poll;
        std::string Inspect(const Path& folder, Protection* protection = nullptr) const;
        ExportDestination() = default;
        void Resolve(const Path& project, const Path& folder, const Path& player);
        void CheckLocation() const;
    };
    void WriteExportFile(const std::filesystem::path& file, const std::string& text, bool replace);
} // namespace Kans
#endif
