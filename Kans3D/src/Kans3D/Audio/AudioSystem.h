#pragma once
#include "Kans3D/Core/Base/Api.h"

#include "Kans3D/Audio/AudioEngine.h"

namespace Kans
{
    class AssetManager;
    class ProjectConfig;
    struct ProductChangeSet;

    class AudioSystem
    {
    public:
        [[nodiscard]] static std::optional<std::string> Init(const AudioEngineConfig& config);
        static void Shutdown();
        static KANS_API AudioEngine*                    Get();
        static KANS_API void LoadProjectBusLayout(const ProjectConfig& config, AssetManager& assets);
        static KANS_API void
        ReloadProjectBusLayout(const ProjectConfig& config, AssetManager& assets, const ProductChangeSet& changes);
    };
}
