#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Deformer.h"
#include "Kans3D/Animation/AnimationData.h"
#include "Kans3D/Asset/Runtime/MeshData.h"
#include "Kans3D/Asset/Runtime/ShaderData.h"
#include "Kans3D/Core/Math/Bounds.h"
#include "Kans3D/RHI/RHI.h"
namespace Kans
{
    // Evaluate a canonical (bind transform and shape keys already applied) vertex.
    // DQS uses rigid transforms only. Use Linear for non-uniform scale, shear or reflections.
    KANS_API glm::vec3 EvaluateSkinningPosition(glm::vec3                     position,
                                                const MeshSkinVertex&         skin,
                                                const std::vector<glm::mat4>& palette,
                                                SkinningMode                  mode  = SkinningMode::Linear,
                                                float                         blend = 1,
                                                glm::mat3*                    basis = nullptr);
    struct SkinningPose
    {
        std::vector<glm::mat4> Palette;
        uint64_t               Version = 0;
        std::vector<ShapeKey>  ShapeKeys;
        std::vector<float>     MorphWeights;
    };
    // Material vertex inputs at locations 0/1/4/7 are transformed before the original main.
    // The static shader's bytecode is untouched. Set 2/binding 0 is a readonly mat4 palette SSBO;
    // Binding 1 stores sparse integer indices and packed float position/optional normal/tangent streams. A tagged
    // final palette matrix describes the active (weight, target) records; morphs run before skinning.
    // skin stream locations 5/6 are uvec4 joints/vec4 weights. There is no fixed palette length.
    // Shared morph accumulation and weighted skin matrix, operating on p/n/t/sn and kans_* inputs.
    std::string                          SkinningEvaluationGLSL(bool normal               = false,
                                                                bool tangent              = false,
                                                                bool smoothNormal         = false,
                                                                bool smoothNormalFallback = false,
                                                                bool normalLines          = false);
    std::variant<ShaderData, AssetError> MakeSkinnedShader(const ShaderData&, bool smoothNormalFallback = false);
    std::variant<ShaderData, AssetError> MakeDeformedShadowShader(const ShaderData&);
    std::string                          SkinningComputeGLSL(bool attributes, bool smoothStream, unsigned variant = 0);
    inline constexpr uint32_t            PositionStride    = 3 * sizeof(float);
    inline constexpr uint32_t            DeformedStride    = 13 * sizeof(float);
    inline constexpr uint32_t            SkinningGroupSize = 64;
    RenderHardware::Handle<RenderHardware::BindGroupLayout> SkinningLayout(RenderHardware::Device&);
    void   BindSkinning(RenderHardware::Device&,
                        RenderHardware::CommandList&,
                        const RenderHardware::Handle<RenderHardware::BindGroupLayout>&,
                        const RenderHardware::Handle<RenderHardware::Buffer>&,
                        const RenderHardware::Handle<RenderHardware::Buffer>& morphDeltas = {});
    Bounds DeformedBounds(const MeshData&, const SkinningPose* pose = nullptr);
    Bounds SkinnedBounds(const std::vector<Bounds>& jointBounds, const SkinningPose&);
} // namespace Kans
