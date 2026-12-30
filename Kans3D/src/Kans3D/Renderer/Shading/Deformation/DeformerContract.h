#pragma once
#include "Kans3D/Asset/Runtime/ShaderData.h"
namespace Kans
{
    inline bool ValidDeformerShader(const ShaderData& data)
    {
        if (data.Reflection.size() != 1)
            return false;
        const auto& stage = data.Reflection.front();
        if (stage.Stage != ShaderProductStage::Compute || stage.PushConstantBytes != 112 ||
            stage.WorkgroupSize != std::array<uint32_t, 3> {64, 1, 1})
            return false;
        bool output = false;
        for (const auto& binding : stage.Bindings)
        {
            if (binding.Set != 1 || binding.Binding > 4 || binding.Count != 1 ||
                binding.Kind != (binding.Binding == 4 ? ShaderBindingKind::StorageBuffer :
                                                        ShaderBindingKind::ReadOnlyStorageBuffer))
                return false;
            output |= binding.Binding == 4;
        }
        return output;
    }
    // Custom author contract: a normal KansShaderProgram compute product, local_size_x=64.
    // Copy this GLSL preamble and supply main. For i < count, write object/tangent/entity
    // displacement at dst[16*i+0..2] and object normal delta at +3..5 (zero if unused).
    // Input and rest use MeshVertexData (16 floats, position/normal/uv/color/tangent).
    // The engine applies space conversion, weight and mask after the dispatch. No atomics
    // or neighbour writes. The entity transform maps entity-local to mesh coordinates.
    inline constexpr char DeformerContract[] = R"(#version 450
layout(local_size_x=64) in;
layout(push_constant) uniform Params {
    mat4 entity;
    vec4 offsetAmount;
    vec4 shape; // radius, half length, falloff distance, weight
    uint count;
    int maskChannel;
    int space;
    int operation;
};
layout(std430,set=1,binding=0) readonly buffer InputVertices { float src[]; };
layout(std430,set=1,binding=1) readonly buffer Rest { float rest[]; };
layout(std430,set=1,binding=2) readonly buffer Neighbours { uint adj[]; };
layout(std430,set=1,binding=3) readonly buffer Scratch { float tmp[]; };
layout(std430,set=1,binding=4) writeonly buffer OutputVertices { float dst[]; };
)";
} // namespace Kans
