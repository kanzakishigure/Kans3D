#include "kspch.h"
#include "Kans3D/Renderer/Shading/MaterialVariants.h"
#include "ShaderCook.h"
#include "MaterialPipeline.h"
#include "MaterialPass.h"
#include "MeshInstances.h"
#include "Kans3D/Asset/Runtime/MaterialShaderInterface.h"
#include <set>
#include <spirv_cross/spirv_cross.hpp>
#include "Kans3D/Asset/Loader/Loader.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Asset/Storage/AssetProvider.h"
#include "Kans3D/Project/ExportPlan.h"
#include "Kans3D/RHI/RayTracing.h"
#include "Kans3D/Renderer/Particles/ParticleSprite.h"
#include "Kans3D/VFX/VfxGpu.h"
#include "Kans3D/VFX/VfxSystemAsset.h"
#include "../2D/UIRenderer.h"
#include "../2D/CanvasPipeline.h"
#include "../RayTracing/RayVariants.h"
#include "ComputeShaders.h"
#include "DepthNormals.h"
#include "InternalShader.h"
#include "RenderTextureShader.h"
#include "ShaderFamily.h"
#include "Skinning.h"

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
                    recipe.Layouts.front().Entries.push_back(
                        {compiler.get_decoration(resource.id, spv::DecorationBinding), type});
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
                        group.Entries.push_back({binding.Binding, PipelineBinding(binding.Kind)});
                    }
            }
            if (!material && slots.empty())
                recipe.Layouts.clear();
            if (material)
                recipe.Layouts[1].Group = 1;
            return recipe;
        }

        void MeshPipelines(ShaderCook& cook, const std::string& key, const ShaderPassState* pass)
        {
            const GpuMesh mesh;
            auto          recipe = GraphicsRecipe(cook, key, true);
            const auto&   code   = *cook.Library.Find(key);
            std::string   instanced;
            for (const auto& module : code.Modules)
                if (module.Stage == ShaderProductStage::Vertex)
                    instanced = ShaderVariantKey({{module}}, {ShaderOperation::Instances});
            const auto       skin              = ShaderVariantKey(code, {ShaderOperation::Skin});
            const bool       supportsSkin      = cook.Library.Find(skin) != nullptr;
            const bool       supportsInstances = cook.Library.Find(instanced) != nullptr;
            MaterialPassData data;
            for (auto color : {RenderHardware::Format::RGBA8Unorm, RenderHardware::Format::RGBA16Float})
                for (auto samples : {1u, 2u, 4u, 8u})
                    for (auto alpha : {MaterialAlphaMode::Opaque,
                                       MaterialAlphaMode::Mask,
                                       MaterialAlphaMode::Additive,
                                       MaterialAlphaMode::Blend,
                                       MaterialAlphaMode::Premultiplied})
                        for (bool doubleSided : {false, true})
                        {
                            data.ColorFormats       = {color};
                            data.Samples            = samples;
                            data.Render.AlphaMode   = alpha;
                            data.Render.DoubleSided = doubleSided;
                            auto& desc              = recipe.Graphics;
                            desc                    = {};
                            desc.Samples            = samples;
                            desc.AlphaToCoverage    = samples > 1 && alpha == MaterialAlphaMode::Mask;
                            desc.VertexBindings     = mesh.VertexBindings;
                            desc.Attributes         = mesh.Attributes;
                            ConfigureMaterialPipeline(desc, data, pass);
                            cook.Pipelines.Add(recipe, cook.Library);
                            if (supportsInstances)
                            {
                                auto batch   = recipe;
                                batch.Vertex = instanced;
                                AddInstanceMatrixInput(batch.Graphics);
                                cook.Pipelines.Add(std::move(batch), cook.Library);
                            }
                            if (supportsSkin)
                            {
                                using namespace RenderHardware;
                                auto animated   = recipe;
                                animated.Vertex = skin;
                                animated.Layouts.push_back({2,
                                                            {{0, BindingType::ReadOnlyStorageBuffer},
                                                             {1, BindingType::ReadOnlyStorageBuffer}}});
                                animated.Graphics.VertexBindings.push_back({1, 32, false});
                                animated.Graphics.Attributes.push_back({5, 1, 0, VertexFormat::Uint4});
                                animated.Graphics.Attributes.push_back({6, 1, 16, VertexFormat::Float4});
                                cook.Pipelines.Add(std::move(animated), cook.Library);
                            }
                        }
        }

        void
        FullscreenPipelines(ShaderCook& cook, const std::string& key, const Shaders::Family& family, unsigned index)
        {
            using namespace RenderHardware;
            using namespace Shaders;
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
                    if ((tone && (index >= 4) != (samples > 1)) || (!tone && &family != &Fill && samples > 1))
                        continue;
                    desc.Samples = samples;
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

        void CanvasPipelines(ShaderCook&            cook,
                             const std::string&     key,
                             bool                   material,
                             const Shaders::Family& family = Shaders::UI,
                             bool                   shadow = false)
        {
            using Format = RenderHardware::Format;
            auto  recipe = GraphicsRecipe(cook, key, material);
            auto& desc   = recipe.Graphics;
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
            for (auto color : {Format::RGBA8Unorm, Format::RGBA8Srgb, Format::RGBA16Float})
                for (auto samples : {1u, 2u, 4u, 8u})
                    for (unsigned mode = 0; mode < 5; ++mode)
                        for (bool masks : {false, true})
                            for (auto depth : {Format::Depth32Float, Format::Depth24Stencil8})
                            {
                                desc.Samples      = samples;
                                desc.ColorFormats = {color};
                                if (masks)
                                    desc.ColorFormats.push_back(Format::RG8Unorm);
                                desc.HasDepthStencil    = mode != 0;
                                desc.DepthStencilFormat = desc.HasDepthStencil ? depth : Format::Depth32Float;
                                if (&family == &Shaders::Sprite)
                                {
                                    ImmediatePassState state;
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
                            }
        }
    } // namespace

    const ShaderProgramCode& ShaderCook::Build(const std::string&                        key,
                                               const std::function<ShaderProgramCode()>& generate)
    {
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
                             const std::map<std::string, std::string>& includes)
    {
        const auto  key = ShaderSourceKey(ShaderOperation::Compute, source, {}, includes);
        const auto& code =
            Build(key, [&] { return RequireShader(GetInternalComputeShaderData(name, source, includes)).Code; });
        Pipelines.Add(ComputePipelineRecipe(key, code), Library);
    }

    void ShaderCook::Ray(ShaderProductStage stage, const std::string& source, const std::string& name)
    {
        Build(ShaderSourceKey(ShaderOperation::Ray, source, {}, {}, uint32_t(stage)),
              [&] { return RenderHardware::CompileRayTracingShader(stage, source, name).Code; });
    }

    void ShaderCook::Surface(PipelineRecipe         recipe,
                             ShaderOutputSpace      space,
                             const ShaderPassState* pass,
                             bool                   scatter,
                             bool                   particle)
    {
        // Forward targets have one to three base colours. Diffusion inserts three more.
        // Keep the unchanged vertex out of the fragment permutation space.
        using namespace RenderHardware;
        const auto&           code = *Library.Find(recipe.Program);
        const auto            base = FragmentCode(code);
        std::set<std::string> described;
        const GpuMesh         mesh;
        if (!particle && recipe.Graphics.VertexBindings.empty())
        {
            recipe.Graphics.VertexBindings = mesh.VertexBindings;
            recipe.Graphics.Attributes     = mesh.Attributes;
        }
        if (scatter)
            recipe.Layouts[0].Entries.push_back({EngineBindingCount, BindingType::CombinedTextureSampler});
        for (auto alpha : {MaterialAlphaMode::Opaque,
                           MaterialAlphaMode::Blend,
                           MaterialAlphaMode::Additive,
                           MaterialAlphaMode::Premultiplied})
            for (auto response : {MaterialTemporalResponse::Default,
                                  MaterialTemporalResponse::Reactive,
                                  MaterialTemporalResponse::Composition})
                for (bool temporal : {false, true})
                    for (bool invalidate : {false, true})
                        for (bool deferred : {false, true})
                            for (uint32_t colors = 1; colors <= 3; ++colors)
                            {
                                if ((!temporal && response != MaterialTemporalResponse::Default) ||
                                    (invalidate && (pass || particle || IsTransparentMaterial(alpha))) ||
                                    (particle && deferred) || (scatter && IsTransparentMaterial(alpha)))
                                    continue;
                                MaterialRenderState render;
                                render.AlphaMode        = alpha;
                                render.TemporalResponse = response;
                                const uint32_t location = colors + (scatter ? 3 : 0) + temporal + invalidate - 1;
                                if (location >= (scatter ? 8u : 4u))
                                    continue;
                                const auto steps = SurfaceVariants(
                                    {location, temporal, invalidate, true, deferred, scatter, space, pass}, render);
                                const auto* current = &base;
                                for (const auto& step : steps)
                                {
                                    const auto key = ShaderVariantKey(*current, step);
                                    current        = &Build(key, [&] {
                                        auto input = code;
                                        for (auto& module : input.Modules)
                                            if (module.Stage == ShaderProductStage::Fragment)
                                                module = current->Modules.front();
                                        return FragmentCode(ApplySurfaceVariants(std::move(input), {step}));
                                    });
                                    if (!described.insert(key).second)
                                        continue;
                                    auto pipeline     = recipe;
                                    pipeline.Fragment = key;
                                    if (step.Operation == ShaderOperation::Fog)
                                        pipeline.Layouts.push_back(FogLayoutDescription());
                                    MaterialPassData data;
                                    data.Render  = render;
                                    data.Scatter = scatter;
                                    data.InvalidatePrepassNormals =
                                        invalidate && step.Operation != ShaderOperation::Temporal;
                                    data.WriteTemporalMasks = temporal;
                                    data.ColorFormats.assign(colors,
                                                             space == ShaderOutputSpace::Display ? Format::RGBA8Srgb :
                                                                                                   Format::RGBA16Float);
                                    if (scatter)
                                        data.ColorFormats.insert(
                                            data.ColorFormats.begin() + 1,
                                            {Format::RGBA16Float, Format::RGBA16Float, Format::RGBA8Unorm});
                                    if (data.InvalidatePrepassNormals || (invalidate && temporal))
                                        data.ColorFormats.push_back(Format::RGBA16Float);
                                    if (temporal)
                                        data.ColorFormats.push_back(Format::RG8Unorm);
                                    ConfigureMaterialPipeline(pipeline.Graphics, data, pass);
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
                if (choice.Volume && !volume)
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
        if (!shader.RaySurfaceSource.empty() && !standard)
            Hits(std::make_shared<const ShaderData>(shader));
        MakeSurfacePositionInvariant(shader);
        const auto original = ShaderVariantKey(
            shader.Code, {ShaderOperation::Original, uint32_t(shader.Domain), uint32_t(shader.OutputSpace)});
        Library.Add(original, shader.Code);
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
            ShaderData  texture;
            texture.OutputSpace = shader.OutputSpace;
            texture.Code        = Build(ShaderVariantKey(FragmentCode(source), {ShaderOperation::RenderTexture}),
                                        [&] { return RequireShader(RenderTextureProgram(shader)).Code; });
            MakeSurfacePositionInvariant(texture);
            Library.Add(
                ShaderVariantKey(texture.Code,
                                 {ShaderOperation::Original, uint32_t(texture.Domain), uint32_t(texture.OutputSpace)}),
                texture.Code);
        }
        if (shader.Domain != ShaderDomain::Surface)
            return;
        auto passes = std::move(shader.Passes);
        shader.Passes.clear();
        Geometry(shader, true, true, standard || smoke, false);
        MeshPipelines(*this, original, nullptr);
        Surface(GraphicsRecipe(*this, original, true), shader.OutputSpace, nullptr, false, false);
        for (const auto& pass : passes)
        {
            auto extra = shader;
            extra.Code = pass.Code;
            Library.Add(ShaderVariantKey(extra.Code, {ShaderOperation::Original}), extra.Code);
            const bool depth = pass.Tag == "ShadowCaster" || pass.Tag == "DepthOnly";
            Geometry(extra, true, true, false, depth);
            if (!depth)
            {
                MeshPipelines(*this, ShaderVariantKey(extra.Code, {ShaderOperation::Original}), &pass.State);
                Surface(GraphicsRecipe(*this, ShaderVariantKey(extra.Code, {ShaderOperation::Original}), true),
                        shader.OutputSpace,
                        &pass.State,
                        false,
                        false);
            }
            if (pass.Tag == "ShadowCaster")
                Build(ShaderVariantKey(extra.Code, {ShaderOperation::DeformedShadow}),
                      [&] { return RequireShader(MakeDeformedShadowShader(extra)).Code; });
            if (pass.Tag == "DepthOnly")
            {
                const auto  key      = ShaderVariantKey(FragmentCode(extra.Code), {ShaderOperation::DepthOnly});
                const auto& fragment = Build(
                    key, [&] { return FragmentCode(RequireShader(MakeDepthOnlyPrepassShader(extra.Code)).Code); });
                for (auto& module : extra.Code.Modules)
                    if (module.Stage == ShaderProductStage::Fragment)
                        module = fragment.Modules.front();
                Geometry(extra, true, false, false, true);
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
            if (!choice.Depth)
                Surface(standardRecipe(key, true, true), shader.OutputSpace, nullptr, false, false);
            else
                Build(ShaderVariantKey(FragmentCode(shader.Code),
                                       {ShaderOperation::DepthNormals, uint32_t(choice.Reflections)}),
                      [&] {
                          return FragmentCode(
                              RequireShader(MakeStandardDepthNormalsShader(shader, choice.Reflections)).Code);
                      });
        }
        for (auto choice : ScatteringVariants)
        {
            const auto key = ShaderVariantKey(choice.Instanced ? ShaderProgramCode {} : FragmentCode(shader.Code),
                                              choice.Selection());
            Build(key, [&] { return MakeScatteringShader(shader.Code, choice.Instanced, choice.Bindless).Code; });
            Surface(standardRecipe(key, choice.Bindless, choice.Instanced), shader.OutputSpace, nullptr, true, false);
        }
    }

    void ShaderCook::Hits(const std::shared_ptr<const ShaderData>& material)
    {
        VisitRayHits(material, [&](const RaySources& row) {
            PipelineRecipe::Hit hit;
            for (const auto& module : row.Modules)
            {
                Build(module.Key, [&] {
                    return RenderHardware::CompileRayTracingShader(module.Stage, module.Source, "Material hit").Code;
                });
                (module.Stage == ShaderProductStage::ClosestHit ? hit.Closest : hit.Any) = module.Key;
            }
            const auto range = m_RayLayouts.equal_range({uint32_t(row.Kind), row.Textures});
            for (auto it = range.first; it != range.second; ++it)
            {
                auto recipe = it->second;
                recipe.Kind = PipelineKind::HitLibrary;
                recipe.Program.clear();
                recipe.Miss.clear();
                recipe.Hits.push_back(hit);
                const auto dependency = Pipelines.Add(recipe, Library);
                recipe                = it->second;
                recipe.Hits.push_back(hit);
                Pipelines.Add(recipe, Library);
                recipe.Hits.clear();
                recipe.Libraries.push_back(dependency);
                Pipelines.Add(recipe, Library);
            }
        });
    }

    void ShaderCook::Builtins()
    {
        if (GetShaderLibrary())
            throw std::logic_error("Shader export requires project mode");
        const Shaders::Family* families[] = {
#define KANS_SHADER_FAMILY(id, unit) &Shaders::id,
#include "ShaderFamilies.inc"
#undef KANS_SHADER_FAMILY
        };
        for (auto family : families)
            for (unsigned i = 0; i < family->Count; ++i)
            {
                if (family == &Shaders::Beam && i < 2)
                {
                    Build(ShaderVariantKey({}, {ShaderOperation::Beam, i}),
                          [&] { return RequireShader((*family)(i).Product()).Code; });
                    continue;
                }
                const auto source = (*family)(i);
                if (source.Compute.empty())
                    Graphics(
                        source.Label, source.Vertex, source.Fragment, source.Skin, source.Particles, source.Bindless);
                else if (source.Includes)
                    Compute(source.Label, source.Compute, *source.Includes);
                else
                    Compute(source.Label, source.Compute);
                if (source.Compute.empty())
                {
                    const auto key = ShaderSourceKey(ShaderOperation::Graphics, source.Vertex, source.Fragment);
                    if (family == &Shaders::UI || family == &Shaders::Text || family == &Shaders::Sprite)
                        CanvasPipelines(*this, key, false, *family, i != 0);
                    else
                        FullscreenPipelines(*this, key, *family, i);
                }
            }
        // Reordered stages use exactly the layout of the matching portable program.
        std::map<RayLayoutKey, PipelineRecipe> portable;
        VisitRayPrograms([&](const RaySources& row) {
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
                    recipe.Program           = key;
                    recipe.PayloadBytes      = RayPayloadSize(row.Kind);
                    recipe.InvocationReorder = row.Reorder;
                    recipe.RayQuery = module.Source.find("#extension GL_EXT_ray_query : require") != std::string::npos;
                }
                else
                    recipe.Miss.push_back(key);
            }
            m_RayLayouts.emplace(group, std::move(recipe));
        });
        Hits({});
        Compute("CompactAlive", ComputeShaders::CompactAlive);
        Compute("CompactAliveFinalize", ComputeShaders::CompactAliveFinalize);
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
                if (!choice.Particle)
                    Material(shader, op == ShaderOperation::Standard, op == ShaderOperation::Smoke);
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
            if (record->Metadata.Type == AssetType::VfxSystem)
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
                    if (emitter.Settings.Target != Vfx::SimTarget::GPU)
                        continue;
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
                Material(data);
            }
            catch (const std::exception& error)
            {
                throw std::runtime_error(entry.Reason + " (" + entry.Path + "): " + error.what());
            }
        }
    }
} // namespace Kans
