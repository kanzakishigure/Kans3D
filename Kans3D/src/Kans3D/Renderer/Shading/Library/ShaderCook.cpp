#include "kspch.h"
#include "ShaderCook.h"
#include <set>
#include <spirv_cross/spirv_cross.hpp>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Loader/Loader.h"
#include "Kans3D/Asset/Product/MeshProduct.h"
#include "Kans3D/Asset/Product/TextureProduct.h"
#include "Kans3D/Asset/Product/ModelProduct.h"
#include "Kans3D/Asset/Runtime/MaterialShaderInterface.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Asset/Storage/AssetProvider.h"
#include "Kans3D/Project/ExportPlan.h"
#include "Kans3D/RHI/RayTracing.h"
#include "Kans3D/Renderer/Particles/ParticleSprite.h"
#include "Kans3D/Renderer/Shading/Material/MaterialVariants.h"
#include "Kans3D/Scene/Prefab/AuthoredPrefab.h"
#include "Kans3D/Scene/Serialization/SceneAssetReferences.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"
#include "Kans3D/Scene/Environment/VolumeProfile.h"
#include "Kans3D/VFX/VfxGpu.h"
#include "Kans3D/VFX/VfxSystemAsset.h"
#include "../../2D/CanvasPipeline.h"
#include "../../2D/UIRenderer.h"
#include "../../Camera/CameraWork.h"
#include "../../Camera/PictureYaml.h"
#include "../../Lighting/ShadowSettings.h"
#include "../../Passes/AntiAliasing.h"
#include "../../RayTracing/RayVariants.h"
#include "Kans3D/Renderer/Shading/Sources/ComputeShaders.h"
#include "Kans3D/Renderer/Shading/Material/DepthNormals.h"
#include "InternalShader.h"
#include "Kans3D/Renderer/Shading/Material/MaterialPass.h"
#include "Kans3D/Renderer/Shading/Material/MaterialPipeline.h"
#include "Kans3D/Renderer/Shading/Pipeline/MeshInstances.h"
#include "Kans3D/Renderer/Shading/RenderTextureShader.h"
#include "ShaderFamily.h"
#include "Kans3D/Renderer/Shading/Deformation/Skinning.h"
#include "Kans3D/Renderer/Shading/Pipeline/ViewPipeline.h"

namespace Kans
{
    namespace
    {
        RenderHardware::BindingType PipelineBinding(ShaderBindingKind kind)
        {
            using Type = RenderHardware::BindingType;
            switch (kind)
            {
                case ShaderBindingKind::UniformBuffer:
                    return Type::UniformBuffer;
                case ShaderBindingKind::CombinedImageSampler:
                    return Type::CombinedTextureSampler;
                case ShaderBindingKind::StorageBuffer:
                    return Type::StorageBuffer;
                case ShaderBindingKind::ReadOnlyStorageBuffer:
                    return Type::ReadOnlyStorageBuffer;
                case ShaderBindingKind::StorageImage:
                    return Type::StorageTexture;
                case ShaderBindingKind::SampledImage:
                    return Type::SampledTexture;
                case ShaderBindingKind::Sampler:
                    return Type::Sampler;
                case ShaderBindingKind::AccelerationStructure:
                    return Type::AccelerationStructure;
            }
            throw std::invalid_argument("Unknown shader binding");
        }

        PipelineRecipe ComputePipelineRecipe(const std::string& key, const ShaderProgramCode& code)
        {
            auto reflection = InspectShaderProgram(code);
            if (auto error = std::get_if<AssetError>(&reflection))
                throw std::runtime_error(error->Message);
            const auto&    stage = std::get<std::vector<ShaderStageReflection>>(reflection).front();
            PipelineRecipe recipe;
            recipe.Program   = key;
            recipe.Kind      = PipelineKind::Compute;
            recipe.PushBytes = stage.PushConstantBytes;
            std::map<uint32_t, RenderHardware::BindGroupLayoutDesc> groups;
            for (const auto& binding : stage.Bindings)
            {
                auto& group      = groups[binding.Set];
                group.Group      = binding.Set;
                const auto count = !binding.Count ? UINT32_MAX : binding.Count > 1 ? binding.Count : 0u;
                group.Entries.push_back({binding.Binding, PipelineBinding(binding.Kind), count});
                recipe.Bindless |= count != 0;
                recipe.RayQuery |= binding.Kind == ShaderBindingKind::AccelerationStructure;
            }
            for (auto& item : groups)
                recipe.Layouts.push_back(std::move(item.second));
            return recipe;
        }
        PipelineRecipe RayLayout(const ShaderProgramCode& generation, bool textures)
        {
            using Binding = RenderHardware::BindingType;
            spirv_cross::Compiler compiler(generation.Modules.front().Words);
            const auto            resources = compiler.get_shader_resources();
            PipelineRecipe        recipe;
            recipe.Kind     = PipelineKind::Ray;
            recipe.Bindless = textures;
            recipe.Layouts.emplace_back();
            auto append = [&](const auto& list, Binding type) {
                for (const auto& resource : list)
                {
                    if (compiler.get_decoration(resource.id, spv::DecorationDescriptorSet) != 0)
                        continue;
                    const auto access =
                        type == Binding::StorageBuffer &&
                                compiler.get_buffer_block_flags(resource.id).get(spv::DecorationNonWritable) ?
                            Binding::ReadOnlyStorageBuffer :
                            type;
                    recipe.Layouts.front().Entries.push_back(
                        {compiler.get_decoration(resource.id, spv::DecorationBinding), access});
                }
            };
            append(resources.uniform_buffers, Binding::UniformBuffer);
            append(resources.storage_buffers, Binding::StorageBuffer);
            append(resources.sampled_images, Binding::CombinedTextureSampler);
            append(resources.storage_images, Binding::StorageTexture);
            append(resources.acceleration_structures, Binding::AccelerationStructure);
            for (const auto& block : resources.push_constant_buffers)
                recipe.PushBytes = uint32_t(compiler.get_declared_struct_size(compiler.get_type(block.base_type_id)));
            if (textures)
                recipe.Layouts.push_back(
                    {1, {{0, Binding::ReadOnlyStorageBuffer}, {1, Binding::CombinedTextureSampler, UINT32_MAX}}});
            return recipe;
        }

        PipelineRecipe GraphicsRecipe(const ShaderCook& cook, const std::string& key, bool material)
        {
            PipelineRecipe recipe;
            recipe.Program  = key;
            auto reflection = InspectShaderProgram(*cook.Library.Find(key));
            if (auto error = std::get_if<AssetError>(&reflection))
                throw std::runtime_error(error->Message);
            recipe.Layouts.resize(material ? 2 : 1);
            std::set<std::pair<uint32_t, uint32_t>> slots;
            for (const auto& stage : std::get<std::vector<ShaderStageReflection>>(reflection))
            {
                if (stage.PushConstantBytes > recipe.PushBytes)
                    recipe.PushBytes = stage.PushConstantBytes;
                for (const auto& binding : stage.Bindings)
                    if (slots.emplace(binding.Set, binding.Binding).second)
                    {
                        auto& group = recipe.Layouts.at(binding.Set);
                        group.Group = binding.Set;
                        const bool optional = material && !binding.Set &&
                                              binding.Binding >= uint32_t(EngineBinding::VolumeTextures) &&
                                              binding.Binding < uint32_t(EngineBinding::ShadowMask);
                        group.Entries.push_back({binding.Binding, PipelineBinding(binding.Kind), 0, optional});
                    }
            }
            if (!material && slots.empty())
                recipe.Layouts.clear();
            if (material)
                recipe.Layouts[1].Group = 1;
            return recipe;
        }

        std::vector<PipelineRecipe> MeshShapes(const ShaderLibrary& library,
                                               PipelineRecipe       recipe,
                                               bool                 instances,
                                               bool                 skin,
                                               bool                 particle = false,
                                               bool                 scatter  = false,
                                               bool                 secondUV = false)
        {
            using namespace RenderHardware;
            const auto&   code = *library.Find(recipe.Program);
            const GpuMesh mesh;
            if (!particle && recipe.Graphics.VertexBindings.empty())
            {
                recipe.Graphics.VertexBindings = mesh.VertexBindings;
                recipe.Graphics.Attributes     = mesh.Attributes;
            }
            if (scatter)
                recipe.Layouts[0].Entries.push_back({EngineBindingCount, BindingType::CombinedTextureSampler});
            std::vector<PipelineRecipe> shapes {recipe};
            if (!particle && !scatter && !recipe.Bindless)
            {
                if (instances)
                    for (const auto& module : code.Modules)
                        if (module.Stage == ShaderProductStage::Vertex)
                        {
                            auto batch   = recipe;
                            batch.Vertex = ShaderVariantKey({{module}}, {ShaderOperation::Instances});
                            if (library.Find(batch.Vertex))
                            {
                                AddInstanceMatrixInput(batch.Graphics);
                                shapes.push_back(std::move(batch));
                            }
                        }
                if (skin)
                {
                    auto animated   = recipe;
                    animated.Vertex = ShaderVariantKey(code, {ShaderOperation::Skin});
                    if (library.Find(animated.Vertex))
                    {
                        animated.Layouts.push_back(
                            {2, {{0, BindingType::ReadOnlyStorageBuffer}, {1, BindingType::ReadOnlyStorageBuffer}}});
                        animated.Graphics.VertexBindings.push_back({1, 32, false});
                        animated.Graphics.Attributes.push_back({5, 1, 0, VertexFormat::Uint4});
                        animated.Graphics.Attributes.push_back({6, 1, 16, VertexFormat::Float4});
                        shapes.push_back(std::move(animated));
                    }
                }
            }
            if (secondUV && !particle)
                for (size_t i = 0, count = shapes.size(); i < count; ++i)
                {
                    auto uv = shapes[i];
                    auto& desc = uv.Graphics;
                    if (std::any_of(desc.VertexBindings.begin(), desc.VertexBindings.end(),
                                    [](const auto& b) { return b.Slot == 1; }))
                        continue;
                    desc.VertexBindings.insert(desc.VertexBindings.begin() + 1, {1, sizeof(glm::vec2), false});
                    desc.Attributes.insert(desc.Attributes.begin() + mesh.Attributes.size(), {6, 1, 0, VertexFormat::Float2});
                    shapes.push_back(std::move(uv));
                }
            // Location 7 is supplied by the mesh or aliases its authored normal.
            if (!particle && !scatter && !recipe.Bindless)
            {
                auto inspected = InspectShaderProgram(code);
                if (auto error = std::get_if<AssetError>(&inspected))
                    throw std::runtime_error(error->Message);
                for (const auto& stage : std::get<std::vector<ShaderStageReflection>>(inspected))
                    if (stage.Stage == ShaderProductStage::Vertex &&
                        std::any_of(stage.Inputs.begin(), stage.Inputs.end(), [](const auto& i) { return i.Location == 7; }))
                        for (size_t i = 0, count = shapes.size(); i < count; ++i)
                        {
                            auto stream = shapes[i];
                            stream.Graphics.VertexBindings.push_back({2, 12, false});
                            stream.Graphics.Attributes.push_back({7, 2, 0, VertexFormat::Float3});
                            auto& alias = shapes[i];
                            alias.Graphics.Attributes.push_back({7, 0, 12, VertexFormat::Float3});
                            if (alias.Layouts.size() > recipe.Layouts.size())
                                alias.Vertex = ShaderVariantKey(code, {ShaderOperation::Skin, 1});
                            shapes.push_back(std::move(stream));
                        }
            }
            return shapes;
        }

