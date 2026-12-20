#pragma once
#include <optional>
#include <tuple>
#include <vector>
#include <glm/glm.hpp>
#include "Kans3D/Asset/Asset.h"
namespace Kans
{
    enum class SkinningMode
    {
        Linear,
        DQS,
        Blend
    };
    enum class DeformerType
    {
        Inflate,
        Push,
        DeltaMush,
        Custom
    };
    enum class DeformerSpace
    {
        Object,
        Tangent,
        Entity
    };
    // Channel -1 means constant one. 0..3 select vertex RGBA.
    // MeshVertexData exposes only UV0. An engaged texture slot without an asset samples zero.
    struct Deformer
    {
        DeformerType           Type    = DeformerType::Inflate;
        DeformerSpace          Space   = DeformerSpace::Object;
        bool                   Enabled = true;
        int                    Mask    = -1;
        float                  Weight = 1, Amount = .01f, Radius = .5f, HalfLength = 0, Falloff = 0;
        glm::vec3              Offset {0};
        uint64_t               Entity = 0;
        AssetID                Shader;
        std::optional<AssetID> MaskTexture;
        std::optional<bool>    RecomputeNormals;
        bool                   PoseDriver = false;
        bool                   RebuildNormals() const { return RecomputeNormals.value_or(Type == DeformerType::Push); }
        std::string            Driver; // Animator float or CA5 output name, multiplied into Weight.
        auto                   Fields() const
        {
            return std::tie(Type,
                            Space,
                            Enabled,
                            Mask,
                            Weight,
                            Amount,
                            Radius,
                            HalfLength,
                            Falloff,
                            Offset,
                            Entity,
                            Shader,
                            MaskTexture,
                            RecomputeNormals,
                            PoseDriver,
                            Driver);
        }
        bool operator==(const Deformer& b) const { return Fields() == b.Fields(); }
    };
    struct MeshDeformation
    {
        SkinningMode           Mode         = SkinningMode::Linear;
        int                    BlendChannel = 0;
        std::optional<AssetID> BlendTexture;
        std::vector<Deformer>  Stack;
        bool                   operator==(const MeshDeformation& b) const
        {
            return Mode == b.Mode && BlendChannel == b.BlendChannel && BlendTexture == b.BlendTexture &&
                   Stack == b.Stack;
        }
        bool operator!=(const MeshDeformation& b) const { return !(*this == b); }
    };
} // namespace Kans
