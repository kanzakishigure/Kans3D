#include "kspch.h"
#include "PostSkin.h"
#include "Kans3D/Renderer/Shading/Deformation/Skinning.h"
#include <glm/gtc/quaternion.hpp>
#include <shaderc/shaderc.hpp>
#include "Kans3D/Asset/Runtime/EngineShaderText.h"
#include "Kans3D/Asset/Runtime/RuntimeShaderCache.h"
#include "Kans3D/Core/Debug/ApplicationFrameProfile.h"
#include "Kans3D/Renderer/Shading/Material/DepthNormals.h"
#include "Kans3D/Renderer/Shading/Library/ShaderLibrary.h"
#include "Kans3D/Renderer/Shading/Deformation/SkinningSource.h"
#include "Kans3D/Renderer/Shading/Library/VulkanGlslCompiler.h"
namespace Kans
{
    static std::string
    SkinningEvaluation(bool normal, bool tangent, bool smoothNormal, bool smoothNormalFallback, const char* vertex)
    {
        std::string source;
        // Palette matrices retain their A1 ABI. A tagged final matrix describes the active
        // list appended after the joints. Untagged legacy palettes have no morphs.
        source += ShaderText::Skinning_mat4_header_kans_Palette;
        source += vertex;
        source += ShaderText::Skinning_for_uint_i_i;
        // An absent stream aliases the ordinary normal, including its morph deltas.
        // Authored welded streams deliberately retain their bind-pose direction.
        if (smoothNormal && smoothNormalFallback)
            source += ShaderText::Skinning_if_kans_Deltas_key;
        if (normal)
            source += ShaderText::Skinning_if_kans_Deltas_key2;
        if (tangent)
            source += ShaderText::Skinning_if_kans_Deltas_key3;
        // Match the compute stream's storage rounding in the inline vertex path by
        // prohibiting contraction across the shared morph and position arithmetic.
        source += ShaderText::Skinning_mat4_skin_mat4_if;
        return source;
    }
    std::string
    SkinningEvaluationGLSL(bool normal, bool tangent, bool smoothNormal, bool smoothNormalFallback, bool normalLines)
    {
        return SkinningEvaluation(normal,
                                  tangent,
                                  smoothNormal,
                                  smoothNormalFallback,
                                  normalLines ? ShaderText::Skinning_uint_vertex_kans_Deltas :
                                                ShaderText::Skinning_uint_vertex_uint_gl);
    }

