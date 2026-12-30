#include "kspch.h"
#include "MeshInstances.h"
#include <spirv-tools/libspirv.h>
#include <spirv_cross/spirv_cross.hpp>
#include "Kans3D/Asset/Runtime/ShaderData.h"
#include "Kans3D/Renderer/Shading/Library/ShaderLibrary.h"

namespace Kans
{
    void AddInstanceMatrixInput(RenderHardware::PipelineDesc& desc)
    {
        using namespace RenderHardware;
        desc.VertexBindings.push_back({3, sizeof(InstanceMatrices), true});
        for (uint32_t i = 0; i < 8; ++i)
            desc.Attributes.push_back({8 + i, 3, i * 16, VertexFormat::Float4});
    }

    namespace
    {
        void Emit(std::vector<uint32_t>& dest, spv::Op op, std::initializer_list<uint32_t> operands)
        {
            dest.push_back(uint32_t(operands.size() + 1) << 16 | uint32_t(op));
            dest.insert(dest.end(), operands.begin(), operands.end());
        }

        bool PatchInstances(ShaderModuleCode& module)
        {
            spirv_cross::Compiler reflect(module.Words);
            const auto            resources = reflect.get_shader_resources();
            uint32_t              object = 0, objectType = 0;
            for (const auto& resource : resources.uniform_buffers)
                if (reflect.get_decoration(resource.id, spv::DecorationDescriptorSet) == 0 &&
                    reflect.get_decoration(resource.id, spv::DecorationBinding) == 1)
                {
                    object     = resource.id;
                    objectType = resource.base_type_id;
                    break;
                }

            if (module.Stage == ShaderProductStage::Fragment)
            {
                if (object)
                    for (const auto& member : reflect.get_active_buffer_ranges(object))
                        if (member.index < 2)
                            return false;
                return true;
            }

            for (const auto& input : resources.stage_inputs)
                if (reflect.get_decoration(input.id, spv::DecorationLocation) >= 8)
                    return false;
            for (const auto& input : resources.builtin_inputs)
                // The generated mesh vertex deliberately forwards the draw-local instance
                // index. Legacy programs may use it to index their own data, so keep the
                // conservative fallback unless the surface ABI is present.
                if (input.builtin == spv::BuiltInInstanceIndex &&
                    std::none_of(resources.stage_outputs.begin(), resources.stage_outputs.end(),
                        [&](const auto& output) {
                            return output.name == "kans_SurfaceInstance" &&
                                   reflect.get_decoration(output.id, spv::DecorationLocation) == 10;
                        }))
                    return false;
            if (!object)
                return true;

            // Reject vertex modules that alias the whole uniform block. The supported
            // instructions use it directly as the base of a member access chain.
            auto       context = spvContextCreate(SPV_ENV_VULKAN_1_2);
            const auto parsed  = spvBinaryParse(
                context,
                &object,
                module.Words.data(),
                module.Words.size(),
                nullptr,
                [](void* user, const spv_parsed_instruction_t* inst) -> spv_result_t {
                    const auto target = *static_cast<const uint32_t*>(user);
                    switch (inst->opcode)
                    {
                        case spv::OpName:
                        case spv::OpDecorate:
                        case spv::OpEntryPoint:
                        case spv::OpVariable:
                            return SPV_SUCCESS;
                        default:
                            break;
                    }
                    for (uint16_t i = 0; i < inst->num_operands; ++i)
                    {
                        const auto& operand = inst->operands[i];
                        if (operand.type != SPV_OPERAND_TYPE_ID || inst->words[operand.offset] != target)
                            continue;
                        if ((inst->opcode != spv::OpAccessChain && inst->opcode != spv::OpInBoundsAccessChain) ||
                            operand.offset != 3 || inst->num_words < 5)
                            return SPV_ERROR_INVALID_BINARY;
                    }
                    return SPV_SUCCESS;
                },
                nullptr);
            spvContextDestroy(context);
            if (parsed != SPV_SUCCESS)
                return false;

            const auto& type = reflect.get_type(objectType);
            if (type.member_types.size() < 2 || type.member_types[0] != type.member_types[1])
                return false;
            for (uint32_t member = 0; member < 2; ++member)
                if (reflect.has_member_decoration(objectType, member, spv::DecorationRowMajor) ||
                    reflect.type_struct_member_matrix_stride(type, member) != sizeof(glm::vec4))
                    return false;
            const auto  matrix     = uint32_t(type.member_types[0]);
            const auto& matrixType = reflect.get_type(matrix);
            if (matrixType.basetype != spirv_cross::SPIRType::Float || matrixType.width != 32 ||
                matrixType.vecsize != 4 || matrixType.columns != 4)
                return false;

            auto&                                  words = module.Words.Edit();
            std::unordered_map<uint32_t, uint32_t> constants, pointees, inputPointers;
            size_t                                 types = words.size(), functions = words.size();
            uint32_t                               unsignedType = 0;
            for (size_t at = 5; at < words.size(); at += words[at] >> 16)
            {
                const auto op = spv::Op(words[at] & 0xffff);
                if (op >= spv::OpTypeVoid && op <= spv::OpTypeForwardPointer)
                    types = (std::min)(types, at);
                if (op == spv::OpTypeInt && words[at + 2] == 32 && !words[at + 3])
                    unsignedType = words[at + 1];
                if (op == spv::OpConstant && words[at] >> 16 == 4)
                    constants.emplace(words[at + 2], words[at + 3]);
                if (op == spv::OpTypePointer)
                {
                    pointees.emplace(words[at + 1], words[at + 3]);
                    if (words[at + 2] == spv::StorageClassInput)
                        inputPointers.emplace(words[at + 3], words[at + 1]);
                }
                if (op == spv::OpFunction)
                {
                    functions = at;
                    break;
                }
            }

            // A one-element array preserves the original access-chain shape and
            // result IDs, including expressions that read only one column or lane.
            auto                  id = words[3];
            std::vector<uint32_t> declarations, decorations;
            if (!unsignedType)
            {
                unsignedType = id++;
                Emit(declarations, spv::OpTypeInt, {unsignedType, 32, 0});
            }
            const auto zero = id++, one = id++, array = id++, arrayPointer = id++;
            Emit(declarations, spv::OpConstant, {unsignedType, zero, 0});
            Emit(declarations, spv::OpConstant, {unsignedType, one, 1});
            Emit(declarations, spv::OpTypeArray, {array, matrix, one});
            Emit(declarations, spv::OpTypePointer, {arrayPointer, spv::StorageClassInput, array});
            const std::array<uint32_t, 2> instance {id++, id++};
            for (uint32_t i = 0; i < instance.size(); ++i)
            {
                Emit(declarations, spv::OpVariable, {arrayPointer, instance[i], spv::StorageClassInput});
                Emit(decorations, spv::OpDecorate, {instance[i], spv::DecorationLocation, 8 + i * 4});
            }

            std::unordered_set<uint32_t> rewritten;
            for (size_t at = functions; at < words.size(); at += words[at] >> 16)
            {
                const auto op = spv::Op(words[at] & 0xffff);
                if (op != spv::OpAccessChain && op != spv::OpInBoundsAccessChain)
                    continue;
                if (words[at + 3] == object)
                {
                    const auto member = constants.find(words[at + 4]);
                    if (member == constants.end())
                        return false;
                    if (member->second >= instance.size())
                        continue;
                    words[at + 3] = instance[member->second];
                    words[at + 4] = zero;
                }
                else if (!rewritten.count(words[at + 3]))
                    continue;
                const auto pointee             = pointees.at(words[at + 1]);
                const auto [pointer, inserted] = inputPointers.try_emplace(pointee, id);
                if (inserted)
                    Emit(declarations, spv::OpTypePointer, {id++, spv::StorageClassInput, pointee});
                words[at + 1] = pointer->second;
                rewritten.insert(words[at + 2]);
            }
            if (rewritten.empty())
                return true;

            words[3] = id;
            words.insert(words.begin() + functions, declarations.begin(), declarations.end());
            words.insert(words.begin() + types, decorations.begin(), decorations.end());
            for (size_t at = 5; at < types; at += words[at] >> 16)
                if (spv::Op(words[at] & 0xffff) == spv::OpEntryPoint)
                {
                    const auto end = at + (words[at] >> 16);
                    words[at] += uint32_t(instance.size()) << 16;
                    words.insert(words.begin() + end, instance.begin(), instance.end());
                    break;
                }
            return true;
        }
    } // namespace

