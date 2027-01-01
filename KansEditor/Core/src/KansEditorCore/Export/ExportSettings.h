#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <array>
#include "Kans3D/Project/ProjectFile.h"
#include "Kans3D/Project/ScriptPublish.h"
#include "Kans3D/Project/SplashSettings.h"

namespace Kans
{
    struct ExportSettings
    {
        std::string           Name, Version = "1.0.0";
        std::filesystem::path Icon, StartupScene;
        ScriptBackend         Scripts     = ScriptBackend::CoreCLR;
        bool                  Development = false, Encrypt = true, RunInBackground = true;

        SplashSettings Splash;

        static KANS_EDITOR_API ExportSettings Load(const std::filesystem::path& root, const ProjectFile& project);
        KANS_EDITOR_API void                  Save(const std::filesystem::path& root) const;
        std::array<uint16_t, 4> VersionNumbers() const;
        KANS_EDITOR_API void                  Validate() const;
    };
} // namespace Kans
