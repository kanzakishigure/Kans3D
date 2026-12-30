#pragma once
#include <memory>
namespace Kans
{
    struct RenderView;
    struct ViewCaster2D;
    class Entity;
    class AssetManager;
    class SpriteAsset;
    struct SpriteFits2D;
    void CollectColliderEdges(ViewCaster2D&                  caster,
                              Entity                         entity,
                              AssetManager*                  assets,
                              const SpriteAsset*             displayed,
                              std::shared_ptr<SpriteFits2D>& fits);
    void PreparePlaneLighting(RenderView& view, bool& complete);
} // namespace Kans
