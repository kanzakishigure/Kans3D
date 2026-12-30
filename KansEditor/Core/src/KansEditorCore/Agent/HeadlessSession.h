#pragma once

#include "Kans3D/Project/Project.h"

namespace Kans::RenderHardware
{
    class Device;
}

namespace Kans
{
    class EditorAssetImportService;
    class HeadlessSession
    {
    public:
        explicit HeadlessSession(const std::filesystem::path& project);
        ~HeadlessSession();
        HeadlessSession(const HeadlessSession&)            = delete;
        HeadlessSession& operator=(const HeadlessSession&) = delete;

        Project&                                       GetProject() const;
        EditorAssetImportService&                      Imports() const { return *m_Imports; }
        const std::filesystem::path&                   GetProjectFile() const { return m_ProjectFile; }
        std::filesystem::path                          ResolveScene(const std::filesystem::path& path) const;
        const std::shared_ptr<RenderHardware::Device>& Device(uint32_t framesInFlight = 1);

    private:
        std::filesystem::path                   m_ProjectFile, m_ConfigFile;
        std::unique_ptr<EditorAssetImportService> m_Imports;
        std::shared_ptr<RenderHardware::Device> m_Device;
    };
} // namespace Kans