        void
        FullscreenPipelines(ShaderCook& cook, const std::string& key, const Shaders::Family& family, unsigned index)
        {
            using namespace RenderHardware;
            using namespace Shaders;
            const auto texture = BindingType::CombinedTextureSampler;
            const auto uniform = BindingType::UniformBuffer;
            if (&family == &Cookie)
            {
                auto recipe = GraphicsRecipe(cook, key, false);
                recipe.Graphics.ColorFormats = {Format::RGBA8Unorm};
                recipe.Graphics.Rasterizer.Cull = CullMode::None;
                recipe.Graphics.Blends.resize(1);
                cook.Pipelines.Add(std::move(recipe), cook.Library);
                return;
            }
            if (&family == &CameraPicture)
            {
                PipelineRecipe recipe;
                recipe.Program = key;
                recipe.Layouts = {{0, {{0, texture}, {1, texture}}}};
                if (index == 7)
                {
                    for (auto clear : {CameraClear::Colour, CameraClear::Depth, CameraClear::Nothing})
                        for (bool depth : {false, true})
                        {
                            if (!depth && clear != CameraClear::Depth)
                                continue;
                            recipe.Graphics = {};
                            ConfigureCameraPicture(recipe.Graphics, Format::RGBA8Unorm, depth, clear, false);
                            cook.Pipelines.Add(recipe, cook.Library);
                        }
                    return;
                }
                if (index == 6)
                {
                    recipe.Layouts.front().Entries.pop_back();
                    for (auto count : {2u, 4u, 8u})
                        if (cook.UsesSamples(count))
                        {
                            ConfigureCameraDepth(recipe.Graphics, count);
                            cook.Pipelines.Add(recipe, cook.Library);
                        }
                    return;
                }
                for (auto format : {Format::RGBA8Unorm, Format::RGBA8Srgb, Format::RGBA16Float})
                    for (bool depth : {false, true})
                        for (auto clear : {CameraClear::Colour, CameraClear::Depth, CameraClear::Nothing})
                        {
                            const bool erase = index == 4 || index == 5;
                            if ((depth && CameraTextureOutput(format)) || (!depth && erase) ||
                                CameraVariant(clear, format, erase) != index)
                                continue;
                            recipe.Graphics = {};
                            ConfigureCameraPicture(recipe.Graphics, format, depth, clear, erase);
                            cook.Pipelines.Add(recipe, cook.Library);
                        }
                return;
            }
            if (&family == &Environment)
            {
                for (bool depth : {false, true})
                {
                    if (!depth && index != 3)
                        continue;
                    PipelineRecipe recipe;
                    recipe.Program = key;
                    recipe.Layouts = {{0, {{0, uniform}}}};
                    if (index != 3)
                        recipe.Layouts.front().Entries.push_back({1, texture});
                    ConfigureEnvironment(recipe.Graphics, index != 3, depth);
                    cook.Pipelines.Add(recipe, cook.Library);
                }
                return;
            }
            if (&family == &TemporalView || &family == &DisplayDepth || &family == &DisplayStencil)
            {
                PipelineRecipe recipe;
                recipe.Program       = key;
                recipe.Layouts       = {{0, {{0, uniform}, {1, texture}}}};
                auto& desc           = recipe.Graphics;
                desc.Rasterizer.Cull = CullMode::None;
                if (&family == &TemporalView)
                {
                    desc.ColorFormats = {index ? Format::RGBA8Unorm : Format::RG16Float};
                    desc.Blends.resize(1);
                }
                else
                    ConfigureDisplayDepth(desc, Format::Depth24Stencil8, &family == &DisplayStencil);
                cook.Pipelines.Add(recipe, cook.Library);
                return;
            }
            if (&family == &Beam || &family == &FogBackground || &family == &HalfEffects)
            {
                for (auto samples : {1u, 2u, 4u, 8u})
                {
                    if (!cook.UsesSamples(samples))
                        continue;
                    PipelineRecipe recipe;
                    recipe.Program = key;
                    auto& desc     = recipe.Graphics;
                    if (&family == &Beam)
                    {
                        if ((index == 4) != (samples > 1))
                            continue;
                        if (index < 2)
                            recipe.Layouts = {{0, {{0, uniform}, {15, texture}, {16, texture}}},
                                              {1,
                                               {{0, uniform},
                                                {2, texture},
                                                {3, uniform},
                                                {4, uniform},
                                                {5, texture},
                                                {6, texture},
                                                {7, texture}}}};
                        else
                            recipe.Layouts = {{1, {{0, uniform}, {1, texture}, {2, texture}, {3, texture}}}};
                        ConfigureBeam(desc, index < 2, index >= 3, samples);
                        recipe.PushBytes = std::exchange(desc.PushConstantBytes, 0u);
                    }
                    else if (&family == &FogBackground)
                    {
                        recipe.Layouts = {FogLayoutDescription()};
                        ConfigureFogBackground(desc, samples);
                    }
                    else
                    {
                        if ((index == 4) != (samples > 1))
                            continue;
                        const bool fog = index >= 1 && index <= 4;
                        recipe.Layouts = {{0, {{0, texture}, {1, uniform}}}};
                        if (index >= 3)
                            recipe.Layouts.front().Entries.push_back({2, texture});
                        if (index == 6)
                            recipe.Layouts.front().Entries.push_back({3, texture});
                        if (fog)
                            recipe.Layouts.push_back(FogLayoutDescription());
                        ConfigureHalfEffects(desc,
                                             samples,
                                             index ? Format::RGBA16Float : Format::Depth24Stencil8,
                                             !index,
                                             index >= 3,
                                             fog,
                                             index == 6);
                    }
                    cook.Pipelines.Add(recipe, cook.Library);
                }
                return;
            }
            if (&family == &Sky || &family == &DebugLines || &family == &OpaqueShadow || &family == &ClearShadow)
            {
                auto  recipe                = GraphicsRecipe(cook, key, false);
                auto& desc                  = recipe.Graphics;
                desc.HasDepthStencil        = true;
                desc.DepthStencil.DepthTest = true;
                desc.Rasterizer.Cull        = CullMode::None;
                if (&family == &ClearShadow)
                {
                    desc.DepthStencil.DepthWrite   = true;
                    desc.DepthStencil.DepthCompare = CompareOp::Always;
                    cook.Pipelines.Add(recipe, cook.Library);
                    return;
                }
                if (&family == &OpaqueShadow)
                {
                    for (const auto& bias : cook.ShadowBiases)
                        for (bool point : {false, true})
                            for (bool twoSides : {false, true})
                            {
                                ConfigureOpaqueShadow(desc, point, twoSides, bias.first, bias.second);
                                cook.Pipelines.Add(recipe, cook.Library);
                            }
                    return;
                }
                desc.Rasterizer.Front   = FrontFace::CounterClockwise;
                desc.DepthStencilFormat = Format::Depth24Stencil8;
                desc.ColorFormats       = {Format::RGBA16Float, Format::RGBA8Unorm};
                desc.Blends.resize(2);
                if (&family == &Sky)
                {
                    ConfigureSky(desc, {});
                    for (auto samples : {1u, 2u, 4u, 8u})
                        if (cook.UsesSamples(samples))
                        {
                            desc.Samples = samples;
                            cook.Pipelines.Add(recipe, cook.Library);
                        }
                }
                else
                    for (bool tested : {false, true})
                    {
                        desc.ColorFormats.front() = Format::RGBA8Unorm;
                        ConfigureDebugLines(desc, tested);
                        cook.Pipelines.Add(recipe, cook.Library);
                    }
                return;
            }
            if (&family == &Object || &family == &VelocityBindless)
            {
                PipelineRecipe recipe;
                recipe.Program   = key;
                recipe.Layouts   = {{0,
                                     {{0, BindingType::UniformBuffer},
                                      {1, BindingType::UniformBuffer},
                                      {2, BindingType::CombinedTextureSampler},
                                      {3, BindingType::CombinedTextureSampler},
                                      {4, BindingType::CombinedTextureSampler},
                                      {15, BindingType::UniformBuffer}}},
                                    {1, {}}};
                const bool table = &family == &VelocityBindless;
                if (table)
                {
                    const auto source = VelocityBindless();
                    recipe.Program    = ShaderSourceKey(ShaderOperation::Bindless, source.Vertex, source.Fragment);
                    recipe.Bindless   = true;
                    recipe.Layouts[1] = {1,
                                         {{0, BindingType::ReadOnlyStorageBuffer},
                                          {1, BindingType::CombinedTextureSampler, UINT32_MAX}}};
                    index             = 2;
                }
                else if (index & 1)
                {
                    const auto standard = ShaderVariantKey({}, {ShaderOperation::Standard});
                    if (!cook.Library.Find(standard))
                        cook.Library.AddBuiltin(standard, GetStandardShader());
                    recipe.Layouts[1] = GraphicsRecipe(cook, standard, true).Layouts[1];
                }
                auto&         desc = recipe.Graphics;
                const GpuMesh mesh;
                desc.VertexBindings = mesh.VertexBindings;
                desc.Attributes     = mesh.Attributes;
                if (index & 4)
                {
                    recipe.Layouts.push_back({2,
                                              {{0, BindingType::ReadOnlyStorageBuffer},
                                               {1, BindingType::ReadOnlyStorageBuffer},
                                               {2, BindingType::ReadOnlyStorageBuffer}}});
                    desc.VertexBindings.push_back({1, 32, false});
                    desc.Attributes.push_back({5, 1, 0, VertexFormat::Uint4});
                    desc.Attributes.push_back({6, 1, 16, VertexFormat::Float4});
                }
                for (bool pooled : {false, true})
                {
                    if ((pooled && !(index & 2)) || (!pooled && table))
                        continue;
                    auto variant = recipe;
                    ConfigureVelocityGeometry(variant.Graphics, index & 4, index & 2, pooled, table);
                    for (bool covered : {false, true})
                        for (bool twoSides : {false, true})
                        {
                            ConfigureVelocity(variant.Graphics, covered, twoSides, false, Format::Depth24Stencil8);
                            cook.Pipelines.Add(variant, cook.Library);
                        }
                }
                return;
            }
            const bool bloom     = &family == &Bloom;
            const bool diffusion = &family == &Diffusion;
            const bool fade      = &family == &Fade;
            const bool tone      = &family == &Tone;
            if (!bloom && !diffusion && !fade && !tone && &family != &Fill && &family != &Blur && &family != &AA &&
                &family != &Dof && &family != &Video && &family != &UIBlur)
                return;
            auto  recipe         = GraphicsRecipe(cook, key, false);
            auto& desc           = recipe.Graphics;
            desc.Rasterizer.Cull = CullMode::None;
            desc.Blends.resize(1);
            for (auto format : {Format::RGBA16Float, Format::RGBA8Srgb, Format::RGBA8Unorm, Format::RGBA32Float})
            {
                if ((fade || &family == &Video) && format != Format::RGBA8Srgb)
                    continue;
                if ((bloom || diffusion || &family == &Blur || &family == &Dof) && format != Format::RGBA16Float)
                    continue;
                desc.ColorFormats = {format};
                for (auto samples : {1u, 2u, 4u, 8u})
                {
                    if (!cook.UsesSamples(samples) || (tone && (index >= 4) != (samples > 1)) ||
                        (!tone && &family != &Fill && samples > 1))
                        continue;
                    desc.Samples = samples;
                    if (tone && format == Format::RGBA8Unorm)
                    {
                        auto scene = recipe;
                        ConfigureToneMapping(scene.Graphics, {format, Format::RGBA8Unorm});
                        cook.Pipelines.Add(scene, cook.Library);
                    }
                    for (unsigned kind = 0; kind < (bloom ? 3u : 1u); ++kind)
                    {
                        auto& blend = desc.Blends.front();
                        blend       = {};
                        if (kind || diffusion || fade)
                        {
                            blend.Enabled     = true;
                            blend.WriteMask   = 7;
                            blend.SourceColor = fade ? BlendFactor::SourceAlpha : BlendFactor::One;
                            blend.DestinationColor =
                                fade || kind == 2 ? BlendFactor::OneMinusSourceAlpha : BlendFactor::One;
                        }
                        cook.Pipelines.Add(recipe, cook.Library);
                    }
                }
            }
        }

        void PictureDepthPipelines(ShaderCook& cook, bool layers, uint8_t stencil, bool instances, bool skin,
                                   bool secondUV, const PipelineRecipe* authored = nullptr,
                                   const ShaderPassState* pass = nullptr)
        {
            // The layer and stencil passes use the standard material layout even for a fallback draw.
            const auto source = Shaders::ShadowDepth(layers ? 1 : 0);
            auto       recipe = GraphicsRecipe(cook, ShaderVariantKey({}, {ShaderOperation::Standard}), true);
            recipe.Program    = ShaderSourceKey(ShaderOperation::Graphics, source.Vertex, source.Fragment);
            if (authored)
                recipe = *authored;
            MaterialPassData data;
            data.CustomDepth   = true;
            data.CustomStencil = stencil;
            data.WriteCoverage = layers;
            data.ColorFormats.clear();
            if (layers)
                data.ColorFormats.push_back(RenderHardware::Format::RGBA8Unorm);
            for (auto shape : MeshShapes(cook.Library, recipe, !layers && instances, skin, false, false, secondUV))
                for (bool twoSides : {false, true})
                {
                    data.Render.DoubleSided = twoSides;
                    auto pipeline           = shape;
                    ConfigureMaterialPipeline(pipeline.Graphics, data, pass);
                    cook.Pipelines.Add(std::move(pipeline), cook.Library);
                }
        }

