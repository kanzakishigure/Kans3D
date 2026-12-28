#pragma once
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
        static ExportProtection Access(const std::filesystem::path& project,
                                       Action                       action    = Action::Inspect,
                                       const std::filesystem::path& backup    = {},
                                       const std::string&           password  = {},
                                       bool                         confirmed = false);
    };
} // namespace Kans
#endif