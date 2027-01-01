#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <functional>
#include "Kans3D/Plugin/PluginManifest.h"
namespace Kans
{
    struct ProjectFile;
    class PluginSettings
    {
    public:
        std::function<std::optional<AssetError>(const std::filesystem::path&, const ProjectFile&)> SaveProject;
        KANS_EDITOR_API std::optional<AssetError> Load(std::filesystem::path file);
        KANS_EDITOR_API std::optional<AssetError> SetEnabled(const std::string& name, bool enabled);
        const PluginResolution&   Get() const { return m_Resolution; }
        KANS_EDITOR_API bool                      Requested(const std::string& name) const;

    private:
        std::filesystem::path       m_File;
        std::map<std::string, bool> m_Overrides;
        PluginResolution            m_Resolution;
    };
} // namespace Kans