        void CanvasPipelines(ShaderCook&            cook,
                             const std::string&     key,
                             bool                   material,
                             const Shaders::Family& family = Shaders::UI,
                             bool                   shadow = false)
        {
            using Format = RenderHardware::Format;
            auto  recipe = GraphicsRecipe(cook, key, material);
            auto& desc   = recipe.Graphics;
            if (&family == &Shaders::Sprite && cook.UsesSharpSprites())
            {
                desc.ColorFormats       = {Format::RGBA8Unorm};
                desc.HasDepthStencil    = true;
                desc.DepthStencilFormat = Format::Depth24Stencil8;
                for (bool erase : {false, true})
                {
                    ConfigureSpritePipeline(desc, {true, false, RenderHardware::CompareOp::LessEqual, 15, erase});
                    cook.Pipelines.Add(recipe, cook.Library);
                }
            }
            if (shadow)
            {
                desc.HasDepthStencil    = true;
                desc.DepthStencilFormat = Format::Depth32Float;
                for (bool point : {false, true})
                    for (bool doubleSided : {false, true})
                    {
                        ConfigureTextPipeline(desc, true, point, doubleSided, false);
                        cook.Pipelines.Add(recipe, cook.Library);
                    }
                return;
            }
            // TAA draws topmost text and UI together after the colour conversion.
            // A masked overlay adds depth/stencil to the entire sRGB rendering scope.
            if (cook.OverlayMasks && &family == &Shaders::Sprite)
            {
                desc = {};
                desc.ColorFormats = {Format::RGBA8Srgb};
                desc.HasDepthStencil = true;
                desc.DepthStencilFormat = Format::Depth24Stencil8;
                ConfigureSpritePipeline(desc, {false, false, RenderHardware::CompareOp::Always, 0});
                for (uint32_t reference : {0u, 2u})
                {
                    ConfigureMaskWrite(desc, reference);
                    cook.Pipelines.Add(recipe, cook.Library);
                }
            }
            if (cook.UsesTemporal() && (&family == &Shaders::Text || &family == &Shaders::UI))
                for (bool doubleSided : {false, true})
                {
                    desc = {};
                    desc.ColorFormats = {Format::RGBA8Srgb};
                    if (&family == &Shaders::Text)
                        ConfigureTextPipeline(desc, false, false, doubleSided, true);
                    else
                        UIRenderer::ConfigurePipeline(desc, false, doubleSided, true, material);
                    cook.Pipelines.Add(recipe, cook.Library);
                    if (cook.OverlayMasks)
                    {
                        desc.HasDepthStencil = true;
                        desc.DepthStencilFormat = Format::Depth24Stencil8;
                        cook.Pipelines.Add(recipe, cook.Library);
                        if (&family == &Shaders::Text && cook.MaskedText)
                            for (int interaction : {1, 2})
                            {
                                ConfigureMaskTest(desc, interaction);
                                cook.Pipelines.Add(recipe, cook.Library);
                            }
                        // Double-sided topmost UI has the same state as screen UI.
                    }
                }
            for (auto color : {Format::RGBA8Unorm, Format::RGBA16Float, Format::RGBA8Srgb})
                for (auto samples : {1u, 2u, 4u, 8u})
                    for (unsigned mode = 0; mode < 5; ++mode)
                        for (bool masks : {false, true})
                            {
                                if (!cook.UsesSamples(samples) || (masks && (samples > 1 || !mode || !cook.UsesTemporal())) ||
                                    (color == Format::RGBA8Srgb && (mode || &family != &Shaders::UI)) ||
                                    (!mode && (samples > 1 || color == Format::RGBA16Float)))
                                    continue;
                                desc              = {};
                                desc.Samples      = samples;
                                desc.ColorFormats = {color};
                                if (mode)
                                    desc.ColorFormats.push_back(Format::RGBA8Unorm);
                                if (masks)
                                    desc.ColorFormats.push_back(Format::RG8Unorm);
                                desc.HasDepthStencil    = mode != 0;
                                desc.DepthStencilFormat =
                                    desc.HasDepthStencil ? Format::Depth24Stencil8 : Format::Depth32Float;
                                if (&family == &Shaders::Sprite)
                                {
                                    ImmediatePassState state;
                                    state.DepthCompare = RenderHardware::CompareOp::Always;
                                    state.Blend      = mode == 2 || mode == 4;
                                    state.DepthWrite = mode < 3;
                                    ConfigureSpritePipeline(desc, state);
                                }
                                else if (&family == &Shaders::Text)
                                    ConfigureTextPipeline(desc, false, false, mode == 2 || mode == 4, mode >= 3);
                                else
                                    UIRenderer::ConfigurePipeline(
                                        desc, mode == 0, mode == 2 || mode == 4, mode >= 3, material);
                                cook.Pipelines.Add(recipe, cook.Library);
                                if (cook.MaskedText && mode && &family == &Shaders::Text)
                                    for (int interaction : {1, 2})
                                    {
                                        ConfigureMaskTest(desc, interaction);
                                        cook.Pipelines.Add(recipe, cook.Library);
                                    }
                                if (cook.SpriteMasks && mode == 1 && &family == &Shaders::Sprite)
                                    for (bool invalidate : {false, true})
                                    {
                                        if (invalidate && samples > 1)
                                            continue;
                                        auto writer = recipe;
                                        if (invalidate)
                                            writer.Graphics.ColorFormats.insert(
                                                writer.Graphics.ColorFormats.begin() + 2, Format::RGBA16Float);
                                        ConfigureSpritePipeline(writer.Graphics,
                                                                {false, false, RenderHardware::CompareOp::Always, 0});
                                        for (uint32_t reference : {0u, 2u})
                                        {
                                            ConfigureMaskWrite(writer.Graphics, reference);
                                            cook.Pipelines.Add(writer, cook.Library);
                                            if (cook.UsesSharpSprites() && samples == 1 && !masks)
                                            {
                                                // The sharp redraw has no object ID attachment. A depth-writing
                                                // cutout can still clear the prepass normal behind its mask.
                                                auto sharp = writer;
                                                auto& formats = sharp.Graphics.ColorFormats;
                                                formats.erase(formats.begin() + 1);
                                                sharp.Graphics.Blends.resize(formats.size());
                                                cook.Pipelines.Add(sharp, cook.Library);
                                            }
                                        }
                                    }
                            }
        }
    } // namespace

    const ShaderProgramCode& ShaderCook::Build(const std::string&                        key,
                                               const std::function<ShaderProgramCode()>& generate)
    {
        if (Cancel && Cancel())
            throw std::runtime_error("Shader preparation cancelled");
        if (Checkpoint)
            Checkpoint();
        if (auto existing = Library.Find(key))
            return *existing;
        const auto* cached = m_Previous ? m_Previous->Find(key) : nullptr;
        if (cached)
        {
            Library.Add(key, *cached);
            ++Reused;
        }
        else
            Library.Add(key, generate());
        return *Library.Find(key);
    }

    void ShaderCook::Graphics(const std::string& name,
                              const std::string& vertex,
                              const std::string& fragment,
                              bool               skin,
                              bool               particles,
                              bool               bindless)
    {
        ShaderData data;
        data.DebugName = name;
        data.Code      = Build(ShaderSourceKey(ShaderOperation::Graphics, vertex, fragment),
                               [&] { return RequireShader(GetInternalShaderData(name, vertex, fragment)).Code; });
        Geometry(data, skin, particles, false, true);
        if (bindless)
            Build(ShaderSourceKey(ShaderOperation::Bindless, vertex, fragment),
                  [&] { return RequireShader(CompileBindlessStandardShader(name, vertex, fragment)).Code; });
    }

    void ShaderCook::Compute(const std::string&                        name,
                             const std::string&                        source,
                             const std::map<std::string, std::string>& includes,
                             bool                                      fsr)
    {
        const auto  key = ShaderSourceKey(ShaderOperation::Compute, source, {}, includes);
        const auto& code =
            Build(key, [&] { return RequireShader(GetInternalComputeShaderData(name, source, includes)).Code; });
        auto recipe = ComputePipelineRecipe(key, code);
        recipe.Fsr |= fsr;
        Pipelines.Add(std::move(recipe), Library);
    }

    void ShaderCook::Ray(ShaderProductStage stage, const std::string& source, const std::string& name)
    {
        Build(ShaderSourceKey(ShaderOperation::Ray, source, {}, {}, uint32_t(stage)),
              [&] { return RenderHardware::CompileRayTracingShader(stage, source, name).Code; });
    }

    void ShaderCook::Surface(PipelineRecipe    recipe,
                             ShaderOutputSpace space,
                             const ShaderPass* extra,
                             bool              scatter,
                             bool              particle)
    {
        using namespace RenderHardware;
        const auto* pass   = extra ? &extra->State : nullptr;
        const auto& code   = *Library.Find(recipe.Program);
        const auto  base   = FragmentCode(code);
        const auto  shapes = MeshShapes(Library, recipe, !GameOnly || Instances, !GameOnly || Skin, particle, scatter, SecondUV);
        auto        states = States;
        if (!GameOnly)
        {
            states.clear();
            for (auto alpha : {MaterialAlphaMode::Opaque,
                               MaterialAlphaMode::Mask,
                               MaterialAlphaMode::Dithered,
                               MaterialAlphaMode::Blend,
                               MaterialAlphaMode::Additive,
                               MaterialAlphaMode::Premultiplied})
                for (bool twoSides : {false, true})
                    for (auto response : {MaterialTemporalResponse::Default,
                                          MaterialTemporalResponse::Reactive,
                                          MaterialTemporalResponse::Composition})
                        states.push_back({alpha, .5f, twoSides, true, response});
        }
        // Cache only the transformation chain. The pipeline key also contains
        // the geometry, target, sample count, culling and blend state.
        std::map<std::vector<uint32_t>, std::string> fragments;
        for (const auto& render : states)
            for (auto count : {1u, 2u, 4u, 8u})
                for (bool temporal : {false, true})
                    for (bool invalidate : {false, true})
                        for (unsigned fog : {0u, 1u, 2u})
                            for (unsigned colors : {1u, 2u})
                            {
                                const bool transparent = IsTransparentMaterial(render.AlphaMode);
                                if ((scatter && (render.AlphaMode != MaterialAlphaMode::Opaque || count > 1)) ||
                                    (invalidate && (count > 1 || particle || transparent)) || (temporal && count > 1) ||
                                    (fog == 2 && (particle || transparent)) ||
                                    (GameOnly && (!UsesSamples(count) || (fog && !Fog) || (temporal && !Temporal) ||
                                                  (colors == 1 && !particle &&
                                                   (!SharpSprites || !Sprites || scatter || count > 1 || temporal ||
                                                    (invalidate && !SpriteStates.count(CurrentShader)))))))
                                    continue;
                                MaterialPassData data;
                                data.Render                   = render;
                                data.Samples                  = count;
                                data.Scatter                  = scatter;
                                data.InvalidatePrepassNormals = invalidate;
                                data.WriteTemporalMasks       = temporal;
                                data.ColorFormats             = {fog || space == ShaderOutputSpace::LinearHDR ?
                                                                     Format::RGBA16Float :
                                                                     Format::RGBA8Unorm};
                                if (particle && colors == 1)
                                {
                                    if (!transparent || count > 1 || (GameOnly && !ParticleSprite))
                                        continue;
                                    ConfigureHalfResolutionParticle(data);
                                }
                                if (scatter)
                                    data.ColorFormats.insert(
                                        data.ColorFormats.end(),
                                        {Format::RGBA16Float, Format::RGBA16Float, Format::RGBA8Unorm});
                                if (colors == 2)
                                    data.ColorFormats.push_back(Format::RGBA8Unorm);
                                if (invalidate)
                                    data.ColorFormats.push_back(Format::RGBA16Float);
                                if (temporal)
                                    data.ColorFormats.push_back(Format::RG8Unorm);
                                const auto            steps = SurfaceVariants({uint32_t(data.ColorFormats.size() - 1),
                                                                               temporal,
                                                                               invalidate,
                                                                               fog != 0,
                                                                               fog == 2,
                                                                               scatter,
                                                                               space,
                                                                               pass},
                                                                              render);
                                std::vector<uint32_t> path;
                                const auto*           current = &base;
                                std::string           fragment;
                                for (const auto& step : steps)
                                {
                                    path.insert(path.end(),
                                                {uint32_t(step.Operation),
                                                 step.Argument,
                                                 step.Location,
                                                 uint32_t(step.Alpha),
                                                 uint32_t(step.Response)});
                                    auto& key = fragments[path];
                                    if (key.empty())
                                        key = ShaderVariantKey(*current, step);
                                    current  = &Build(key, [&] {
                                        auto input = code;
                                        for (auto& module : input.Modules)
                                            if (module.Stage == ShaderProductStage::Fragment)
                                                module = current->Modules.front();
                                        return FragmentCode(ApplySurfaceVariants(std::move(input), {step}));
                                    });
                                    fragment = key;
                                }
                                for (const auto& shape : shapes)
                                    for (bool covered : {false, true})
                                    {
                                        if (covered && (pass || transparent || particle || count > 1 || invalidate))
                                            continue;
                                        data.PrepassCovered = covered;
                                        auto pipeline       = shape;
                                        pipeline.Fragment   = fragment;
                                        pipeline.StageSurface = StageStandard && CurrentShader == StandardShaderID() &&
                                                                !particle && !pass && !scatter;
                                        if (fog)
                                            pipeline.Layouts.push_back(FogLayoutDescription());
                                        pipeline.SingleSampleView = count == 1 && !particle;
                                        pipeline.Graphics.Samples = count;
                                        pipeline.Graphics.AlphaToCoverage =
                                            count > 1 && (render.AlphaMode == MaterialAlphaMode::Mask ||
                                                          render.AlphaMode == MaterialAlphaMode::Dithered);
                                        ConfigureMaterialPipeline(pipeline.Graphics, data, pass);
                                        const auto addSorting = [&](const PipelineRecipe& source) {
                                            const bool billboard = particle && SortedSprites && ParticleSprite &&
                                                                   source.Graphics.VertexBindings.empty();
                                            if (scatter || (extra && extra->Tag != "AfterMain") ||
                                                (particle && !billboard && (colors == 1 || !MaskedParticles)))
                                                return;
                                            const auto matches = [&](const MaterialRenderState& state) {
                                                return state.DoubleSided == render.DoubleSided &&
                                                       state.AlphaMode == render.AlphaMode &&
                                                       state.TemporalResponse == render.TemporalResponse;
                                            };
                                            const auto reachable = [&](const auto& states, const auto& predicate) {
                                                auto it = states.find(CurrentShader);
                                                return it != states.end() &&
                                                       std::any_of(it->second.begin(), it->second.end(), predicate);
                                            };
                                            if (!particle && (!SortedSprites || !reachable(SpriteStates, matches)))
                                                return;
                                            const auto receivesMask = [&](const SurfaceState& state) {
                                                const auto& disabled = state.DisabledPasses;
                                                if (!matches(state.Render))
                                                    return false;
                                                return !extra || std::find(disabled.begin(), disabled.end(), extra->Name) ==
                                                                     disabled.end();
                                            };
                                            const bool masked = particle ? colors != 1 && MaskedParticles :
                                                                           reachable(MaskedStates, receivesMask);
                                            // Sorted sprites can also use the four-weight skin stream.
                                            if (!particle &&
                                                (source.Bindless || std::any_of(source.Graphics.VertexBindings.begin(),
                                                                                source.Graphics.VertexBindings.end(),
                                                                                [](const auto& binding) {
                                                                                    return binding.Slot == 1 &&
                                                                                           binding.Stride !=
                                                                                               sizeof(MeshSkinVertex);
                                                                                })))
                                                return;
                                            auto variant = source;
                                            if (!pass && Sprites && !particle && transparent && !temporal && !fog &&
                                                render.AlphaMode == MaterialAlphaMode::Blend)
                                            {
                                                auto display                          = source;
                                                display.Graphics.ColorFormats.front() = Format::RGBA8Unorm;
                                                Pipelines.Add(display, Library);
                                                // A culled cutout still orders the visible blend on the display target.
                                                auto orderedDisplay = display;
                                                orderedDisplay.Graphics.DepthStencil.DepthCompare =
                                                    CompareOp::LessEqual;
                                                Pipelines.Add(std::move(orderedDisplay), Library);
                                                if (masked)
                                                    for (int interaction : {1, 2})
                                                    {
                                                        ConfigureMaskTest(display.Graphics, interaction);
                                                        Pipelines.Add(display, Library);
                                                    }
                                            }
                                            auto addMasks = [&](PipelineRecipe& recipe) {
                                                if (masked &&
                                                    (particle || !temporal ||
                                                     render.TemporalResponse == MaterialTemporalResponse::Composition))
                                                    for (int interaction : {1, 2})
                                                    {
                                                        ConfigureMaskTest(recipe.Graphics, interaction);
                                                        Pipelines.Add(recipe, Library);
                                                    }
                                            };
                                            if (billboard || (!pass && !particle && transparent))
                                            {
                                                auto ordered                               = source;
                                                ordered.Graphics.DepthStencil.DepthCompare = CompareOp::LessEqual;
                                                Pipelines.Add(ordered, Library);
                                                addMasks(ordered);
                                            }
                                            if (!pass && !particle && !transparent)
                                            {
                                                variant.Graphics.DepthStencil.DepthCompare = CompareOp::LessEqual;
                                                Pipelines.Add(variant, Library);
                                            }
                                            addMasks(variant);
                                        };
                                        addSorting(pipeline);
                                        if (!particle && (!GameOnly || CameraCoverage || colors == 1))
                                        {
                                            // Composited cameras retain alpha for the next layer.
                                            auto coverage = pipeline;
                                            coverage.Graphics.Blends.clear();
                                            data.WriteCoverage = true;
                                            ConfigureMaterialPipeline(coverage.Graphics, data, pass);
                                            data.WriteCoverage = false;
                                            addSorting(coverage);
                                            Pipelines.Add(std::move(coverage), Library);
                                        }
                                        Pipelines.Add(std::move(pipeline), Library);
                                    }
                            }
    }

