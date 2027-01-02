#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Script/ScriptBuild.h"
#include "Kans3D/Script/ScriptEngine.h"

namespace Kans
{
    struct PublishedScripts
    {
        ScriptBackend                                Backend = ScriptBackend::Disabled;
        std::map<std::string, std::filesystem::path> Images;
        std::vector<std::filesystem::path>           NativeDependencies;
        std::filesystem::path                        Library, RuntimeConfig, Dotnet;
        std::string                                  Version;
        std::string                                  Report;
    };

#ifdef _WIN32
    std::string ScriptRuntimeVersion(const std::filesystem::path& sdk);
    // Empty when the local x64 toolchain is ready.
    KANS_API std::string NativeScriptIssue(const std::filesystem::path& projectRoot);
    // Scratch must be a fresh directory outside the project, retained until PackGame finishes.
    KANS_API PublishedScripts PublishScripts(const std::filesystem::path& projectRoot,
                                             const std::filesystem::path& scratch,
                                             ScriptBackend                backend  = ScriptBackend::CoreCLR,
                                             ScriptBuild::LineCallback    progress = {},
                                             ScriptBuild::Cancellation*   cancel   = nullptr);
#endif
} // namespace Kans
