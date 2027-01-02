#pragma once
#include "Kans3D/Plugin/PluginManifest.h"
#include "Kans3D/Script/ScriptBuild.h"

namespace Kans::PluginBuild
{
    enum class Missing
    {
        None,
        SDK,
        Compiler,
        WindowsSDK,
        CMake,
        Platform
    };
    struct Tools
    {
        std::filesystem::path   SDK, Editor, VisualStudio, CMake, WindowsKits;
        bool                    Source = false;
        KANS_EDITOR_API Missing Check() const;
        KANS_EDITOR_API std::string Problem() const;
        KANS_EDITOR_API std::filesystem::path Installer() const;
        using ReadLocation = std::function<std::filesystem::path(const wchar_t*, const wchar_t*)>;
        KANS_EDITOR_API std::vector<std::string> HubCommand(ReadLocation read = {}) const;
        KANS_EDITOR_API std::filesystem::path IDE() const;
    };

    KANS_EDITOR_API Tools Detect(const EnginePaths& engine);
    KANS_EDITOR_API bool  HasSource(const DiscoveredPlugin& plugin);
    KANS_EDITOR_API std::filesystem::path Solution(const DiscoveredPlugin& plugin);
    KANS_EDITOR_API ScriptBuild::Result Run(const Tools&                         tools,
                                            const std::filesystem::path&         project,
                                            const std::vector<DiscoveredPlugin>& plugins,
                                            bool                                 generateOnly,
                                            ScriptBuild::LineCallback            output,
                                            ScriptBuild::Cancellation&           cancel);
} // namespace Kans::PluginBuild