    void ShaderCook::Geometry(const ShaderData& shader, bool skin, bool particles, bool volume, bool depth)
    {
        if (!depth || skin)
            for (const auto& module : shader.Code.Modules)
                if (module.Stage == ShaderProductStage::Vertex)
                {
                    auto       vertex    = module;
                    const bool supported = PatchInstanceModule(vertex);
                    Library.Add(ShaderVariantKey({{module}}, {ShaderOperation::Instances, uint32_t(!supported)}),
                                {{supported ? vertex : module}});
                }
        if (skin)
            for (bool smooth : {false, true})
                Build(ShaderVariantKey(shader.Code, {ShaderOperation::Skin, uint32_t(smooth)}),
                      [&] { return RequireShader(MakeSkinnedShader(shader, smooth)).Code; });
        if (particles)
            for (auto choice : ParticleVariants)
            {
                if (GameOnly && !(choice.Mesh ? ParticleMesh : choice.Ribbon ? ParticleRibbon : ParticleSprite))
                    continue;
                if (choice.Volume && (!volume || (GameOnly && !ParticleVolume)))
                    continue;
                const auto key = ShaderVariantKey(shader.Code, choice.Selection());
                Build(key, [&] {
                    return RequireShader(MakeParticleSpriteShader(shader, choice.Mesh, choice.Ribbon, choice.Volume))
                        .Code;
                });
                if (!depth)
                {
                    const auto source = ShaderVariantKey(
                        shader.Code,
                        {ShaderOperation::Original, uint32_t(shader.Domain), uint32_t(shader.OutputSpace)});
                    auto recipe = GraphicsRecipe(
                        *this,
                        Library.Find(source) ? source : ShaderVariantKey(shader.Code, {ShaderOperation::Original}),
                        true);
                    recipe.Program = key;
                    recipe.Layouts.push_back(ParticleLayoutDescription(choice.Volume));
                    if (choice.Mesh)
                    {
                        const GpuMesh mesh;
                        recipe.Graphics.VertexBindings = mesh.VertexBindings;
                        recipe.Graphics.Attributes     = mesh.Attributes;
                    }
                    Surface(std::move(recipe), shader.OutputSpace, nullptr, false, true);
                }
            }
    }

