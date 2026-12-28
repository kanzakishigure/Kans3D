#pragma once
#include "Kans3D/Asset/Storage/Package.h"
#include "ExportPlan.h"
#include "ScriptPublish.h"
namespace Kans
{
#ifdef _WIN32
    struct GamePackage
    {
        PackageReader                                Reader;
        ProjectFile                                  Settings;
        PluginResolution                             Plugins;
        std::unordered_map<SourceAssetID, AssetPath> Models;
        std::map<AssetID, std::string>               ScriptPaths;
        std::map<std::string, PackageBytes>          Assemblies;
        ScriptBackend                                Backend = ScriptBackend::Disabled;
        static Ref<GamePackage>       Open(const std::filesystem::path& file, const PackageKey& key, bool development);
        static Ref<const GamePackage> Active();
        static void                   Activate(Ref<const GamePackage> package);
    };
    class ExportKeys;
    struct GameInputs
    {
        std::filesystem::path Resources, Fonts;
        PublishedScripts                             Scripts;
        const ExportKeys*                            Keys = nullptr;
    };
    PackageKey PackGame(const std::filesystem::path& destination,
                        const Project&               project,
                        ProjectFile                  settings,
                        const ExportPlan&            plan,
                        const GameInputs&            inputs,
                        const PackageOptions&        options = {});
#endif
} // namespace Kans
