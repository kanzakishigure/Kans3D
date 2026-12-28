#pragma once
#include "Kans3D/Asset/Storage/Package.h"
#include "ExportPlan.h"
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
        static Ref<GamePackage>       Open(const std::filesystem::path& file, const PackageKey& key, bool development);
        static Ref<const GamePackage> Active();
        static void                   Activate(Ref<const GamePackage> package);
    };
    class ExportKeys;
    struct GameInputs
    {
        std::filesystem::path Resources, Fonts;
        // Simple assembly name to build output. The player owns only the package key.
        std::map<std::string, std::filesystem::path> Assemblies;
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