    void ShaderCook::Material(ShaderData shader, bool standard, bool smoke)
    {
        const ShadowSettings defaults;
        ShadowBiases.emplace(defaults.ConstantBias, defaults.SlopeBias);
        if (!shader.RaySurfaceSource.empty() && !standard)
            Hits(std::make_shared<const ShaderData>(shader));
        MakeSurfacePositionInvariant(shader);
        const auto original = ShaderVariantKey(
            shader.Code, {ShaderOperation::Original, uint32_t(shader.Domain), uint32_t(shader.OutputSpace)});
        Library.Add(original, shader.Code);
        if (shader.Domain == ShaderDomain::PostProcess)
        {
            using namespace RenderHardware;
            auto  recipe         = GraphicsRecipe(*this, original, true);
            auto& desc           = recipe.Graphics;
            desc.ColorFormats    = {shader.PostStage == PostProcessStage::BeforeToneMap ? Format::RGBA16Float :
                                                                                          Format::RGBA8Unorm};
            desc.Rasterizer.Cull = CullMode::None;
            desc.Blends.resize(1);
            desc.Blends.front().WriteMask = 7;
            Pipelines.Add(recipe, Library);
            const auto& inputs = recipe.Layouts.front().Entries;
            if (GameOnly && Mesh &&
                std::any_of(inputs.begin(), inputs.end(), [](const auto& slot) { return slot.Slot == 15; }))
                PictureDepthPipelines(*this, true, 0, Instances, Skin, SecondUV);
        }
        if (shader.Domain == ShaderDomain::UI)
        {
            CanvasPipelines(*this, original, true);
            return;
        }
        if (shader.Code.Modules.front().Stage == ShaderProductStage::Compute)
        {
            Pipelines.Add(ComputePipelineRecipe(original, shader.Code), Library);
            return;
        }
        if (std::none_of(shader.Code.Modules.begin(), shader.Code.Modules.end(), [](const auto& module) {
                return module.Stage == ShaderProductStage::Fragment;
            }))
            return;
        {
            const auto& source = shader.RenderTextureCode.Modules.empty() ? shader.Code : shader.RenderTextureCode;
            const auto  key    = ShaderVariantKey(FragmentCode(source), {ShaderOperation::RenderTexture});
            std::variant<ShaderData, AssetError> generated;
            if (!Library.Find(key) && !(m_Previous && m_Previous->Find(key)))
                generated = RenderTextureProgram(shader);
            if (const auto* error = std::get_if<AssetError>(&generated);
                error && error->Code == AssetErrorCode::NotImplemented && shader.Domain == ShaderDomain::Surface)
                Warnings.push_back(shader.DebugName + ": " + error->Message);
            else
            {
                ShaderData texture;
                texture.OutputSpace = shader.OutputSpace;
                texture.Code        = Build(key, [&] { return RequireShader(std::move(generated)).Code; });
                MakeSurfacePositionInvariant(texture);
                const auto program = ShaderVariantKey(
                    texture.Code, {ShaderOperation::Original, uint32_t(texture.Domain), uint32_t(texture.OutputSpace)});
                Library.Add(program, texture.Code);
                for (auto format : TextureTargets[CurrentShader])
                {
                    auto recipe = GraphicsRecipe(*this, program, true);
                    recipe.Layouts[1] = GraphicsRecipe(*this, original, true).Layouts[1];
                    recipe.Graphics.ColorFormats = {format};
                    recipe.Graphics.Blends.resize(1);
                    recipe.Graphics.Rasterizer.Cull = RenderHardware::CullMode::None;
                    Pipelines.Add(std::move(recipe), Library);
                }
            }
        }
        if (shader.Domain != ShaderDomain::Surface)
            return;
        auto passes = std::move(shader.Passes);
        shader.Passes.clear();
        Geometry(shader, !GameOnly || Skin, !GameOnly || Effects, standard || smoke, false);

        if (GameOnly && !Mesh && (standard || smoke))
            return;
        Surface(GraphicsRecipe(*this, original, true), shader.OutputSpace, nullptr, false, false);
        auto spriteMotion = [&](PipelineRecipe recipe, const ShaderPassState* pass) {
            if (GameOnly && !Sprites)
                return;
            const GpuMesh mesh;
            recipe.Graphics.VertexBindings = mesh.VertexBindings;
            recipe.Graphics.Attributes     = mesh.Attributes;
            MaterialPassData data;
            data.DepthPrepass       = true;
            data.Render.DoubleSided = true;
            data.ColorFormats       = {RenderHardware::Format::RG16Float};
            for (auto shape : MeshShapes(Library, recipe, true, false))
            {
                ConfigureMaterialPipeline(shape.Graphics, data, pass);
                Pipelines.Add(std::move(shape), Library);
            }
        };
        const auto depthVariants = [&](PipelineRecipe recipe, bool shadow, const ShaderPassState* pass) {
            if (shadow && GameOnly && !ShadowLights)
                return;
            auto shapes = MeshShapes(Library, recipe, !GameOnly || Instances, !GameOnly || Skin, false, false, SecondUV);
            if (shadow)
            {
                using namespace RenderHardware;
                const auto& source = *Library.Find(recipe.Program);
                if (standard && !pass && (!GameOnly || Instances))
                {
                    const auto depth = Shaders::ShadowDepth();
                    auto pooled = shapes.front();
                    pooled.Program = ShaderSourceKey(ShaderOperation::Bindless, depth.Vertex, depth.Fragment);
                    pooled.Bindless = true;
                    pooled.Layouts[1] = {1, {{0, BindingType::ReadOnlyStorageBuffer},
                                             {1, BindingType::CombinedTextureSampler, UINT32_MAX}}};
                    AddInstanceMatrixInput(pooled.Graphics);
                    shapes.push_back(std::move(pooled));
                }
                if (GameOnly && Skin)
                    for (auto stride : {PositionStride, DeformedStride})
                    {
                        if (pass && stride == PositionStride)
                            continue;
                        auto deformed = shapes.front();
                        if (pass)
                            deformed.Program = ShaderVariantKey(source, {ShaderOperation::DeformedShadow});
                        auto& desc = deformed.Graphics;
                        desc.VertexBindings.push_back({1, stride, false});
                        for (auto& a : desc.Attributes)
                            if (a.Location == 0 || (pass && (a.Location == 1 || a.Location == 4)))
                            {
                                a.BufferSlot = 1;
                                a.Offset = a.Location == 0 ? 0 : a.Location == 1 ? 12 : 24;
                            }
                        if (pass)
                        {
                            const bool smooth = desc.Attributes.back().Location == 7;
                            if (smooth)
                                desc.Attributes.pop_back();
                            desc.Attributes.push_back({5, 0, 0, VertexFormat::Float3});
                            if (smooth)
                                desc.Attributes.push_back({7, 1, 40, VertexFormat::Float3});
                        }
                        shapes.push_back(std::move(deformed));
                    }
                for (bool ribbon : {false, true})
                    if (ribbon ? RibbonShadow : MeshShadow)
                    {
                        auto particle = shapes.front();
                        particle.Program = ShaderVariantKey(source, {ShaderOperation::Particle, ribbon ? 2u : 1u});
                        particle.Layouts.push_back(ParticleLayoutDescription(false));
                        if (ribbon)
                        {
                            particle.Graphics.Attributes.clear();
                            particle.Graphics.VertexBindings.clear();
                        }
                        shapes.push_back(std::move(particle));
                    }
            }
            for (const auto& shape : shapes)
                for (const auto& render : States)
                    for (bool second : {false, true})
                    {
                        using namespace RenderHardware;
                        if (!shadow && IsTransparentMaterial(render.AlphaMode))
                            continue;
                        MaterialPassData data;
                        data.Render = render;
                        data.ColorFormats.clear();
                        if (shadow)
                        {
                            data.ShadowDepth  = true;
                            data.DepthFront   = second ? FrontFace::Clockwise : FrontFace::CounterClockwise;
                            for (const auto& bias : ShadowBiases)
                            {
                                data.ConstantBias = bias.first;
                                data.SlopeBias    = bias.second;
                                auto pipeline     = shape;
                                ConfigureMaterialPipeline(pipeline.Graphics, data, pass);
                                Pipelines.Add(std::move(pipeline), Library);
                            }
                            continue;
                        }
                        else
                        {
                            data.DepthPrepass = true;
                            data.ColorFormats = {Format::RGBA16Float};
                            if (second)
                                data.ColorFormats.push_back(Format::RGBA16Float);
                        }
                        auto pipeline = shape;
                        ConfigureMaterialPipeline(pipeline.Graphics, data, pass);
                        Pipelines.Add(std::move(pipeline), Library);
                    }
        };
        // The material depth path also draws opaque meshes when the fast shadow path
        // cannot batch them. Include both windings for local and directional lights.
        if (standard)
        {
            const auto source = Shaders::ShadowDepth();
            auto       recipe = GraphicsRecipe(*this, original, true);
            recipe.Program    = ShaderSourceKey(ShaderOperation::Graphics, source.Vertex, source.Fragment);
            if (Library.Find(recipe.Program))
                depthVariants(recipe, true, nullptr);
        }
        for (const auto& pass : passes)
        {
            auto extra = shader;
            extra.Code = pass.Code;
            const auto program = ShaderVariantKey(extra.Code, {ShaderOperation::Original});
            Library.Add(program, extra.Code);
            const bool depth = pass.Tag == "ShadowCaster" || pass.Tag == "DepthOnly" || pass.Tag == "DepthNormals";
            Geometry(extra, true, !GameOnly || Effects, false, depth);
            auto recipe    = GraphicsRecipe(*this, original, true);
            recipe.Program = program;
            if (!Stencils.empty() && (pass.Tag == "DepthOnly" || pass.Tag == "ShadowCaster"))
            {
                const auto& masks = DisabledPasses[CurrentShader];
                auto selects = [&](const std::vector<std::string>& disabled) {
                    const auto chosen = CustomDepthPass(passes, disabled);
                    return chosen != SIZE_MAX && &passes[chosen] == &pass;
                };
                if (masks.empty() ? selects({}) : std::any_of(masks.begin(), masks.end(), selects))
                    for (auto stencil : Stencils)
                        PictureDepthPipelines(*this, false, stencil, Instances, Skin, SecondUV, &recipe, &pass.State);
            }
            if (pass.Tag == "DepthNormals" && shader.HasSurface)
                spriteMotion(recipe, &pass.State);
            if (!depth)
                Surface(recipe, shader.OutputSpace, &pass, false, false);
            else if (pass.Tag != "DepthOnly")
            {
                if (pass.Tag == "ShadowCaster")
                    Build(ShaderVariantKey(extra.Code, {ShaderOperation::DeformedShadow}),
                          [&] { return RequireShader(MakeDeformedShadowShader(extra)).Code; });
                depthVariants(recipe, pass.Tag == "ShadowCaster", &pass.State);
            }
            if (pass.Tag == "DepthOnly")
            {
                const auto  key      = ShaderVariantKey(FragmentCode(extra.Code), {ShaderOperation::DepthOnly});
                const auto& fragment = Build(
                    key, [&] { return FragmentCode(RequireShader(MakeDepthOnlyPrepassShader(extra.Code)).Code); });
                for (auto& module : extra.Code.Modules)
                    if (module.Stage == ShaderProductStage::Fragment)
                        module = fragment.Modules.front();
                Geometry(extra, true, false, false, true);
                recipe.Fragment = key;
                depthVariants(recipe, false, &pass.State);
            }
        }
        if (!standard)
            return;
        auto standardRecipe = [&](const std::string& key, bool table, bool instances) {
            auto recipe    = GraphicsRecipe(*this, original, true);
            recipe.Program = key;
            if (table)
            {
                using Binding     = RenderHardware::BindingType;
                recipe.Bindless   = true;
                recipe.Layouts[1] = {
                    1, {{0, Binding::ReadOnlyStorageBuffer}, {1, Binding::CombinedTextureSampler, UINT32_MAX}}};
            }
            if (instances)
            {
                const GpuMesh mesh;
                recipe.Graphics.VertexBindings = mesh.VertexBindings;
                recipe.Graphics.Attributes     = mesh.Attributes;
                AddInstanceMatrixInput(recipe.Graphics);
            }
            return recipe;
        };
        for (auto choice : BindlessVariants)
        {
            const auto key = ShaderVariantKey({}, choice.Selection());
            Build(key, [&] { return RequireShader(GetBindlessStandardShader(choice.Depth, choice.Reflections)).Code; });
            if (!choice.Depth && GameOnly && !Instances)
                continue;
            if (!choice.Depth)
                Surface(standardRecipe(key, true, true), shader.OutputSpace, nullptr, false, false);
            else
            {
                const auto depth = ShaderVariantKey(FragmentCode(shader.Code),
                                                    {ShaderOperation::DepthNormals, uint32_t(choice.Reflections)});
                Build(depth, [&] {
                    return FragmentCode(RequireShader(MakeStandardDepthNormalsShader(shader, choice.Reflections)).Code);
                });
                for (bool table : {false, true})
                {
                    if (table && GameOnly && !Instances)
                        continue;
                    auto recipe = standardRecipe(table ? key : original, table, table);
                    if (!table)
                    {
                        const GpuMesh mesh;
                        recipe.Graphics.VertexBindings = mesh.VertexBindings;
                        recipe.Graphics.Attributes     = mesh.Attributes;
                        recipe.Fragment                = depth;
                        if (!choice.Reflections)
                            spriteMotion(recipe, nullptr);
                    }
                    for (const auto& render : States)
                    {
                        if (IsTransparentMaterial(render.AlphaMode))
                            continue;
                        MaterialPassData data;
                        data.Render            = render;
                        data.DepthPrepass      = true;
                        data.ReflectionSurface = choice.Reflections;
                        data.ColorFormats      = {RenderHardware::Format::RGBA16Float};
                        if (choice.Reflections)
                            data.ColorFormats.push_back(RenderHardware::Format::RGBA16Float);
                        for (auto pipeline : MeshShapes(Library, recipe, !GameOnly || Instances, !GameOnly || Skin, false, false, SecondUV))
                        {
                            ConfigureMaterialPipeline(pipeline.Graphics, data, nullptr);
                            Pipelines.Add(std::move(pipeline), Library);
                        }
                    }
                }
            }
        }
        if (GameOnly && !Scatter)
            return;
        for (auto choice : ScatteringVariants)
        {
            if (GameOnly && choice.Instanced && !Instances)
                continue;
            const auto key = ShaderVariantKey(choice.Instanced ? ShaderProgramCode {} : FragmentCode(shader.Code),
                                              choice.Selection());
            Build(key, [&] { return MakeScatteringShader(shader.Code, choice.Instanced, choice.Bindless).Code; });
            Surface(standardRecipe(key, choice.Bindless, choice.Instanced), shader.OutputSpace, nullptr, true, false);
        }
    }

    void ShaderCook::Hits(const std::shared_ptr<const ShaderData>& material)
    {
        VisitRayHits(material, [&](const RaySources& row) {
            const auto range = m_RayLayouts.equal_range({uint32_t(row.Kind), row.Textures});
            if (GameOnly && (range.first == range.second || (!Mesh && !range.first->second.Hits.empty())))
                return;
            PipelineRecipe::Hit hit;
            for (const auto& module : row.Modules)
            {
                Build(module.Key, [&] {
                    return RenderHardware::CompileRayTracingShader(module.Stage, module.Source, "Material hit").Code;
                });
                (module.Stage == ShaderProductStage::ClosestHit ? hit.Closest : hit.Any) = module.Key;
            }
            for (auto it = range.first; it != range.second; ++it)
            {
                auto recipe = it->second;
                recipe.Kind = PipelineKind::HitLibrary;
                recipe.Hits.clear();
                recipe.Libraries.clear();
                recipe.Program.clear();
                recipe.Miss.clear();
                recipe.Hits.push_back(hit);
                const auto dependency = Pipelines.Add(recipe, Library);
                if (GameOnly)
                {
                    // A trace dispatch links the proxy and material hit groups together.
                    auto& trace = it->second;
                    if (std::find(trace.Libraries.begin(), trace.Libraries.end(), dependency) == trace.Libraries.end())
                    {
                        trace.Libraries.push_back(dependency);
                        trace.Hits.push_back(hit);
                    }
                    continue;
                }
                recipe                = it->second;
                recipe.Hits.push_back(hit);
                Pipelines.Add(recipe, Library);
                recipe.Hits.clear();
                recipe.Libraries.push_back(dependency);
                Pipelines.Add(recipe, Library);
            }
        });
    }

    void ShaderCook::ParticleKernels(const Vfx::CompiledEmitter& emitter)
    {
        if (emitter.Settings.Target != Vfx::SimTarget::GPU)
            return;
        const auto  bounds = Vfx::BoundsShader(emitter);
        const auto& kernel = Build(bounds.Key, [&] {
            return RequireShader(GetInternalComputeShaderData("BoundsKernel", bounds.Source)).Code;
        });
        Pipelines.Add(ComputePipelineRecipe(bounds.Key, kernel), Library);
        const auto stage = [&](const Vfx::Program& program) {
            if (program.Target == Vfx::SimTarget::GPU)
            {
                ShaderProgramCode code {{{ShaderProductStage::Compute, "main", program.SpirV}}};
                const auto        key = ShaderVariantKey(code, {ShaderOperation::Original});
                Library.Add(key, code);
                Pipelines.Add(ComputePipelineRecipe(key, code), Library);
            }
        };
        for (const auto& item : emitter.Programs)
            stage(item.second);
        for (const auto& handler : emitter.Handlers)
            stage(handler.Bytecode);
        for (const auto& simulation : emitter.SimulationStages)
            stage(simulation.Bytecode);
    }

