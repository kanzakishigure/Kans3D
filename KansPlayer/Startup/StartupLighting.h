#pragma once
#include "Kans3D/Core/WindowStartup.h"
#include "Kans3D/Project/GamePackage.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Renderer/View/RenderWorld.h"

namespace Kans::Player
{
    inline Ref<EnvironmentLighting> PrepareStartupLighting(const RenderWorld&              world,
                                                           Renderer&                       renderer,
                                                           std::filesystem::path&          source,
                                                           Window*                         window,
                                                           StartupTask<EnvironmentPixels>* pending)
    {
        // Keep the selected source through the last poll and into PlayerView.
        if (!pending || !pending->Pending())
        {
            source        = world.EnvironmentPath;
            bool useScene = pending != nullptr;
#ifdef _WIN32
            useScene = useScene || GamePackage::Active();
#endif
            if (useScene && world.Environment)
            {
                const auto& map = world.Environment->Map;
                source          = map.empty() ? std::filesystem::path {} : world.EnvironmentRoot / map;
            }
        }
        return source.empty() ? CreateRef<EnvironmentLighting>() :
                                renderer.PrepareEnvironment(source, {}, false, window, pending);
    }
} // namespace Kans::Player