    glm::vec3 EvaluateSkinningPosition(glm::vec3                     position,
                                       const MeshSkinVertex&         skin,
                                       const std::vector<glm::mat4>& palette,
                                       SkinningMode                  mode,
                                       float                         blend,
                                       glm::mat3*                    basis)
    {
        glm::mat4   linear(0);
        glm::quat   real(0, 0, 0, 0), dual(0, 0, 0, 0), reference;
        const float factor = mode == SkinningMode::Linear ? 0.f :
                             mode == SkinningMode::DQS    ? 1.f :
                                                            glm::clamp(blend, 0.f, 1.f);
        bool        first  = true;
        for (unsigned i = 0; i < 4; ++i)
        {
            float w = skin.Weights[i];
            if (w == 0)
                continue;
            const auto& m = palette.at(skin.Joints[i]);
            linear += m * w;
            if (factor == 0)
            {
                first = false;
                continue;
            }
            auto q = glm::normalize(glm::quat_cast(glm::mat3(m)));
            if (first)
                reference = q;
            first = false;
            if (glm::dot(reference, q) < 0)
                w = -w;
            real += q * w;
            dual += (glm::quat(0, m[3].x, m[3].y, m[3].z) * q) * (.5f * w);
        }
        if (basis)
            *basis = first ? glm::mat3(1) : glm::mat3(linear);
        if (first)
            return position;
        glm::vec3 lbs = linear * glm::vec4(position, 1);
        if (factor == 0)
            return lbs;
        float length = glm::length(real);
        real /= length;
        if (basis)
            *basis = *basis * (1 - factor) + glm::mat3_cast(real) * factor;
        auto translation = (dual * glm::conjugate(real)) * (2.f / length);
        auto rigid       = real * position + glm::vec3(translation.x, translation.y, translation.z);
        return factor == 1 ? rigid : glm::mix(lbs, rigid, factor);
    }

#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::PostDeformation {1, [](unsigned) -> Shaders::Source {
        return {"Post skin", {}, {}, std::string(DeformerContract) + DeformerKernel};
    }};

    const Shaders::Family Shaders::SkinDeformation {SkinningKernelCount, [](unsigned index) -> Shaders::Source {
        const bool attributes = index % 3 != 0;
        return {attributes ? "Shadow skinning attributes" : "Shadow skinning positions",
                {}, {}, SkinningComputeGLSL(attributes, index % 3 == 2, index / 3)};
    }};

    std::string SkinningComputeGLSL(bool attributes, bool smoothStream, unsigned variant)
    {
        auto source = std::string(R"(#version 450
layout(local_size_x=)") +
                      std::to_string(SkinningGroupSize) + R"() in;
layout(push_constant) uniform Work { uint VertexCount; };
layout(set=1,binding=0,std430) readonly buffer RawVertices { float rawVertices[]; };
struct Influence { uvec4 Joints; vec4 Weights; };
layout(set=1,binding=1,std430) readonly buffer Influences { Influence influences[]; };
layout(set=1,binding=2,std430) readonly buffer Palette { mat4 kans_Palette[]; };
layout(set=1,binding=3,std430) readonly buffer Deltas { uint kans_Deltas[]; };
layout(set=1,binding=4,std430) readonly buffer SmoothNormals { float smoothNormals[]; };
layout(set=1,binding=5,std430) writeonly buffer Deformed { float deformed[]; };
)";
        source += SkinningMorphVectorGLSL;
        source += R"(
void writeVector(uint base, vec3 v) {
    deformed[base] = v.x;
    deformed[base+1] = v.y;
    deformed[base+2] = v.z;
}
void main() {
    uint index = gl_GlobalInvocationID.x + gl_GlobalInvocationID.y * gl_NumWorkGroups.x * gl_WorkGroupSize.x;
    if (index >= VertexCount) return;
    uint src = index * 16;
    precise vec3 p = vec3(rawVertices[src], rawVertices[src+1], rawVertices[src+2]);
    uvec4 kans_Joints = influences[index].Joints;
    vec4 kans_Weights = influences[index].Weights;
)";
        if (attributes)
        {
            source += R"(
    vec3 n = vec3(rawVertices[src+3], rawVertices[src+4], rawVertices[src+5]);
    vec4 kans_RawTangent = vec4(rawVertices[src+12], rawVertices[src+13], rawVertices[src+14], rawVertices[src+15]);
    vec3 t = kans_RawTangent.xyz;
    vec3 kans_Normal, kans_SmoothNormal;
    vec4 kans_Tangent;
)";
            source += smoothStream ?
                          "uint s=index*3; vec3 sn=vec3(smoothNormals[s],smoothNormals[s+1],smoothNormals[s+2]);\n" :
                          "vec3 sn=n;\n";
        }
        source += SkinningEvaluation(attributes, attributes, attributes, !smoothStream, "uint vertex=index;\n");
        if (variant)
        {
            source.insert(source.find("void main()"), R"(
vec4 rotation(mat3 m){
    float a=m[0][0], b=m[1][1], c=m[2][2];
    vec4 d=vec4(a-b-c,b-a-c,c-a-b,a+b+c);
    float s=max(max(d.x,d.y),max(d.z,d.w))+1;
    if(s==d.w+1) return normalize(vec4(m[1][2]-m[2][1],m[2][0]-m[0][2],m[0][1]-m[1][0],s));
    if(s==d.x+1) return normalize(vec4(s,m[1][0]+m[0][1],m[2][0]+m[0][2],m[1][2]-m[2][1]));
    if(s==d.y+1) return normalize(vec4(m[1][0]+m[0][1],s,m[2][1]+m[1][2],m[2][0]-m[0][2]));
    return normalize(vec4(m[2][0]+m[0][2],m[2][1]+m[1][2],s,m[0][1]-m[1][0]));
}
vec3 rotateDQ(vec4 q,vec3 v){return v+2*cross(q.xyz,cross(q.xyz,v)+q.w*v);}
)");
            // 2..5 are vertex RGBA, 6..9 sample the blend texture on UV0.
            if (variant >= 6)
            {
                source.insert(source.find("void main()"), "layout(set=1,binding=6) uniform sampler2D blendMask;\n");
                source += "float factor=clamp(textureLod(blendMask,vec2(rawVertices[src+6],rawVertices[src+7]),0.)[" +
                          std::to_string(variant - 6) + "],0.,1.);\n";
            }
            else
                source += variant == 1 ?
                              "float factor=1;\n" :
                              "float factor=clamp(rawVertices[src+" + std::to_string(variant + 6) + "],0,1);\n";
            source += R"(
if(factor>0 && dot(kans_Weights,vec4(1))>0){
    vec4 refQ=vec4(0),r=vec4(0),d=vec4(0);
    for(int j=0;j<4;++j){
        float w=kans_Weights[j];
        if(w==0) continue;
        mat4 m=kans_Palette[kans_Joints[j]];
        vec4 q=rotation(mat3(m));
        if(dot(refQ,refQ)==0) refQ=q;
        if(dot(refQ,q)<0) w=-w;
        r+=q*w;
        vec3 v=m[3].xyz;
        d+=vec4(q.w*v+cross(v,q.xyz),-dot(v,q.xyz))*(0.5*w);
    }
    d/=length(r);
    r=normalize(r);
    vec3 shift=2*(r.w*d.xyz-d.w*r.xyz+cross(r.xyz,d.xyz));
    mat4 rigid=mat4(vec4(rotateDQ(r,vec3(1,0,0)),0),vec4(rotateDQ(r,vec3(0,1,0)),0),
                    vec4(rotateDQ(r,vec3(0,0,1)),0),vec4(shift,1));
    skin=factor==1?rigid:skin*(1-factor)+rigid*factor;
    kans_DeformedPosition=(skin*vec4(p,1)).xyz;
}
)";
        }
        if (attributes)
        {
            source += ShaderText::Skinning_kans_Normal_normalize_transpose;
            source += ShaderText::Skinning_kans_SmoothNormal_normalize_transpose;
            source += ShaderText::Skinning_kans_Tangent_vec4_normalize;
            source += R"(
    uint dst = index * 13;
    writeVector(dst, kans_DeformedPosition);
    writeVector(dst+3, kans_Normal);
    writeVector(dst+6, kans_Tangent.xyz);
    deformed[dst+9] = kans_Tangent.w;
    writeVector(dst+10, kans_SmoothNormal);
)";
        }
        else
            source += "writeVector(index*3, kans_DeformedPosition);\n";
        source += "}\n";
        return source;
    }