    void ShaderCook::Game(const ExportPlan& plan, const IAssetProvider& provider)
    {
        if (!plan.Errors.empty() || !plan.Registry)
            throw std::invalid_argument(plan.Errors.empty() ? "Missing export registry" : plan.Errors.front());
        const auto needs = [&](FeatureShader shader) { return plan.PluginShaders.count(shader) != 0; };
        PluginSprites |= needs(FeatureShader::SpriteBatch);
        Bloom |= needs(FeatureShader::Bloom);
        Dof |= needs(FeatureShader::DepthOfField);
        AutomaticExposure |= needs(FeatureShader::AutomaticExposure);
        Fog |= needs(FeatureShader::Fog);
        Reflections |= needs(FeatureShader::Reflections);
        Text |= needs(FeatureShader::Text);
        Canvas |= needs(FeatureShader::UI);
        Video |= needs(FeatureShader::Video);
        Mesh |= needs(FeatureShader::Mesh);
        ShadowLights |= needs(FeatureShader::Shadows);
        Spot |= needs(FeatureShader::SpotLight);
        Scatter |= needs(FeatureShader::Subsurface);
        CaptureProbes |= needs(FeatureShader::ReflectionProbe);
        GameOnly = true;
        SortedSprites = plan.Sorting != SortingMode::Distance;
        bool authoredLight = false, disabledRay = false, animatedShadows = false;
        bool ribbons = false, prefabMesh = false;
        bool dynamicClear = false, outputTrack = false, lightweightCamera = false;
        bool              planeLights = false;
        bool topText = false, dynamicMask = false, maskedSprite = false, maskedRibbon = false;
        bool animatedLineMask = false, animatedTrailMask = false;
        bool              scripts      = !plan.ScriptDigests.empty();
        bool              aoEnabled    = needs(FeatureShader::AmbientOcclusion);
        bool              fixedPicture = false, filteredAA = false, dynamicMode = false, dynamicFilter = false;
        auto              includePicture = [&](const PictureSettings& picture) {
            if (picture.Mode == PictureMode::Window)
                return;
            fixedPicture = true;
            PaddedPicture |= picture.SnapCamera || picture.Filter == PictureFilter::SharpSmooth;
            SharpSprites |= picture.Filter == PictureFilter::Smooth || picture.Filter == PictureFilter::SharpSmooth;
        };
        auto includeCamera = [&](AntiAliasing mode) {
            SingleSample |= AntiAliasingSamples(mode) == 1;
            Samples |= AntiAliasingSamples(mode);
            Temporal |= mode == AntiAliasing::TAA;
            filteredAA |= mode == AntiAliasing::TAA || mode == AntiAliasing::FXAA;
        };
        if (needs(FeatureShader::TemporalAA))
            includeCamera(AntiAliasing::TAA);
        for (auto mode : plan.InstanceCameraModes)
            includeCamera(mode);

        std::vector<RenderTextureSpecification>                     targets;
        std::set<AssetID>                                          spriteMaterials;
        std::set<AssetID>                                          lineMaterials, trailMaterials;
        std::set<AssetID>                                          maskedMaterials;
        std::map<AssetID, std::pair<AssetID, SurfaceState>>         materials;
        const auto includeState = [&](AssetID shader, const MaterialRenderState& value) {
            auto& states = Materials[shader];
            if (std::none_of(states.begin(), states.end(), [&](const MaterialRenderState& other) {
                    return value.DoubleSided == other.DoubleSided && value.AlphaMode == other.AlphaMode &&
                           value.TemporalResponse == other.TemporalResponse;
                }))
                states.push_back(value);
        };
        const auto includePost = [&](const YAML::Node post) {
            if (!post)
                return;
            const auto exposure = post["Exposure"];
            AutomaticExposure |= exposure && exposure.IsMap() && exposure["Mode"].as<std::string>("Manual") == "Automatic";
            Bloom |= bool(post["Lens"]) || (post["Bloom"] && post["Bloom"]["Enabled"].as<bool>(false));
            Dof |= post["DepthOfField"] && post["DepthOfField"]["Mode"].as<std::string>("Off") != "Off";
        };
        auto inspect = [&](const YAML::Node scene, bool prefab) {
            std::set<std::pair<std::string, std::string>> receivers;
            const auto environment = scene["Environment"];
            if (!prefab)
            {
                const auto method = [&](const char* section, const char* fallback) {
                    const YAML::Node settings = environment ? environment[section] : YAML::Node {};
                    return settings && settings.IsMap() ? settings["Method"].as<std::string>(fallback) :
                                                          std::string(fallback);
                };
                includePost(scene["PostProcess"]);
                Reflections |= method("Reflections", "RayTraced") != "None";
                TraceGI |= method("GlobalIllumination", "RayTraced") == "RayTraced";
                TraceReflections |= method("Reflections", "RayTraced") == "RayTraced";
                TraceAO |= method("AmbientOcclusion", "ScreenSpace") == "RayTraced";
                if (environment && environment["AmbientOcclusion"])
                    aoEnabled |= environment["AmbientOcclusion"]["Enabled"].as<bool>(false);
            }
            if (environment && environment["Fog"])
                Fog |= environment["Fog"]["Enabled"].as<bool>(false);
            for (const YAML::Node entity : scene["Entities"])
            {
                for (const auto* field :
                     {"MeshComponent", "ModelComponent", "EditableMeshComponent", "SpriteRendererComponent"})
                    if (const auto component = entity[field];
                        component && component["RenderCustomDepth"].as<bool>(false))
                        Stencils.insert(uint8_t(component["CustomStencil"].as<unsigned>(0)));
                SortedSprites |= bool(entity["SortingGroupComponent"]);
                SpriteMasks |= bool(entity["SpriteMaskComponent"]);
                const auto transform = entity["TransformComponent"];
                const bool inherited = transform && transform["MaskInteraction"].as<int>(0) != 0;
                if (const YAML::Node text = entity["TextComponent"])
                {
                    topText |= text["AlwaysOnTop"].as<bool>(false);
                    PlaneText |= text["Lighting"].as<int>(0) != 0;
                }
                for (const char* name : {"TransformComponent",
                                         "MeshComponent",
                                         "EditableMeshComponent",
                                         "LineComponent",
                                         "TrailComponent",
                                         "TextComponent",
                                         "ParticleSystemComponent",
                                         "UIWorldComponent",
                                         "TilemapComponent",
                                         "SpriteRendererComponent"})
                    if (const YAML::Node part = entity[name])
                    {
                        SortedSprites |= part["SortingLayer"].as<uint32_t>(0) || part["SortingOrder"].as<int>(0) ||
                                         part["SortingGroup"].as<bool>(false) || part["SortingOverride"].as<int>(0) ||
                                         part["SortByCentre"].as<bool>(false);
                        SpriteMasks |= part["SpriteMask"].as<bool>(false);
                        if (inherited || part["MaskInteraction"].as<int>(0))
                        {
                            const std::string_view component(name);
                            if (component == "TextComponent")
                                MaskedText = true;
                            else if (component == "ParticleSystemComponent")
                                MaskedParticles = true;
                            else if (component == "SpriteRendererComponent" || component == "TilemapComponent" ||
                                     component == "LineComponent" || component == "TrailComponent")
                            {
                                receivers.emplace(entity["Entity"].as<std::string>(""), std::string(name) + ".Material");
                                maskedSprite |= component == "SpriteRendererComponent" || component == "TilemapComponent";
                                maskedRibbon |= component == "LineComponent" || component == "TrailComponent";
                            }
                        }
                    }
                if (const YAML::Node mesh = entity["MeshComponent"])
                    if (const YAML::Node deformation = mesh["Deformation"])
                        Post |= bool(deformation["Stack"]);
                if (entity["MeshComponent"] || entity["EditableMeshComponent"] || entity["ModelComponent"])
                {
                    prefabMesh |= prefab;
                    Instances |= Mesh || prefab;
                    Mesh = true;
                }
                planeLights |=
                    bool(entity["Light2DComponent"]) ||
                    (entity["TilemapComponent"] && entity["TilemapComponent"]["Lighting"].as<int>(0) != 0) ||
                    (entity["SpriteRendererComponent"] && entity["SpriteRendererComponent"]["Lighting"].as<int>(0) != 0);
                if (entity["SpriteRendererComponent"] || entity["TilemapComponent"])
                {
                    Mesh = Instances = Sprites = true;
                    spriteMaterials.insert(SpriteLitMaterialID());
                }
                if (entity["LineComponent"] || entity["TrailComponent"])
                {
                    ribbons = Mesh = true;
                    spriteMaterials.insert(SpriteLitMaterialID());
                    spriteMaterials.insert(RibbonBlendMaterialID());
                }
                Text |= bool(entity["TextComponent"]);
                Spot |= bool(entity["SpotLightComponent"]);
                Probes |= bool(entity["ParticleSystemComponent"]) || bool(entity["IrradianceVolumeComponent"]);
                Canvas |= bool(entity["UIScreenComponent"]);
                CaptureProbes |= bool(entity["ReflectionProbeComponent"]);
                scripts |= bool(entity["ScriptComponent"]); // Project-folder play has no published assemblies.
                for (const char* component :
                     {"DirLightComponent", "PointLightComponent", "SpotLightComponent", "AreaLightComponent"})
                    if (const YAML::Node light = entity[component])
                    {
                        authoredLight = true;
                        if (const YAML::Node shadows = light["Shadows"])
                        {
                            const bool ray = shadows["Method"].as<std::string>("ShadowMap") == "RayTraced";
                            if (!shadows["Enabled"].as<bool>(false))
                            {
                                disabledRay |= ray;
                                continue;
                            }
                            ShadowLights = true;
                            TraceShadows |= ray;
                            ShadowSettings settings;
                            settings.ConstantBias = shadows["ConstantBias"].as<float>(settings.ConstantBias);
                            settings.SlopeBias    = shadows["SlopeBias"].as<float>(settings.SlopeBias);
                            settings              = settings.Validated();
                            ShadowBiases.emplace(settings.ConstantBias, settings.SlopeBias);
                        }
                    }

                if (const auto camera = entity["CameraComponent"])
                {
                    includePost(camera["PostProcessOverride"]);
                    // Older camera documents put bloom directly on the camera. DecodeBloom still accepts it.
                    Bloom |= camera["Bloom"] && camera["Bloom"]["Enabled"].as<bool>(false);
                    includeCamera(AntiAliasing(camera["AntiAliasing"].as<unsigned>(unsigned(AntiAliasing::None))));
                    CameraCoverage |= camera["Clear"].as<unsigned>(0) != unsigned(CameraClear::Sky);
                    lightweightCamera |= !camera["FullQuality"].as<bool>(false);
                    if (camera["Output"] && !camera["FullQuality"].as<bool>(false))
                        includeCamera(AntiAliasing::None);
                }
            }
            // Use the same resolved rows for material references and mask interactions.
            VisitSceneReferences(scene, [&](const SceneReference& ref) {
                if (ref.Field == "SpriteRendererComponent.Material" || ref.Field == "TilemapComponent.Material" ||
                    ref.Field == "LineComponent.Material" ||
                    ref.Field == "TrailComponent.Material")
                {
                    spriteMaterials.insert(ref.ID);
                    if (ref.Field == "SpriteRendererComponent.Material" || ref.Field == "TilemapComponent.Material")
                        Sprites = Mesh = Instances = true;
                    else if (ref.Field == "LineComponent.Material")
                        lineMaterials.insert(ref.ID);
                    else
                        trailMaterials.insert(ref.ID);
                    if (receivers.count({ref.Entity, ref.Field}))
                        maskedMaterials.insert(ref.ID);
                }
            });
        };
        bool productsOnly = true;
        for (const auto& entry : plan.Entries)
            if (entry.Kind == "Scene")
            {
                productsOnly = false;
                auto result = SceneSerializer::ReadChecked(entry.Input);
                if (auto error = std::get_if<AssetError>(&result))
                    throw std::runtime_error(entry.Path + ": " + error->Message);
                const YAML::Node scene = *std::get<0>(result);
                includePicture(scene["Picture"] ? DecodePicture(scene["Picture"]) : plan.Picture);
                inspect(scene, false);
                if (auto it = plan.Instances.find(entry.Input); it != plan.Instances.end())
                {
                    const auto& requirements = it->second;
                    if (requirements.Expanded)
                        inspect(*requirements.Expanded, true);
                    for (auto mode : requirements.Cameras)
                        includeCamera(mode);
                    CameraCoverage |= requirements.CameraCoverage;
                    CaptureProbes |= requirements.Probes;
                    Post |= requirements.Post;
                    scripts |= requirements.Scripts;
                    TraceShadows |= requirements.RayShadows;
                    ShadowBiases.insert(requirements.Biases.begin(), requirements.Biases.end());
                }
            }
        // Folder play has no published assembly inventory. Keep its conservative fallback.
        const auto uses = [&](const char* name) {
            const auto& refs = plan.ScriptReferences;
            return scripts && ((refs.empty() && !plan.ScannedScripts) || refs.count("*") || refs.count(name));
        };
        // Placed prefabs have already contributed their effective rows. Only runtime
        // instantiation can introduce another copy with the original component defaults.
        const bool prefabDefaults = productsOnly || uses("Instantiate");
        for (const auto& entry : plan.Entries)
        {
            if (!entry.ID.IsValid() || IsBuiltinAsset(entry.ID))
                continue;
            const auto record = plan.Registry->Find(entry.ID, "vulkan12");
            if (!record)
                throw std::runtime_error("Missing product: " + entry.Path);
            const auto type = record->Metadata.Type;
            // Imported model nodes and GPU culling submit an instance stream even for a single model.
            Instances |= type == AssetType::Model || type == AssetType::Mesh || type == AssetType::StaticMesh;
            Mesh |= type == AssetType::Mesh || type == AssetType::Model;
            Skin |= type == AssetType::Skeleton;
            // A mesh alias references its concrete geometry through the product dependencies.
            if ((type == AssetType::StaticMesh && !record->IsMeshAlias()) || type == AssetType::VolumeProfile ||
                type == AssetType::Timeline)
            {
                auto bytes = provider.Read(*record);
                if (auto error = std::get_if<AssetError>(&bytes))
                    throw std::runtime_error(entry.Path + ": " + error->Message);
                const auto& data = std::get<std::vector<std::byte>>(bytes);
                if (type == AssetType::Timeline)
                {
                    auto decoded = DecodeTimelineProduct(data.data(), data.size());
                    if (auto error = std::get_if<AssetError>(&decoded))
                        throw std::runtime_error(entry.Path + ": " + error->Message);
                    for (const auto& track : std::get<TimelineData>(decoded).Properties)
                    {
                        animatedShadows |= track.Path.find("Shadows.Enabled") != std::string::npos;
                        Bloom |= track.Path.find("Bloom.") != std::string::npos || track.Path.find("Lens.") != std::string::npos;
                        Dof |= track.Path.find("DepthOfField.") != std::string::npos;
                        Fog |= track.Path == "Environment.Fog.Enabled";
                        Scatter |= track.Path.find("SubsurfaceWeight") != std::string::npos;
                        SortedSprites |= track.Path.find(".SortingLayer") != std::string::npos ||
                                         track.Path.find(".SortingOrder") != std::string::npos;
                        dynamicMask |= track.Path == "Transform.MaskInteraction";
                        animatedLineMask |= track.Path == "Line.MaskInteraction";
                        animatedTrailMask |= track.Path == "Trail.MaskInteraction";
                        dynamicClear |= track.Path == "Camera.Clear";
                        if (track.Path == "Camera.Output")
                            outputTrack |= std::any_of(track.Curve.Keys.begin(), track.Curve.Keys.end(),
                                                       [](const auto& key) { return key.Sprite && key.Sprite->IsValid(); });
                        dynamicMode |= track.Path == "Camera.PictureMode";
                        dynamicFilter |= track.Path == "Camera.PictureFilter";
                    }
                }
                else if (type == AssetType::StaticMesh)
                {
                    Mesh         = true;
                    auto decoded = DecodeMeshProduct(data.data(), data.size());
                    if (auto error = std::get_if<AssetError>(&decoded))
                        throw std::runtime_error(entry.Path + ": " + error->Message);
                    Skin |= std::get<MeshData>(decoded).IsDeformed();
                }
                else
                {
                    auto loaded = Loader<VolumeProfileAsset>().Load({entry.ID, type, data.data(), data.size()});
                    if (auto error = std::get_if<AssetError>(&loaded))
                        throw std::runtime_error(entry.Path + ": " + error->Message);
                    PostProcessSettings post;
                    EnvironmentSettings environment;
                    environment.GlobalIllumination.Method = GlobalIlluminationMethod::None;
                    environment.Reflections.Method        = ReflectionMethod::None;
                    std::get<Ref<VolumeProfileAsset>>(loaded)->GetData().Blend(post, environment, 1.f);
                    AutomaticExposure |= post.Exposure.Mode == ExposureMode::Automatic;
                    Bloom |= post.Bloom.Enabled || post.Lens.Active();
                    Dof |= post.DepthOfField.Mode != DepthOfFieldMode::Off;
                    Reflections |= environment.Reflections.Method != ReflectionMethod::None;
                    Fog |= environment.Fog.Enabled;
                    TraceGI |= environment.GlobalIllumination.Method == GlobalIlluminationMethod::RayTraced;
                    TraceReflections |= environment.Reflections.Method == ReflectionMethod::RayTraced;
                    aoEnabled |= environment.AmbientOcclusion.Enabled;
                    TraceAO |= environment.AmbientOcclusion.Method == AmbientOcclusionMethod::RayTraced;
                }
            }
            // A material-driven render texture references its material as a product dependency.
            if (type == AssetType::Texture && !record->Metadata.Dependencies.empty())
            {
                auto bytes = provider.Read(*record);
                if (auto error = std::get_if<AssetError>(&bytes))
                    throw std::runtime_error(entry.Path + ": " + error->Message);
                const auto& data = std::get<std::vector<std::byte>>(bytes);
                if (data.size() >= 4 && std::memcmp(data.data(), "KRTX", 4) == 0)
                {
                    auto decoded = DecodeTextureProduct(data.data(), data.size());
                    if (auto error = std::get_if<AssetError>(&decoded))
                        throw std::runtime_error(entry.Path + ": " + error->Message);
                    targets.push_back(*std::get<TextureData>(decoded).RenderTexture);
                }
            }
            Canvas |= type == AssetType::UI;
            Video |= type == AssetType::VideoClip;
            VfxSystem |= type == AssetType::VfxSystem;
            if (type == AssetType::Prefab && prefabDefaults)
            {
                auto bytes = provider.Read(*record);
                if (auto error = std::get_if<AssetError>(&bytes))
                    throw std::runtime_error(entry.Path + ": " + error->Message);
                const auto& data    = std::get<std::vector<std::byte>>(bytes);
                auto        decoded = DecodePrefabProduct(data.data(), data.size());
                if (auto error = std::get_if<AssetError>(&decoded))
                    throw std::runtime_error(entry.Path + ": " + error->Message);
                inspect(*std::get<AuthoredPrefabData>(decoded).Document, true);
            }
            if (type == AssetType::VfxSystem)
            {
                auto bytes = provider.Read(*record);
                if (auto error = std::get_if<AssetError>(&bytes))
                    throw std::runtime_error(entry.Path + ": " + error->Message);
                const auto& data = std::get<std::vector<std::byte>>(bytes);
                auto loaded = Loader<VfxSystemAsset>().Load({entry.ID, AssetType::VfxSystem, data.data(), data.size()});
                if (auto error = std::get_if<AssetError>(&loaded))
                    throw std::runtime_error(entry.Path + ": " + error->Message);
                for (const auto& emitter : std::get<Ref<VfxSystemAsset>>(loaded)->GetData().Emitters)
                {
                    for (const auto& renderer : emitter.Settings.Renderers)
                    {
                        ParticleVolume |= renderer.Kind != Vfx::RendererKind::Mesh &&
                                          renderer.Lighting == Vfx::LightingEvaluation::Volume;
                        MeshShadow |= renderer.Kind == Vfx::RendererKind::Mesh && renderer.CastsShadows();
                        RibbonShadow |= renderer.Kind == Vfx::RendererKind::Ribbon && renderer.CastsShadows();
                        ParticleMesh |= renderer.Kind == Vfx::RendererKind::Mesh;
                        ParticleSprite |= renderer.Kind == Vfx::RendererKind::Sprite;
                        ParticleRibbon |= renderer.Kind == Vfx::RendererKind::Ribbon;
                    }
                    ParticleKernels(emitter);
                }
            }
            if (type != AssetType::Material)
                continue;
            auto bytes = provider.Read(*record);
            if (auto error = std::get_if<AssetError>(&bytes))
                throw std::runtime_error(entry.Path + ": " + error->Message);
            const auto& data    = std::get<std::vector<std::byte>>(bytes);
            auto        decoded = DecodeMaterialProduct(data.data(), data.size());
            if (auto error = std::get_if<AssetError>(&decoded))
                throw std::runtime_error(entry.Path + ": " + error->Message);
            const auto& material = std::get<MaterialData>(decoded);
            const auto  shader   = material.Shader.IsValid() ? material.Shader : StandardShaderID();
            if (!Scatter && IsStandardShader(shader) && material.Bindings)
                for (const auto& resource : MaterialShaderResources(GetStandardShader().Reflection))
                    for (const auto& block : material.Bindings->Uniforms)
                        if (block.Binding == resource.Binding)
                            for (const auto& write : block.Values)
                                if (!write.Path.empty() && write.Path.front().Member < resource.Members.size())
                                    if (auto values = std::get_if<std::vector<float>>(&write.Values);
                                        values && !values->empty() && values->front() > 0 &&
                                        resource.Members[write.Path.front().Member].Name == "SubsurfaceWeight")
                                        Scatter = true;
            DisabledPasses[shader].insert(material.DisabledPasses);
            materials.emplace(entry.ID, std::make_pair(shader, SurfaceState {material.Render, material.DisabledPasses}));
            includeState(shader, material.Render);
        }
        for (const auto& target : targets)
            if (auto material = materials.find(target.Material); material != materials.end())
                TextureTargets[material->second.first].insert(target.Format == RenderTextureFormat::RGBA16F ?
                    RenderHardware::Format::RGBA16Float : RenderHardware::Format::RGBA8Srgb);
        if (uses("Line") || uses("Trail") || uses("Ribbon"))
        {
            ribbons = Mesh = true;
            spriteMaterials.insert(SpriteLitMaterialID());
            spriteMaterials.insert(RibbonBlendMaterialID());
        }
        const bool scriptedSprites = uses("SpriteRenderer") || uses("RuntimeSprite") || uses("Tilemap");
        if (scriptedSprites)
        {
            Mesh = Instances = Sprites = true;
            spriteMaterials.insert(SpriteLitMaterialID());
            for (const auto& material : materials)
                spriteMaterials.insert(material.first);
        }
        dynamicMask |= uses("MaskInteraction") || uses("set_MaskInteraction");
        MaskedText |= dynamicMask && (Text || uses("TextRenderer"));
        MaskedParticles |= dynamicMask && VfxSystem;
        maskedSprite |= dynamicMask && Sprites;
        maskedRibbon |= animatedLineMask || animatedTrailMask || (dynamicMask && ribbons);
        SpriteMasks |= MaskedText || MaskedParticles || maskedSprite || maskedRibbon || uses("SpriteMask");
        OverlayMasks = Temporal && (MaskedText || MaskedParticles || maskedSprite || maskedRibbon) &&
                       (topText || uses("set_AlwaysOnTop"));
        if (dynamicMask || (maskedSprite && scriptedSprites))
            maskedMaterials.insert(spriteMaterials.begin(), spriteMaterials.end());
        if (animatedLineMask)
            maskedMaterials.insert(lineMaterials.begin(), lineMaterials.end());
        if (animatedTrailMask)
            maskedMaterials.insert(trailMaterials.begin(), trailMaterials.end());
        if (maskedSprite || maskedRibbon)
            maskedMaterials.insert(SpriteLitMaterialID());
        if (maskedRibbon)
            maskedMaterials.insert(RibbonBlendMaterialID());
        planeLights |= uses("Light2D") || uses("set_Lighting");
        if (planeLights)
            Mesh = Instances = Sprites = true;
        SortedSprites = planeLights || ribbons || SpriteMasks ||
                        (Sprites && (SortedSprites || uses("set_SortingLayer") || uses("set_SortingLayerID") ||
                                     uses("set_SortingOrder") || uses("SortingGroup") || uses("set_SortingGroup") ||
                                     uses("set_SortByCentre")));
        if (Sprites && (SortedSprites || Skin))
        {
            // Any plain quad in a sorted view can become a blended Standard draw.
            auto state      = GetSpriteMaterialAsset(SpriteUnlitMaterialID())->GetData().Render;
            state.AlphaMode = MaterialAlphaMode::Blend;
            includeState(StandardShaderID(), state);
            SpriteStates[StandardShaderID()].push_back(state);
            if (maskedSprite)
                MaskedStates[StandardShaderID()].push_back({state, {}});
            if (planeLights)
            {
                state.AlphaMode = MaterialAlphaMode::Additive;
                includeState(StandardShaderID(), state);
                SpriteStates[StandardShaderID()].push_back(state);
            }
        }
        if (uses("RuntimeMesh") || uses("MeshRenderer"))
            Mesh = Instances = true;
        // Awake and timeline updates run after the loading render. A new clear mode or
        // capture can need different Standard surfaces on the very first playable frame.
        dynamicClear |= uses("set_Clear");
        const bool dynamicOutput = (outputTrack && lightweightCamera) || uses("set_Output") || uses("set_FullQuality");
        StageStandard = !dynamicClear && !dynamicOutput && !Sprites && !ribbons && !uses("RuntimeMesh") &&
                        !uses("MeshRenderer") && !uses("RuntimeMaterial") && !(prefabMesh && uses("Instantiate"));
        SecondUV = uses("SetUV1");
        if (uses("set_RenderCustomDepth") || uses("set_CustomStencil"))
            Stencils.insert(0);
        // Newly created directional lights cast by default. Other light types start disabled
        // but keep their default ray method when a script switches casting on.
        const bool create = uses("AddComponent");
        const bool toggle = uses("set_CastShadows") || animatedShadows;
        const bool newCaster = create && (uses("DirectionalLight") ||
            (toggle && (uses("PointLight") || uses("AreaLight") || uses("SpotLight"))));
        TraceShadows |= (newCaster && ShadowSettings {}.Method == ShadowMethod::RayTraced) ||
                        (toggle && disabledRay);
        ShadowLights |= !ShadowBiases.empty() || newCaster || (toggle && authoredLight) || productsOnly;
        Reflections |= productsOnly;
        AutomaticExposure |= productsOnly || uses("Exposure");
        Fog |= uses("Fog");
        Text |= uses("TextRenderer");
        PlaneText |= uses("set_Lighting");
        Canvas |= uses("UIScreenComponent");
        Spot |= uses("SpotLight");
        Scatter |= uses("SetMaterialParameter") || uses("RuntimeMaterial");
        // Products can precede the scene that uses them in the export plan.
        for (auto id : spriteMaterials)
        {
            auto includeSprite = [&](AssetID shader, SurfaceState state) {
                auto add = [&](const MaterialRenderState& render) {
                    includeState(shader, render);
                    SpriteStates[shader].push_back(render);
                    if (maskedMaterials.count(id))
                        MaskedStates[shader].push_back({render, state.DisabledPasses});
                };
                add(SpriteRenderState(state.Render));
                state.Render.DoubleSided = false;
                add(state.Render);
            };
            if (auto builtin = GetSpriteMaterialAsset(id))
                includeSprite(StandardShaderID(), {builtin->GetData().Render, {}});
            else if (auto it = materials.find(id); it != materials.end())
                includeSprite(it->second.first, it->second.second);
        }
        if (Temporal)
            for (auto& [shader, states] : MaskedStates)
                for (auto state : std::vector<SurfaceState>(states))
                {
                    state.Render.TemporalResponse = MaterialTemporalResponse::Composition;
                    includeState(shader, state.Render);
                    SpriteStates[shader].push_back(state.Render);
                    states.push_back(std::move(state));
                }
        if (uses("GamePicture") || dynamicMode || (fixedPicture && dynamicFilter))
            PaddedPicture = SharpSprites = true;
        SharpSprites |= fixedPicture && filteredAA;
        if (SharpSprites)
            includeCamera(AntiAliasing::None);
        Occlusion = aoEnabled;
        TraceAO &= aoEnabled;
        CameraCoverage |= dynamicClear;
        TraceShadows |= ShadowLights && uses("set_ShadowMethod");
        Bloom |= uses("Bloom") || uses("Lens");
        Dof |= uses("DepthOfField");
        CaptureProbes |= uses("ReflectionProbe");
        if (dynamicOutput || uses("AddComponent"))
            includeCamera(AntiAliasing::None);
        // Reflection captures render a single-sample scene even with an MSAA camera.
        Pipelines.RequestedSamples = SingleSample || CaptureProbes || Samples == 1 ? Samples : Samples & ~1u;
        Effects                    = ParticleMesh || ParticleSprite || ParticleRibbon;
        Mesh |= MeshShadow || RibbonShadow;
        Probes |= Fog || VfxSystem;
        Builtins();
        Products(plan, provider);
        for (auto stencil : Stencils)
            PictureDepthPipelines(*this, false, stencil, Instances, Skin, SecondUV);
        for (const auto& item : m_RayLayouts)
        {
            auto linked = item.second;
            linked.Hits.clear();
            Pipelines.Add(std::move(linked), Library);
            auto direct = item.second;
            direct.Libraries.clear();
            Pipelines.Add(std::move(direct), Library);
        }

        // Reflection can reach any API, but only the concrete references are known
        // startup requirements. Keep the conservative inventory above, even for one scene.
        const auto start = std::find_if(plan.Entries.begin(), plan.Entries.end(), [](const ExportEntry& entry) {
            return entry.Kind == "Scene" && entry.Reason == "Start scene";
        });
        const bool dynamicScripts = scripts && plan.ScriptReferences.count("*");
        if (start != plan.Entries.end() &&
            (dynamicScripts || std::count_if(plan.Entries.begin(), plan.Entries.end(), [](const ExportEntry& entry) {
                return entry.Kind == "Scene";
            }) > 1))
        {
            auto prepare = [&](const ExportEntry& level) {
                auto scene = plan;
                if (dynamicScripts)
                {
                    scene.ScriptReferences.erase("*");
                    scene.ScannedScripts = true;
                }
                const auto products = plan.SceneProducts.find(level.Input);
                scene.Entries.erase(std::remove_if(scene.Entries.begin(),
                                                   scene.Entries.end(),
                                                   [&](const ExportEntry& entry) {
                                                       if (entry.Kind == "Scene")
                                                           return entry.Path != level.Path;
                                                       return entry.ID.IsValid() && products != plan.SceneProducts.end() &&
                                                              !products->second.count(entry.ID);
                                                   }),
                                    scene.Entries.end());
                ShaderCook batch(&Library);
                batch.Cancel = Cancel;
                batch.Game(scene, provider);
                return std::move(batch.Pipelines);
            };
            auto startup = prepare(*start);
            Pipelines.Prioritize(startup);
            Pipelines.RecordScene(start->Path, startup);
            for (const auto& level : plan.Entries)
                if (level.Kind == "Scene" && level.Path != start->Path)
                    Pipelines.RecordScene(level.Path, prepare(level));
        }
    }

