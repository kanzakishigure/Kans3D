#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <functional>
#include "Kans3D/Renderer/Resource/MeshKey.h"

namespace Kans
{
    class Scene;
    class Entity;
    class SpriteAsset;
    struct SpriteDeformation
    {
        Ref<const RuntimeMesh>  Geometry;
        Ref<const SkinningPose> Pose;
        glm::vec3               Point(uint32_t index) const;
        KANS_API Bounds         WorldBounds(const glm::mat4& transform) const;
        KANS_API Bounds         ConservativeBounds() const;
        void                    Outline(const glm::mat4&                                 transform,
                                        glm::ivec2                                       extent,
                                        const std::function<bool(glm::ivec2)>&           solid,
                                        const std::function<void(glm::vec2, glm::vec2)>& emit) const;
    };
    void                         BatchSpriteFigures(struct RenderView& view);
    KANS_API Ref<const SpriteDeformation> BindSprite(const Scene&, Entity, const SpriteAsset&);
    KANS_API glm::mat4 SpriteRigTransform(const glm::mat4& world, bool flipX, bool flipY);
} // namespace Kans
