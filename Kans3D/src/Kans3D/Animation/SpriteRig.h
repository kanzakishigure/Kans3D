#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <iosfwd>
#include "Kans3D/Asset/Runtime/MeshData.h"
#include "AnimationData.h"

namespace Kans
{
    struct TextureData;
    struct SpriteRegion;
    bool IsSpriteSkeleton(const SkeletonData&);
    struct SpriteBone
    {
        std::string Name;
        int         Parent = -1;
        glm::vec2   Start {}, End {1, 0}; // model units in the bind pose
        int         Order = 0;
    };
    struct SpritePoint
    {
        glm::vec2      UV {};
        MeshSkinVertex Skin;
    };
    struct SpriteRig
    {
        uint64_t                 SkeletonLocal = 0;
        std::vector<SpriteBone>  Bones;
        std::string              Category;
        int                      Order = 0;
        glm::vec2                Origin {}, Size {1}; // bottom left and extent in figure space
        std::vector<SpritePoint> Points;
        std::vector<uint32_t>    Indices;
        std::map<std::string, std::map<uint32_t, glm::vec2>> Shapes;
        glm::vec2    Position(uint32_t i) const { return Origin + Size * Points[i].UV; }
        KANS_API bool                                        Valid() const;
        KANS_API SkeletonData                                Skeleton() const;
        MeshData     Geometry(AssetID skeleton) const;
        KANS_API bool Outline(const TextureData&, const SpriteRegion&, uint32_t spacing);
        KANS_API void AutoWeights();
        KANS_API bool Reparent(uint32_t joint, int parent);
        KANS_API bool Paint(uint32_t point, uint32_t bone, float value);
        KANS_API void Smooth();
        KANS_API bool Split(glm::vec2 uv);
        KANS_API bool TurnEdge(uint32_t first, uint32_t second);
    };
    KANS_API bool ResizeSpriteCut(SpriteRegion&, glm::uvec4 cut);
    void WriteSpriteRig(std::ostream&, const SpriteRig&);
    bool ReadSpriteRig(std::istream&, SpriteRegion&);
} // namespace Kans