#endif
    static std::variant<ShaderData, AssetError>
    MakeDeformedShader(const ShaderData& data, bool smoothNormalFallback, bool precomputed)
    {
        if (auto library = GetShaderLibrary())
            return LookupTransform(
                *library,
                data,
                {precomputed ? ShaderOperation::DeformedShadow : ShaderOperation::Skin, uint32_t(smoothNormalFallback)},
                "deformation");
#ifdef KANS_COOKED_PLAYER
        throw std::logic_error("A shader library is required");
#else
        try
        {
            ShaderData result  = data;
            if (!result.DebugName.empty())
                result.DebugName += precomputed          ? "/DeformedShadow" :
                                    smoothNormalFallback ? "/SkinnedNormalFallback" :
                                                           "/Skinned";
            result.DebugSources.erase(ShaderProductStage::Vertex);
            auto convert = [smoothNormalFallback, precomputed, &result](
                               ShaderProgramCode& code, std::map<ShaderProductStage, std::string>& sources) {
                for (auto& module : code.Modules)
                    if (module.Stage == ShaderProductStage::Vertex)
                    {
                        VulkanGlslCompiler compiler(module.Words);
                        bool position = false, normal = false, tangent = false, normalLines = false,
                             smoothNormal = false;
                        for (const auto& input : compiler.get_shader_resources().stage_inputs)
                        {
                            const auto location = compiler.get_decoration(input.id, spv::DecorationLocation);
                            // Engine debug-normal endpoints are indexed per triangle corner, rather than per mesh
                            // vertex.
                            if (location == 2 && compiler.get_name(input.id) == "a_End" &&
                                compiler.get_type(input.base_type_id).vecsize == 1)
                                normalLines = true;
                            if (location == 0)
                            {
                                compiler.set_name(input.id, ShaderText::Skinning_kans_Position);
                                position = true;
                            }
                            if (location == 1)
                            {
                                compiler.set_name(input.id, ShaderText::Skinning_kans_Normal);
                                normal = true;
                            }
                            if (location == 7)
                            {
                                compiler.set_name(input.id, ShaderText::Skinning_kans_SmoothNormal);
                                smoothNormal = true;
                            }
                            if (location == 4)
                            {
                                compiler.set_name(input.id, ShaderText::Skinning_kans_Tangent);
                                tangent = true;
                            }
                        }
                        if (!position)
                            throw std::runtime_error("Skinned vertex shader requires position at location 0");
                        std::string source = compiler.compile();
                        // SPIRV-Cross lowers the vertex include's private initializer into main.
                        // Keep its source at the raw input, before both morph accumulation and skinning.
                        const std::string rest = ShaderText::Skinning_kans_RestPosition_kans_Position;
                        if (const auto at = source.find(rest); at != std::string::npos)
                            source.replace(at, rest.size(), ShaderText::Skinning_kans_RestPosition_kans_RawPosition);
                        const auto main = source.find("void main()");
                        if (main == std::string::npos)
                            throw std::runtime_error("Missing shader main");
                        if (precomputed)
                            source.insert(main, "layout(location=5) in vec3 kans_RawPosition;\n");
                        else
                        {
                            auto input = [&](const char* type, const char* name, const char* raw) {
                                const std::string declaration = std::string(ShaderText::Skinning_in) + type +
                                                                ShaderText::Space + name + ShaderText::Semicolon;
                                const auto        at          = source.find(declaration);
                                if (at == std::string::npos)
                                    throw std::runtime_error("Cannot build skinning vertex prologue");
                                source.replace(at,
                                               declaration.size(),
                                               std::string(ShaderText::Skinning_in) + type + ShaderText::Space + raw +
                                                   ShaderText::EndStatement + type + ShaderText::Space + name +
                                                   ShaderText::Semicolon);
                            };
                            input(ShaderText::Vec3,
                                  ShaderText::Skinning_kans_Position,
                                  ShaderText::Skinning_kans_RawPosition);
                            if (normal)
                                input(ShaderText::Vec3,
                                      ShaderText::Skinning_kans_Normal,
                                      ShaderText::Skinning_kans_RawNormal);
                            if (smoothNormal)
                                input(ShaderText::Vec3,
                                      ShaderText::Skinning_kans_SmoothNormal,
                                      ShaderText::Skinning_kans_RawSmoothNormal);
                            if (tangent)
                                input(ShaderText::Vec4,
                                      ShaderText::Skinning_kans_Tangent,
                                      ShaderText::Skinning_kans_RawTangent);
                            source.replace(source.find("void main()"), 11, ShaderText::Skinning_void_kans_MaterialMain);
                            source += ShaderText::Skinning_layout_location_in_uvec4;
                            source += SkinningMorphVectorGLSL;
                            source += ShaderText::Skinning_void_main_vec3_p;
                            if (smoothNormal)
                                source += ShaderText::Skinning_vec3_sn_kans_RawSmoothNormal;
                            if (normal)
                                source += ShaderText::Skinning_vec3_kans_RawNormal;
                            if (tangent)
                                source += ShaderText::Skinning_vec3_t_kans_RawTangent;
                            source += SkinningEvaluationGLSL(
                                normal, tangent, smoothNormal, smoothNormalFallback, normalLines);
                            source += ShaderText::Skinning_kans_Position_kans_DeformedPosition;
                            if (smoothNormal)
                                source += ShaderText::Skinning_kans_SmoothNormal_normalize_transpose;
                            if (normal)
                                source += ShaderText::Skinning_kans_Normal_normalize_transpose;
                            if (tangent)
                                source += ShaderText::Skinning_kans_Tangent_vec4_normalize;
                            source += ShaderText::Skinning_kans_MaterialMain;
                        }
                        sources[module.Stage] = source;
                        auto compiled =
                            CompileRuntimeShader(source, shaderc_vertex_shader, "KansSkinning.vert", result.DebugName);
                        if (compiled.Words.empty())
                            throw std::runtime_error(compiled.Error);
                        module.Words      = std::move(compiled.Words);
                        module.EntryPoint = ShaderText::Main;
                    }
            };
            convert(result.Code, result.DebugSources);
            for (auto& pass : result.Passes)
                convert(pass.Code, pass.DebugSources);
            MakeSurfacePositionInvariant(result);
            return result;
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
#endif
    }

    std::variant<ShaderData, AssetError> MakeSkinnedShader(const ShaderData& data, bool smoothNormalFallback)
    {
        return MakeDeformedShader(data, smoothNormalFallback, false);
    }

    std::variant<ShaderData, AssetError> MakeDeformedShadowShader(const ShaderData& data)
    {
        return MakeDeformedShader(data, false, true);
    }
    RenderHardware::Handle<RenderHardware::BindGroupLayout> SkinningLayout(RenderHardware::Device& device)
    {
        return device.CreateBindGroupLayout({2,
                                             {{0, RenderHardware::BindingType::ReadOnlyStorageBuffer},
                                              {1, RenderHardware::BindingType::ReadOnlyStorageBuffer}}});
    }
    void BindSkinning(RenderHardware::Device&                                        device,
                      RenderHardware::CommandList&                                   commands,
                      const RenderHardware::Handle<RenderHardware::BindGroupLayout>& layout,
                      const RenderHardware::Handle<RenderHardware::Buffer>&          palette,
                      const RenderHardware::Handle<RenderHardware::Buffer>&          morphDeltas)
    {
        if (palette)
            commands.BindGroup(device.CreateBindGroup({layout,
                                                       {{0, palette, 0, palette->GetDesc().Bytes},
                                                        {1,
                                                         morphDeltas ? morphDeltas : palette,
                                                         0,
                                                         (morphDeltas ? morphDeltas : palette)->GetDesc().Bytes}}}));
    }
    Bounds DeformedBounds(const MeshData& mesh, const SkinningPose* pose)
    {
        glm::vec3 extent(0);
        for (const auto& target : mesh.MorphTargets)
        {
            float weight = target.DefaultWeight;
            if (pose)
                for (size_t k = 0; k < pose->ShapeKeys.size() && k < pose->MorphWeights.size(); ++k)
                    if (pose->ShapeKeys[k].Name == target.Name)
                    {
                        weight = pose->MorphWeights[k];
                        break;
                    }
            extent +=
                glm::max(glm::abs(target.PositionBounds.Min), glm::abs(target.PositionBounds.Max)) * std::abs(weight);
        }
        if (mesh.Skin.empty() || !pose)
        {
            auto result = mesh.LocalBounds;
            result.Min -= extent;
            result.Max += extent;
            return result;
        }
        Bounds result;
        for (size_t j = 0; j < mesh.JointBounds.size() && j < pose->Palette.size(); ++j)
        {
            if (!mesh.JointBounds[j].IsValid())
                continue;
            auto       box    = mesh.JointBounds[j].Transformed(pose->Palette[j]);
            const auto matrix = glm::mat3(pose->Palette[j] * mesh.SkinBindTransform);
            const auto e =
                glm::abs(matrix[0]) * extent.x + glm::abs(matrix[1]) * extent.y + glm::abs(matrix[2]) * extent.z;
            box.Min -= e;
            box.Max += e;
            result.Expand(box);
        }
        return result;
    }
    Bounds SkinnedBounds(const std::vector<Bounds>& boxes, const SkinningPose& pose)
    {
        Bounds bounds;
        for (size_t j = 0; j < boxes.size() && j < pose.Palette.size(); ++j)
            if (boxes[j].IsValid())
                bounds.Expand(boxes[j].Transformed(pose.Palette[j]));
        return bounds; // A convex weighted vertex lies inside the union AABB of all influenced transformed boxes.
    }
} // namespace Kans