    bool PatchInstanceModule(ShaderModuleCode& module) { return PatchInstances(module); }

    RenderHardware::Handle<RenderHardware::Shader> MakeInstancedMaterialProgram(RenderHardware::Device&       device,
                                                                                const RenderHardware::Shader& source)
    {
        const auto* code = source.GetProgramCode();
        if (!code)
            return {};
        try
        {
            ShaderData product;
            product.Code      = *code;
            product.DebugName = source.DebugName + "/Instances";
            for (auto& module : product.Code.Modules)
                if (auto library = GetShaderLibrary(); library && module.Stage == ShaderProductStage::Vertex)
                {
                    const ShaderProgramCode input {{module}};
                    if (library->Find(ShaderVariantKey(input, {ShaderOperation::Instances, 1})))
                        return {}; // The authored vertex cannot be instanced.
                    const auto key = ShaderVariantKey(input, {ShaderOperation::Instances});
                    module         = LookupShader(*library, key, source.DebugName, "instances").Code.Modules.at(0);
                }
                else if (!PatchInstanceModule(module))
                    return {};
            return device.CreateShader(product);
        }
        catch (const std::invalid_argument&)
        {
            // Unrecognized pointer uses and shader interfaces use the original draw path.
            return {};
        }
    }
} // namespace Kans
