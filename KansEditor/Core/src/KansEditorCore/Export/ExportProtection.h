#pragma once
#include "Kans3D/Core/Base/Api.h"
#ifdef _WIN32
#include <filesystem>
#include <string>
namespace Kans
{
    struct ExportProtection
    {
        enum class Action
        {
            Inspect,
            Backup,
            Import,
            Replace
        };
        std::string             ID;
        bool                    Ready = false;
        static KANS_EDITOR_API ExportProtection Access(const std::filesystem::path& project,
                                                       Action                       action    = Action::Inspect,
                                                       const std::filesystem::path& backup    = {},
                                                       const std::string&           password  = {},
                                                       bool                         confirmed = false);
    };
} // namespace Kans
#endif