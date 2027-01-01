#pragma once
#include "Kans3D/Core/Engine.h"

namespace Kans
{
    inline std::string EditorWindowTitle(const std::string& project)
    {
        std::string title = project + " - Kans3D Editor " + EngineVersion;
#ifdef KS_DEBUG
        const std::string build = EngineBuildId();
        if (!build.empty())
            title += " (" + build.substr(0, 8) + ")";
#endif
        return title;
    }
} // namespace Kans
