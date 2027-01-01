#pragma once
#include "Kans3D/Plugin/PluginManifest.h"

namespace Kans
{
    struct PluginModuleRegistration;
    class PluginPermission
    {
    public:
        KANS_EDITOR_API explicit PluginPermission(const std::filesystem::path& project,
                                                  std::filesystem::path        storage = {});
        KANS_EDITOR_API std::optional<bool> Read() const;
        KANS_EDITOR_API bool                Save(bool allowed) const;
        KANS_EDITOR_API static std::string  Names(const PluginResolution& plugins);
        KANS_EDITOR_API static std::string  Names(const PluginResolution&                      plugins,
                                                  const std::vector<PluginModuleRegistration>& compiled);
        KANS_EDITOR_API static void         AllowForCommand();
        static bool                         AllowedForCommand();

    private:
        std::filesystem::path m_File;
        std::string           m_Key;
    };
} // namespace Kans