    void ShaderCook::Builtins()
    {
        const ShadowSettings defaults;
        ShadowBiases.emplace(defaults.ConstantBias, defaults.SlopeBias);
        if (GetShaderLibrary())
            throw std::logic_error("Shader export requires project mode");
        const Shaders::Family* families[] = {
#define KANS_SHADER_FAMILY(id, unit) &Shaders::id,
#include "Kans3D/Renderer/Shading/ShaderFamilies.inc"
#undef KANS_SHADER_FAMILY
        };
        for (auto family : families)
            for (unsigned i = 0; i < family->Count; ++i)
            {
                if (GameOnly &&
                    ((family == &Shaders::CameraPicture && i == 7 && !PaddedPicture) ||
                     (family == &Shaders::Ssr && !Reflections) ||
                     ((family == &Shaders::Exposure || family == &Shaders::ExposureFrame) && !AutomaticExposure) ||
                     (family == &Shaders::Bloom && !Bloom) || (family == &Shaders::Dof && !Dof) ||
                     ((family == &Shaders::Object || family == &Shaders::VelocityBindless) && !Temporal &&
                      !TraceShadows && !Occlusion && !Reflections) ||
                     (family == &Shaders::ClearShadow && !ShadowLights) ||
                     (family == &Shaders::Object && (!Mesh || ((i & 4) && !Skin) || ((i & 2) && !Instances))) ||
                     (family == &Shaders::Diffusion && !Scatter) ||
                     (family == &Shaders::Text && (!Text || (i == 2 && !PlaneText))) ||
                     (family == &Shaders::Sprite && !Sprites && !SpriteMasks && !PluginSprites) ||
                     (family == &Shaders::VelocityBindless && (!Mesh || !Instances)) ||
                     (family == &Shaders::Gtao && !Occlusion) ||
                     (family == &Shaders::ParticleLighting && !ParticleVolume) ||
                     (family == &Shaders::Cookie && !Spot) || (family == &Shaders::Beam && (!Fog || !Spot)) ||
                     ((family == &Shaders::Froxel || family == &Shaders::FogBackground) && !Fog) ||
                     (family == &Shaders::Injection && !VfxSystem) ||
                     (family == &Shaders::HalfEffects && !Fog && !Effects) || (family == &Shaders::Fsr && !Temporal) ||
                     (family == &Shaders::UIBlur && !Canvas) || (family == &Shaders::VfxAuxiliary && !VfxSystem) ||
                     (family == &Shaders::Video && !Video) || (family == &Shaders::RayAO && !TraceAO) ||
                     (family == &Shaders::ShadowFilters && !TraceShadows) ||
                     (family == &Shaders::ProbeUpdates && !TraceGI) ||
                     ((family == &Shaders::ProbeCapture || family == &Shaders::ProbeFilter) && !CaptureProbes) ||
                     (family == &Shaders::SkinDeformation && !Skin) ||
                     (family == &Shaders::PostDeformation && !Skin && !Post) ||
                     (family == &Shaders::PathDistribution) ||
                     (family == &Shaders::OpaqueShadow && (!Mesh || !ShadowLights)) ||
                     (family == &Shaders::UI && !Canvas)))
                    continue;
                if (family == &Shaders::Beam && i < 2)
                {
                    const auto key = ShaderVariantKey({}, {ShaderOperation::Beam, i});
                    Build(key, [&] { return RequireShader((*family)(i).Product()).Code; });
                    FullscreenPipelines(*this, key, *family, i);
                    continue;
                }
                const auto source = (*family)(i);
                if (source.Compute.empty())
                    Graphics(
                        source.Label, source.Vertex, source.Fragment, source.Skin, source.Particles, source.Bindless);
                else if (source.Includes)
                    Compute(source.Label, source.Compute, *source.Includes, family == &Shaders::Fsr);
                else
                    Compute(source.Label, source.Compute, {}, family == &Shaders::Fsr);
                if (source.Compute.empty())
                {
                    const auto key = ShaderSourceKey(ShaderOperation::Graphics, source.Vertex, source.Fragment);
                    if (family == &Shaders::UI || family == &Shaders::Text || family == &Shaders::Sprite)
                        CanvasPipelines(*this, key, false, *family, i != 0 && !(family == &Shaders::Text && i == 2));
                    else
                        FullscreenPipelines(*this, key, *family, i);
                }
            }
        // Reordered stages use exactly the layout of the matching portable program.
        std::map<RayLayoutKey, PipelineRecipe> portable;
        if (!GameOnly || Mesh || Probes)
            VisitRayPrograms([&](const RaySources& row) {
                using Kind = RayTracingScene::TraceKind;
                // Path tracing is an editor view. The game uses the forward renderer.
                if (GameOnly &&
                    (row.Kind == Kind::Path || (row.Kind == Kind::Shadow && !TraceShadows) ||
                     (row.Kind == Kind::Reflection && !TraceReflections) || (row.Kind == Kind::AO && !TraceAO) ||
                     (row.Kind == Kind::Probe && (!TraceGI || (row.Flags & 1))) ||
                     (!Mesh && (row.Kind != Kind::Probe || row.Textures))))
                    return;
                RayLayoutKey   group {uint32_t(row.Kind), row.Textures};
                PipelineRecipe recipe;
                for (const auto& module : row.Modules)
                {
                    Ray(module.Stage, module.Source, "Ray tracing");
                    const auto& key = module.Key;
                    if (module.Stage == ShaderProductStage::RayGeneration)
                    {
                        if (!row.Reorder)
                            portable[group] = RayLayout(*Library.Find(key), row.Textures);
                        recipe                   = portable.at(group);
                        recipe.SingleSampleView  = row.Kind == Kind::Reflection;
                        recipe.Program           = key;
                        recipe.PayloadBytes      = RayPayloadSize(row.Kind);
                        recipe.InvocationReorder = row.Reorder;
                        recipe.RayQuery =
                            module.Source.find("#extension GL_EXT_ray_query : require") != std::string::npos;
                    }
                    else
                        recipe.Miss.push_back(key);
                }
                m_RayLayouts.emplace(group, std::move(recipe));
            });
        if (!GameOnly || Mesh || Probes)
            Hits({});
        if (!GameOnly || VfxSystem)
        {
            Compute("CompactAlive", ComputeShaders::CompactAlive);
            Compute("CompactAliveFinalize", ComputeShaders::CompactAliveFinalize);
        }
        for (auto op : {ShaderOperation::Standard, ShaderOperation::Smoke})
            for (auto choice : StandardVariants)
            {
                const auto  key    = ShaderVariantKey({}, choice.Selection(op));
                const bool  cached = m_Previous && m_Previous->Find(key);
                const auto& shader = cached ? m_Previous->Builtin(key) :
                                     op == ShaderOperation::Standard ?
                                              GetStandardShader(choice.Particle, choice.Volume) :
                                              GetSixWaySmokeShader(choice.Particle, choice.Volume);
                if (cached)
                    ++Reused;
                Library.AddBuiltin(key, shader);
                if (!choice.Particle && (!GameOnly || Effects || (Mesh && op == ShaderOperation::Standard) ||
                                         TextureTargets.count(op == ShaderOperation::Standard ? StandardShaderID() :
                                                                                               SixWaySmokeShaderID())))
                {
                    CurrentShader = op == ShaderOperation::Standard ? StandardShaderID() : SixWaySmokeShaderID();
                    States = Materials[CurrentShader];
                    if (GameOnly && op == ShaderOperation::Smoke)
                        States.push_back(GetSixWaySmokeMaterialAsset()->GetData().Render);
                    else
                    {
                        States.push_back({});
                        if (Mesh && op == ShaderOperation::Standard)
                        {
                            MaterialRenderState twoSided;
                            twoSided.DoubleSided = true;
                            States.push_back(twoSided);
                        }
                    }
                    Material(shader, op == ShaderOperation::Standard, op == ShaderOperation::Smoke);
                }
            }
    }

