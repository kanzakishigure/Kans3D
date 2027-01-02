#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <atomic>
#include "Kans3D/Asset/Storage/Package.h"
#include "ExportPlan.h"
#include "ScriptPublish.h"
namespace Kans
{
#ifdef _WIN32
    inline constexpr uint32_t GameEngineVersion = 2;
    class PipelineLibrary;
    struct GamePackage
    {
        std::shared_ptr<std::atomic<uint64_t>>       ShaderBytes = std::make_shared<std::atomic<uint64_t>>(0);
        bool                                         Development = false;
        PackageReader                                Reader;
        ProjectFile                                  Settings;
        PluginResolution                             Plugins;
        std::unordered_map<SourceAssetID, AssetPath> Models;
        std::map<AssetID, std::string>               ScriptPaths;
        std::map<std::string, PackageBytes>          Assemblies;
        ScriptBackend                                Backend = ScriptBackend::Disabled;
        std::string                                  ShaderIdentity;
        KANS_API std::shared_ptr<PipelineLibrary> LoadShaders() const;
        static KANS_API                           Ref<GamePackage>
                        Open(const std::filesystem::path& file, const PackageKey& key, bool development);
        static KANS_API Ref<const GamePackage> Active();
        static KANS_API void                   Activate(Ref<const GamePackage> package);
    };
    class ExportKeys;
    class ShaderCook;
    struct GameInputs
    {
        std::filesystem::path Resources, Fonts;
        PublishedScripts      Scripts;
        const ExportKeys*     Keys    = nullptr;
        const ShaderCook*     Shaders = nullptr;
    };
    KANS_API PackageKey PackGame(const std::filesystem::path& destination,
                                 const Project&               project,
                                 ProjectFile                  settings,
                                 const ExportPlan&            plan,
                                 const GameInputs&            inputs,
                                 const PackageOptions&        options = {});
#endif
} // namespace Kans
