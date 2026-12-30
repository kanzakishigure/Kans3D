#pragma once
#include <array>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include "Kans3D/Asset/Asset.h"

namespace Kans
{
    struct SpriteRig;
    struct RuntimeMesh;
    struct SpriteRegion
    {
        uint64_t    Local = 0;
        std::string Name;
        glm::uvec4  Rect {0};     // left, top, width, height in pixels
        glm::vec2   Pivot {0.5f}; // normalized from bottom left
        glm::vec4   Border {0};
        bool        Removed = false;
        glm::uvec4  Cut {0}; // original cell when the rectangle was moved by hand
        Ref<const SpriteRig> Rig;
    };

    class SpriteAsset final : public Asset
    {
    public:
        static AssetType GetStaticType() { return AssetType::Sprite; }
        AssetType        GetAssetType() const override { return GetStaticType(); }
        AssetID          Texture;
        std::array<AssetID, 3> Maps {}; // Normal, light mask, emission. Same UV as Texture.
        SpriteRegion     Region;
        Ref<const RuntimeMesh> Geometry;
        glm::uvec2       Picture {0};
        float            PixelsPerUnit = 100;
        glm::vec2        Size() const { return glm::vec2(Region.Rect.z, Region.Rect.w) / PixelsPerUnit; }
        glm::mat4        Transform(const glm::mat4& world, bool flipX, bool flipY) const
        {
            return Transform(world, flipX, flipY, Size());
        }
        glm::mat4 Transform(const glm::mat4& world, bool flipX, bool flipY, glm::vec2 size) const
        {
            auto center = size * (glm::vec2(.5f) - Region.Pivot) * glm::vec2(flipX ? -1 : 1, flipY ? -1 : 1);
            return glm::scale(glm::translate(world, glm::vec3(center, 0)), glm::vec3(size, 1));
        }
        glm::vec4 UV() const
        {
            auto r = Region.Rect;
            // Texture upload makes v=0 the bottom row, even for top-down source pictures.
            return glm::vec4(r.x, Picture.y - r.y - r.w, r.x + r.z, Picture.y - r.y) / glm::vec4(Picture, Picture);
        }
        glm::vec2 Center(bool flipX, bool flipY) const
        {
            return Size() * (glm::vec2(0.5f) - Region.Pivot) * glm::vec2(flipX ? -1 : 1, flipY ? -1 : 1);
        }
    };
} // namespace Kans
