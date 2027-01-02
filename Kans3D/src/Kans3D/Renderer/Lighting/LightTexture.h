#pragma once
#include "Kans3D/Renderer/Resource/RenderAssetCache.h"

namespace Kans
{
    inline RenderHardware::Handle<RenderHardware::Texture>
    LightTexture(RenderAssetCache& cache, AssetID id, bool projected)
    {
        auto& assets = cache.GetAssetManager();
        // The editor can render a scene before its first import publishes the products.
        if (!id.IsRuntime() && !assets.GetRegistry()->Find(id, assets.GetTarget()) &&
            !assets.GetLoaded<TextureAsset>(id))
            return {};
        return cache.GetTextureResource(id, projected);
    }
}