    void ShaderCook::Products(const ExportPlan& plan, const IAssetProvider& provider)
    {
        if (!plan.Errors.empty() || !plan.Registry)
            throw std::invalid_argument(plan.Errors.empty() ? "Missing export registry" : plan.Errors.front());
        for (const auto& entry : plan.Entries)
        {
            if (!entry.ID.IsValid() || IsBuiltinAsset(entry.ID))
                continue;
            const auto record = plan.Registry->Find(entry.ID, "vulkan12");
            if (!record)
                throw std::runtime_error(entry.Reason + ": missing " + entry.Path);
            if (!GameOnly && record->Metadata.Type == AssetType::VfxSystem)
            {
                auto bytes = provider.Read(*record);
                if (auto error = std::get_if<AssetError>(&bytes))
                    throw std::runtime_error(entry.Path + ": " + error->Message);
                const auto& data = std::get<std::vector<std::byte>>(bytes);
                auto loaded = Loader<VfxSystemAsset>().Load({entry.ID, AssetType::VfxSystem, data.data(), data.size()});
                if (auto error = std::get_if<AssetError>(&loaded))
                    throw std::runtime_error(entry.Path + ": " + error->Message);
                for (const auto& emitter : std::get<Ref<VfxSystemAsset>>(loaded)->GetData().Emitters)
                {
                    ParticleKernels(emitter);
                }
            }
            if (record->Metadata.Type != AssetType::Shader)
                continue;
            try
            {
                auto load = [&](auto bytes) -> std::variant<Ref<ShaderDataAsset>, AssetError> {
                    if (auto error = std::get_if<AssetError>(&bytes))
                        return *error;
                    const auto& data = std::get<std::vector<std::byte>>(bytes);
                    return Loader<ShaderDataAsset>().Load({entry.ID, AssetType::Shader, data.data(), data.size()});
                };
                auto result = load(provider.Read(*record));
                if (auto error = std::get_if<AssetError>(&result);
                    error && error->Code == AssetErrorCode::StaleShaderContract)
                    result = load(provider.RebuildStale(*record));
                if (auto error = std::get_if<AssetError>(&result))
                    throw std::runtime_error(error->Message);
                const auto& data = std::get<Ref<ShaderDataAsset>>(result)->GetData();
                if (!data.RayTracingWarning.empty())
                    Warnings.push_back(entry.Path + ": " + data.RayTracingWarning);
                CurrentShader = entry.ID;
                States = Materials[entry.ID];
                if (States.empty())
                    States.push_back({});
                Material(data);
            }
            catch (const std::exception& error)
            {
                throw std::runtime_error(entry.Reason + " (" + entry.Path + "): " + error.what());
            }
        }
    }
} // namespace Kans
