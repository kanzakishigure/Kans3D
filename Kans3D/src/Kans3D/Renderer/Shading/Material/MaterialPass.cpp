#include "kspch.h"
#include "Kans3D/Renderer/Shading/Material/MaterialPass.h"
#include <chrono>
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/RHI/PipelineKey.h"
#include "Kans3D/RHI/Vulkan/VulkanDevice.h"
#include "Kans3D/Renderer/2D/CanvasPipeline.h"
#include "Kans3D/Renderer/Lighting/AreaLights.h"
#include "Kans3D/Renderer/Lighting/Fog.h"
#include "Kans3D/Renderer/Lighting/ShadowMaps.h"
#include "Kans3D/Renderer/Shading/Material/DepthNormals.h"
#include "Kans3D/Renderer/Shading/Pipeline/FrameUniforms.h"
#include "Kans3D/Renderer/Shading/Material/MaterialOffsets.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFault.h"
#include "Kans3D/Renderer/Shading/Library/ShaderLibrary.h"
#include "MaterialPipeline.h"
#include "Kans3D/Renderer/Shading/Library/ShaderVariant.h"

namespace Kans
{
    // Private to the Standard scattering variant, outside the published engine layout.
    static constexpr uint32_t ThicknessSlot = EngineBindingCount;
    static_assert(ThicknessSlot == 54, "Update the matching kans_Thickness shader binding");

    static RenderHardware::Handle<RenderHardware::BindGroup>
    MaterialEngineGroup(RenderAssetCache& cache, const GpuShader& shader, const MaterialPassData& data,
                        const RenderHardware::Handle<RenderHardware::BindGroupLayout>& layout)
    {
        using namespace RenderHardware;
        auto          device = cache.GetDevice();
        auto          last   = shader.EngineResources.rbegin();
        while (last != shader.EngineResources.rend() && last->Binding > uint32_t(EngineBinding::ClusterLights))
            ++last;
        const bool    hasClusters =
            last != shader.EngineResources.rend() && last->Binding == uint32_t(EngineBinding::ClusterLights);
        if (hasClusters)
            ++last;
        const bool    hasParameters =
            last != shader.EngineResources.rend() && last->Binding == uint32_t(EngineBinding::MaterialParameters);
        const auto parameters = hasParameters ? cache.GetMaterialParameterBuffer(data.MaterialParameters) : nullptr;
        if (hasParameters)
            ++last;
        std::array<char, 64 * sizeof(const void*) + 1> key;
        size_t                                         keyBytes = 1;
        key[0]                                                  = 'E';
        std::shared_ptr<ShadowResources>    shadows;
        std::shared_ptr<AreaLightResources> area;
        if (data.UniformStorage)
        {
            const auto add = [&](const auto& handle) {
                const void* pointer = handle.get();
                std::memcpy(key.data() + keyBytes, &pointer, sizeof(pointer));
                keyBytes += sizeof(pointer);
            };
            add(layout);
            if (data.Scatter)
                add(data.Thickness);
            add(data.ProbeList);
            add(data.VolumeList);
            add(data.ProbeAtlas);
            add(data.Frame);
            add(data.Object);
            add(parameters);
            if (hasClusters)
                add(data.ClusterLights);
            add(data.EnvironmentSampler);
            for (const auto& image : data.Environment)
                add(image);
            add(data.AmbientOcclusion);
            add(data.ContactDepth);
            add(data.ShadowMask);
            add(data.ShadowSlices);
            add(data.Reflections);
            if (last != shader.EngineResources.rend() && last->Binding >= uint32_t(EngineBinding::DirectionalShadow))
            {
                shadows = data.Shadows ? data.Shadows : cache.GetShadowFallback();
                add(shadows->Directional);
                add(shadows->Spots);
                add(shadows->Cookies);
                for (const auto& point : shadows->Points)
                    add(point);
                add(shadows->Compare);
                add(shadows->Raw);
                add(shadows->CookieSampler);
            }
            if (last != shader.EngineResources.rend() && last->Binding >= uint32_t(EngineBinding::LtcMatrix))
            {
                area = data.AreaLighting ? data.AreaLighting : cache.GetAreaLightFallback();
                add(area->Matrix);
                add(area->Amplitude);
                add(area->Sampler);
                for (const auto& image : area->Sources)
                    add(image);
            }
            if (auto group = data.UniformStorage->FindGroup({key.data(), keyBytes}))
                return group;
        }
        BindGroupDesc engine;
        engine.Layout = layout;
        engine.Entries.reserve(shader.EngineResources.size());
        for (const auto& binding : shader.EngineResources)
        {
            BindGroupEntry entry;
            entry.Slot = binding.Binding;
            if (binding.Binding == uint32_t(EngineBinding::Frame))
            {
                entry.BufferResource = data.Frame;
                entry.Offset         = data.UniformStorage ? 0 : data.FrameOffset;
                entry.Bytes          = sizeof(EngineFrameUniforms);
            }
            else if (binding.Binding == uint32_t(EngineBinding::Object))
            {
                entry.BufferResource = data.Object;
                entry.Offset         = data.UniformStorage ? 0 : data.ObjectOffset;
                entry.Bytes          = sizeof(EngineObjectUniforms);
            }
            else if (binding.Binding == uint32_t(EngineBinding::MaterialParameters))
                entry.BufferResource = parameters;
            else if (binding.Binding == uint32_t(EngineBinding::IrradianceVolumes))
                entry.BufferResource = data.VolumeList ? data.VolumeList : cache.GetEmptyClusterLights();
            else if (binding.Binding == uint32_t(EngineBinding::ShadowSlices))
                entry.BufferResource = data.ShadowSlices ? data.ShadowSlices : cache.GetEmptyClusterLights();
            else if (binding.Binding == uint32_t(EngineBinding::ShadowMask))
            {
                entry.TextureResource = data.ShadowMask ? data.ShadowMask : cache.GetWhiteAO();
                entry.As2DArray = !data.ShadowMask;
                entry.SamplerResource = data.EnvironmentSampler;
            }
            else if (binding.Binding >= uint32_t(EngineBinding::VolumeTextures) && binding.Binding < EngineBindingCount)
            {
                entry.TextureResource = data.VolumeTextures[binding.Binding - uint32_t(EngineBinding::VolumeTextures)];
                if (!entry.TextureResource && !device->GetBindlessTextureLimit())
                    entry.TextureResource = data.VolumeTextures[0] ? data.VolumeTextures[0] : cache.GetEmptyVolume();
                if (entry.TextureResource)
                    entry.SamplerResource = data.EnvironmentSampler;
            }
            else if (binding.Binding == uint32_t(EngineBinding::ReflectionProbes))
                entry.BufferResource = data.ProbeList ? data.ProbeList : cache.GetEmptyClusterLights();
            else if (binding.Binding == uint32_t(EngineBinding::ProbeAtlas))
            {
                entry.TextureResource = data.ProbeAtlas ? data.ProbeAtlas : data.Environment[1];
                entry.AsCubeArray = !data.ProbeAtlas && device->SupportsCubeArrays();
                entry.SamplerResource = data.EnvironmentSampler;
            }
            else if (binding.Binding == uint32_t(EngineBinding::ClusterLights))
                entry.BufferResource = data.ClusterLights ? data.ClusterLights : cache.GetEmptyClusterLights();
            else if (binding.Binding == uint32_t(EngineBinding::ScreenSpaceReflections))
            {
                entry.TextureResource = data.Reflections ? data.Reflections : cache.GetWhiteAO();
                entry.SamplerResource = data.EnvironmentSampler;
            }
            else if (binding.Binding == uint32_t(EngineBinding::ContactDepth))
            {
                entry.TextureResource = data.ContactDepth ? data.ContactDepth : cache.GetWhiteAO();
                entry.SamplerResource = data.EnvironmentSampler;
            }
            else if (binding.Binding == uint32_t(EngineBinding::AmbientOcclusion))
            {
                entry.TextureResource = data.AmbientOcclusion ? data.AmbientOcclusion : cache.GetWhiteAO();
                entry.SamplerResource = data.EnvironmentSampler;
            }
            else if (binding.Binding >= uint32_t(EngineBinding::LtcMatrix))
            {
                if (!area)
                    area = data.AreaLighting ? data.AreaLighting : cache.GetAreaLightFallback();
                entry.TextureResource = binding.Binding == 18 ? area->Matrix :
                                        binding.Binding == 19 ? area->Amplitude :
                                                                area->Sources.at(binding.Binding - 20);
                entry.SamplerResource = area->Sampler;
            }
            else if (binding.Binding >= uint32_t(EngineBinding::DirectionalShadow))
            {
                if (!shadows)
                    shadows = data.Shadows ? data.Shadows : cache.GetShadowFallback();
                entry.TextureResource = binding.Binding == 16 ? shadows->Cookies :
                                        binding.Binding >= 15 ? shadows->Spots :
                                        binding.Binding <= 6  ? shadows->Directional :
                                                                shadows->Points.at(binding.Binding - 7);
                entry.SamplerResource = binding.Binding == 16                         ? shadows->CookieSampler :
                                        binding.Binding == 6 || binding.Binding == 17 ? shadows->Raw :
                                                                                        shadows->Compare;
            }
            else
            {
                entry.TextureResource = data.Environment.at(binding.Binding - 2);
                entry.SamplerResource = data.EnvironmentSampler;
            }
            engine.Entries.push_back(std::move(entry));
        }
        if (data.Scatter)
        {
            BindGroupEntry entry {ThicknessSlot};
            entry.TextureResource = data.Thickness ? data.Thickness : cache.GetWhiteAO();
            entry.As2DArray = !data.Thickness;
            entry.SamplerResource = data.EnvironmentSampler;
            engine.Entries.push_back(std::move(entry));
        }
        auto group = device->CreateBindGroup(engine);
        if (data.UniformStorage)
            data.UniformStorage->CacheGroup(std::string(key.data(), keyBytes), group);
        return group;
    }
    RenderHardware::Handle<RenderHardware::BindGroup>
    CreateMaterialEngineGroup(RenderAssetCache& cache, const GpuShader& shader, const MaterialPassData& data)
    {
        return MaterialEngineGroup(cache, shader, data, shader.EngineLayout);
    }

    bool RecordSpriteCoverage(RenderAssetCache&            cache,
                              RenderHardware::CommandList& commands,
                              const GpuShader&             shader,
                              const GpuMaterialBindings&   bindings,
                              const GpuMesh&               mesh,
                              MaterialPassData&            data)
    {
        data.DepthPrepass         = true;
        data.Render               = bindings.Render;
        const GpuShaderPass* pass = nullptr;
        if (IsStandardShader(bindings.Shader))
            data.DepthProgram = shader.PrepareStandardDepthNormals(bool(data.Palette), false);
        else
            for (const auto& candidate : shader.Passes)
                if (candidate.Tag == "DepthNormals")
                {
                    pass = &candidate;
                    break;
                }
        if (!pass && !data.DepthProgram)
            return false;
        return RecordMaterialDraw(cache, commands, shader, bindings, mesh, data, pass);
    }

    void ConfigureHalfResolutionParticle(MaterialPassData& data)
    {
        data.Samples       = 1;
        data.WriteCoverage = true;
        data.ColorFormats  = {RenderHardware::Format::RGBA16Float};
    }

    void ConfigureMaterialPipeline(RenderHardware::PipelineDesc& desc, const MaterialPassData& data,
                                   const ShaderPassState* extraPass)
    {
        using namespace RenderHardware;
        const bool transparent = IsTransparentMaterial(data.Render.AlphaMode);
        desc.ColorFormats                 = data.ColorFormats;
        desc.HasDepthStencil              = true;
        desc.DepthStencilFormat           = Format::Depth24Stencil8;
        desc.DepthStencil.DepthTest       = true;
        desc.DepthStencil.DepthWrite      = !transparent;
        desc.DepthStencil.StencilTest     = data.WriteStencil;
        desc.DepthStencil.Front.Reference = desc.DepthStencil.Back.Reference = 1;
        desc.DepthStencil.Front.Pass = desc.DepthStencil.Back.Pass = StencilOp::Replace;
        // DeviceProjection already converts clip Y using the coordinate query.
        // The converted projection preserves the mesh's visual CCW facing.
        desc.Rasterizer.Front   = FrontFace::CounterClockwise;
        desc.Rasterizer.Cull    = data.Render.DoubleSided ? CullMode::None : CullMode::Back;
        desc.Rasterizer.Polygon = data.Wireframe ? PolygonMode::Line : PolygonMode::Fill;
        BlendState blend;
        blend.Enabled          = transparent;
        blend.WriteMask        = 7;
        blend.SourceColor      = BlendFactor::SourceAlpha;
        blend.DestinationColor = BlendFactor::OneMinusSourceAlpha;
        blend.SourceAlpha      = BlendFactor::Zero;
        blend.DestinationAlpha = BlendFactor::One;
        if (data.Render.AlphaMode == MaterialAlphaMode::Additive)
            blend.DestinationColor = BlendFactor::One;
        if (data.Render.AlphaMode == MaterialAlphaMode::Premultiplied)
            blend.SourceColor = BlendFactor::One;
        if (data.WriteCoverage)
        {
            blend.WriteMask = 15;
            if (data.Render.AlphaMode != MaterialAlphaMode::Additive)
            {
                blend.SourceAlpha      = BlendFactor::One;
                blend.DestinationAlpha = BlendFactor::OneMinusSourceAlpha;
            }
        }
        if (extraPass)
        {
            const auto& state              = *extraPass;
            desc.Rasterizer.Cull           = static_cast<CullMode>(state.Cull);
            desc.Rasterizer.Polygon        = PolygonMode::Fill;
            desc.DepthStencil.DepthTest    = state.DepthTest;
            desc.DepthStencil.DepthCompare = static_cast<CompareOp>(state.DepthCompare);
            desc.DepthStencil.DepthWrite   = state.DepthWrite;
            desc.DepthStencil.StencilTest  = false;
            blend.Enabled                  = state.Blend;
            blend.SourceColor              = static_cast<BlendFactor>(state.SourceColor);
            blend.DestinationColor         = static_cast<BlendFactor>(state.DestinationColor);
            blend.SourceAlpha              = static_cast<BlendFactor>(state.SourceAlpha);
            blend.DestinationAlpha         = static_cast<BlendFactor>(state.DestinationAlpha);
            blend.WriteMask                = state.ColorWriteMask;
        }
        if (data.ShadowDepth || data.CustomDepth)
        {
            desc.Rasterizer.Front       = data.DepthFront;
            desc.DepthStencilFormat     = data.CustomDepth ? Format::Depth24Stencil8 : Format::Depth32Float;
            desc.DepthStencil.DepthTest = desc.DepthStencil.DepthWrite = true;
            desc.DepthStencil.DepthCompare                             = CompareOp::LessEqual;
            desc.DepthStencil.StencilTest                              = data.CustomDepth;
            desc.DepthStencil.Front.Reference = desc.DepthStencil.Back.Reference = data.CustomStencil;
            desc.DepthStencil.Front.Pass = desc.DepthStencil.Back.Pass = StencilOp::Replace;
            desc.Rasterizer.DepthBiasConstant                          = data.ConstantBias;
            desc.Rasterizer.DepthBiasSlope                             = data.SlopeBias;
            desc.Rasterizer.Cull = data.Render.DoubleSided ? CullMode::None :
                                   extraPass               ? static_cast<CullMode>(extraPass->Cull) :
                                                             CullMode::Back;
        }
        if (data.DepthPrepass)
        {
            desc.DepthStencil.DepthTest = desc.DepthStencil.DepthWrite = true;
            desc.DepthStencil.DepthCompare                             = CompareOp::LessEqual;
            desc.DepthStencil.StencilTest                              = data.WriteStencil;
            desc.Rasterizer.Cull    = data.Render.DoubleSided ? CullMode::None : CullMode::Back;
            desc.Rasterizer.Polygon = data.Wireframe ? PolygonMode::Line : PolygonMode::Fill;
            blend.Enabled           = false;
            blend.WriteMask         = 15;
        }
        if (data.DepthPrepass && data.ColorFormats.size() == 1 && data.ColorFormats.front() == Format::R8Unorm)
        {
            desc.HasDepthStencil = desc.DepthStencil.DepthTest = data.SelectionDepth.has_value();
            if (data.SelectionDepth)
                desc.DepthStencilFormat = *data.SelectionDepth;
            desc.DepthStencil.DepthWrite = false;
        }
        // Picking and motion use the same fragment program as the depth prepass.
        if (data.DepthPrepass && data.ColorFormats.size() == 1 && data.ColorFormats.front() == Format::RGBA8Unorm)
            desc.DepthStencilFormat = Format::Depth32Float;
        if (data.DepthPrepass && data.ColorFormats.size() == 1 && data.ColorFormats.front() == Format::RG16Float)
        {
            desc.DepthStencil.DepthCompare = CompareOp::Equal;
            desc.DepthStencil.DepthWrite   = false;
        }
        if (data.PrepassCovered && !extraPass)
        {
            desc.DepthStencil.DepthWrite   = false;
            desc.DepthStencil.DepthCompare = CompareOp::LessEqual;
        }
        if (data.OrderedSprite && data.DepthPrepass && transparent)
            desc.DepthStencil.DepthWrite = false;
        if (data.OrderedSprite && !extraPass)
            desc.DepthStencil.DepthCompare = CompareOp::LessEqual;
        if (data.PickParticle)
            desc.DepthStencil.DepthWrite = true;
        if (data.PickImmediateSprite)
            desc.DepthStencil.DepthCompare = CompareOp::Always;
        ConfigureMaskTest(desc, data.MaskInteraction);
        desc.Blends.resize(data.ColorFormats.size(), blend);
        if (data.Scatter)
            for (size_t i = 1; i <= 3; ++i)
                desc.Blends[i].WriteMask = 15;
        if (data.DepthPrepass && data.ColorFormats.size() == 2 && !data.ReflectionSurface)
            desc.Blends[1].WriteMask = 0;
        if (data.InvalidatePrepassNormals)
        {
            auto& normal     = desc.Blends.at(desc.Blends.size() - (data.WriteTemporalMasks ? 2 : 1));
            normal           = {};
            normal.WriteMask = extraPass ? 0 : 15;
        }
        if (data.WriteTemporalMasks)
        {
            auto& mask = desc.Blends.back();
            mask       = {};
            // Opaque replacement removes hidden masks; transparent layers max-combine visible contributions.
            mask.Enabled = transparent;
            mask.ColorOp = mask.AlphaOp = BlendOp::Max;
            mask.SourceColor = mask.DestinationColor = BlendFactor::One;
            mask.WriteMask                           = 3;
        }
    }

    static RenderHardware::Handle<RenderHardware::Pipeline> PrepareMaterialPipeline(RenderAssetCache&       cache,
                                                                                    const GpuShader&        shader,
                                                                                    const GpuMesh&          mesh,
                                                                                    const MaterialPassData& data,
                                                                                    const GpuShaderPass*    extraPass,
                                                                                    bool                    skinned,
                                                                                    bool  smoothNormals,
                                                                                    bool  smoothStream,
                                                                                    bool  smoothFallback,
                                                                                    bool& pending)
    {
        using namespace RenderHardware;
        auto       device      = cache.GetDevice();
        const bool coverage    = data.Samples > 1 && (data.Render.AlphaMode == MaterialAlphaMode::Mask ||
                                                      data.Render.AlphaMode == MaterialAlphaMode::Dithered);
        const bool transparent = IsTransparentMaterial(data.Render.AlphaMode);
        // Include attachment formats as well as count: display and HDR share a shader cache.
        MaterialPipelineKey key;
        auto& flags = key.Flags;
        flags = (uint32_t(skinned) << 7) | uint32_t(transparent) | (uint32_t(data.Render.DoubleSided) << 1) |
                       (uint32_t(data.Wireframe) << 2) | (uint32_t(data.WriteStencil) << 3) |
                       ((data.Samples == 8 ? 3u :
                         data.Samples == 4 ? 2u :
                         data.Samples == 2 ? 1u :
                                             0u)
                        << 4) |
                       (uint32_t(coverage) << 6);
        flags |= uint64_t(bool(mesh.UV1)) << 8;
        flags |= uint32_t(smoothStream) << 31;
        flags |= uint32_t(data.Render.AlphaMode == MaterialAlphaMode::Additive) << 28;
        flags |= uint32_t(data.Render.AlphaMode == MaterialAlphaMode::Premultiplied) << 29;
        flags |= uint32_t(bool(data.VertexSource)) << 30;
        flags |= uint32_t(data.ParticleMesh) << 27;
        flags |= uint64_t(data.DeferFog) << 12;
        flags |= uint64_t(data.WriteCoverage) << 13;
        // Ribbons and sprites both use procedural vertices, but have different storage contracts.
        flags |= uint64_t(data.VertexSource && (data.VertexSource == shader.SpriteVolumeProgram ||
                                              data.VertexSource == shader.RibbonVolumeProgram))
               << 14;
        flags |= uint64_t(data.VertexSource &&
                        (data.VertexSource == shader.RibbonProgram || data.VertexSource == shader.RibbonVolumeProgram))
               << 32;
        flags |= uint64_t(data.DepthPrepass) << 33;
        flags |= uint64_t(data.MaskInteraction) << 56;
        flags |= uint64_t(data.OrderedSprite) << 58;
        flags |= uint64_t(data.PickParticle) << 59;
        flags |= uint64_t(data.PickImmediateSprite) << 60;
        flags |= uint64_t(data.ReflectionSurface) << 37;
        flags |= uint64_t(data.PrepassCovered && !extraPass) << 34;
        flags |= uint64_t(data.InvalidatePrepassNormals) << 35;
        flags |= uint64_t(data.WriteTemporalMasks) << 36;
        key.Response = data.Render.TemporalResponse;
        key.ColorCount = data.ColorFormats.size();
        if (!data.Scatter && key.ColorCount > 4)
            throw std::logic_error("Material pipeline key supports at most four colour attachments");
        if (key.ColorCount > key.Formats.size())
            throw std::logic_error("Too many colour attachments for the scattering pass");
        std::copy(data.ColorFormats.begin(), data.ColorFormats.end(), key.Formats.begin());
        flags |= uint64_t(data.Scatter) << 11;
        const bool fog = data.Fog && !data.ShadowDepth && !data.CustomDepth && !data.DepthPrepass;
        flags |= uint64_t(fog) << 38;
        if (data.SelectionDepth)
            flags |= (uint64_t(*data.SelectionDepth) + 1) << 39;
        key.Instanced = bool(data.Instances.Buffer);
        key.Pass = extraPass ? size_t(extraPass - shader.Passes.data()) + 1 : 0;
        std::string depthKey;
        if (data.ShadowDepth || data.CustomDepth)
        {
            const auto add = [&](const auto& value) {
                depthKey.append(reinterpret_cast<const char*>(&value), sizeof(value));
            };
            auto program = data.VertexSource ? data.VertexSource :
                           data.DepthProgram ? data.DepthProgram :
                           extraPass         ? extraPass->Program :
                                               shader.Program;
            if (skinned && !data.DepthProgram)
                program = smoothFallback ? (extraPass ? extraPass->SkinnedNormalFallbackProgram :
                                                        shader.SkinnedNormalFallbackProgram) :
                                           (extraPass ? extraPass->SkinnedProgram : shader.SkinnedProgram);
            add(key.Flags);
            add(key.Response);
            add(key.ColorCount);
            for (auto format : data.ColorFormats)
                add(format);
            add(key.Instanced);
            add(program.get());
            add(data.VertexLayout.get());
            add(data.CustomDepth);
            add(data.CustomStencil);
            add(data.DepthFront);
            add(data.ConstantBias);
            add(data.SlopeBias);
            add(data.DeformedPositionStride);
            add(mesh.VertexBindings.size());
            for (const auto& binding : mesh.VertexBindings)
            {
                add(binding.Slot);
                add(binding.Stride);
                add(binding.PerInstance);
            }
            for (const auto& attribute : mesh.Attributes)
            {
                add(attribute.Location);
                add(attribute.BufferSlot);
                add(attribute.Offset);
                add(attribute.Type);
            }
        }
        auto& depthCache = extraPass ? extraPass->DepthPipelines : shader.DepthPipelines;
        auto& pipeline   = (data.ShadowDepth || data.CustomDepth) ? depthCache[depthKey] :
                           data.BindlessGroup                     ? shader.BindlessPipelines[key] :
                           extraPass                              ? extraPass->Pipelines[key] :
                                                                    shader.Pipelines[key];
        if (!pipeline)
        {
            const bool asyncVariant = !data.ShadowDepth && !data.CustomDepth && !data.DepthPrepass;
            // Loading can retry an incomplete picture. Once play starts, a required draw
            // must obtain its pipeline now unless it has an exact per-object fallback.
            const bool fallback = CheckingPackagedPipelines() && data.InstanceData && !data.InstanceData->empty() &&
                                  !data.IndirectCount && !data.BindlessGroup;
            const bool immediate = CheckingPackagedPipelines() && !cache.ForceStandardUber && !fallback;
            const size_t passIndex = data.BindlessGroup ? 1 : extraPass ? key.Pass + 1 : 0;
            const auto pendingKey = std::make_pair(passIndex, key);
            if (asyncVariant && immediate)
                shader.PendingPipelines.erase(pendingKey);
            else if (asyncVariant)
                if (auto job = shader.PendingPipelines.find(pendingKey); job != shader.PendingPipelines.end())
                {
                    if (cache.AsyncMaterialPipelines() &&
                        job->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                    {
                        pending = !fallback;
                        return {};
                    }
                    auto result = std::move(job->second);
                    shader.PendingPipelines.erase(job);
                    pipeline = result.get();
                    return pipeline;
                }
            PipelineDesc desc;
            desc.Samples         = data.Samples;
            desc.AlphaToCoverage = coverage;
            desc.Program         = data.VertexSource ? data.VertexSource :
                                   data.DepthProgram ? data.DepthProgram :
                                   extraPass         ? extraPass->Program :
                                                       shader.Program;
            if (skinned && !data.DepthProgram)
                desc.Program = smoothFallback ? (extraPass ? extraPass->SkinnedNormalFallbackProgram :
                                                             shader.SkinnedNormalFallbackProgram) :
                                                (extraPass ? extraPass->SkinnedProgram : shader.SkinnedProgram);
            if (!desc.Program || (data.Scatter && !desc.Program->GetProgramCode()))
                return {};
            if (data.Scatter)
                desc.Program = device->CreateShader(MakeScatteringShader(*desc.Program->GetProgramCode(),
                                                                    bool(data.Instances.Buffer), bool(data.BindlessGroup)));
            if (data.BindlessGroup && !data.Scatter && !data.ShadowDepth)
                desc.Program = shader.PrepareBindlessStandard(data.DepthPrepass, data.ReflectionSurface);
            const auto variants = SurfaceVariants({uint32_t(data.ColorFormats.size() - 1),
                                                   data.WriteTemporalMasks,
                                                   data.InvalidatePrepassNormals,
                                                   fog,
                                                   data.DeferFog,
                                                   data.Scatter,
                                                   shader.OutputSpace,
                                                   extraPass ? &extraPass->State : nullptr},
                                                  data.Render);
            if (!desc.Program || (!variants.empty() && !desc.Program->GetProgramCode()))
                return {};
            if (!variants.empty())
            {
                auto programKey = key;
                programKey.Flags |= uint64_t(bool(data.BindlessGroup)) << 39;
                if (!data.Scatter && !data.BindlessGroup)
                    programKey.Instanced = false;
                auto& program = shader.SurfacePrograms[programKey];
                if (!program)
                {
                    ShaderData product;
                    product.DebugName = desc.Program->DebugName + "/Surface";
                    product.Code      = ApplySurfaceVariants(*desc.Program->GetProgramCode(), variants);
                    program           = device->CreateShader(product);
                }
                desc.Program = program;
            }
            if (data.Instances.Buffer && !data.BindlessGroup && !data.Scatter)
            {
                const auto& instanced = cache.GetInstancedProgram(desc.Program);
                if (!instanced)
                    return {};
                desc.Program = instanced;
            }
            desc.DebugName =
                data.DebugName.empty() ? desc.Program->DebugName : data.DebugName + "/" + desc.Program->DebugName;
            if (GetShaderLibrary())
                desc.DebugName += fmt::format("/{} alpha={} temporal={} fog={} covered={} scatter={} bindless={}",
                                              data.ShadowDepth ? "shadow" : data.CustomDepth ? "custom depth" :
                                              data.DepthPrepass ? "prepass" : extraPass ? extraPass->Name : "forward",
                                              unsigned(data.Render.AlphaMode), data.WriteTemporalMasks, fog,
                                              data.PrepassCovered, data.Scatter, bool(data.BindlessGroup));
            desc.GroupLayouts = {shader.EngineLayout, shader.MaterialLayout};
            if (data.Scatter)
            {
                auto layout = shader.EngineLayout->GetDesc();
                layout.Entries.push_back({ThicknessSlot, BindingType::CombinedTextureSampler});
                desc.GroupLayouts[0] = device->CreateBindGroupLayout(layout);
            }
            if (data.BindlessGroup)
                desc.GroupLayouts[1] = cache.GetBindlessMaterialLayout();
            if (skinned)
                desc.GroupLayouts.push_back(shader.SkinLayout);
            if (data.VertexLayout)
                desc.GroupLayouts.push_back(data.VertexLayout);
            if (fog)
            {
                desc.GroupLayouts.push_back(data.Fog->SampleLayout);
            }
            desc.VertexBindings = mesh.VertexBindings;
            desc.Attributes     = mesh.Attributes;
            if (data.Instances.Buffer)
                AddInstanceMatrixInput(desc);
            if (!skinned && mesh.Skin)
            {
                desc.VertexBindings.resize(1);
                desc.Attributes.erase(std::remove_if(desc.Attributes.begin(),
                                                     desc.Attributes.end(),
                                                     [](const auto& a) { return a.BufferSlot == 1; }),
                                      desc.Attributes.end());
            }
            if (data.DeformedPositions)
            {
                desc.VertexBindings.push_back({1, data.DeformedPositionStride, false});
                for (auto& attribute : desc.Attributes)
                    if (attribute.Location == 0 || (extraPass && (attribute.Location == 1 || attribute.Location == 4)))
                    {
                        attribute.BufferSlot = 1;
                        attribute.Offset     = attribute.Location == 0 ? 0 : attribute.Location == 1 ? 12 : 24;
                    }
                if (extraPass)
                    desc.Attributes.push_back({5, 0, 0, VertexFormat::Float3}); // Authored rest position.
            }
            if (smoothNormals)
            {
                if (data.DeformedPositions && extraPass)
                    desc.Attributes.push_back({7, 1, 40, VertexFormat::Float3});
                else if (smoothStream)
                {
                    desc.VertexBindings.push_back({2, 12, false});
                    desc.Attributes.push_back({7, 2, 0, VertexFormat::Float3});
                }
                else
                    // Alias the existing normal: no allocation, upload, or retained CPU copy.
                    desc.Attributes.push_back({7, 0, 12, VertexFormat::Float3});
            }
            if (data.VertexSource && !data.ParticleMesh)
            {
                desc.VertexBindings.clear();
                desc.Attributes.clear();
            }
            ConfigureMaterialPipeline(desc, data, extraPass ? &extraPass->State : nullptr);
            if (cache.AsyncMaterialPipelines() && asyncVariant && !immediate)
            {
                auto ticket = device->CompilePipeline(desc);
                if (CheckingPackagedPipelines() && ticket.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
                    pipeline = ticket.get();
                else
                {
                    shader.PendingPipelines.emplace(pendingKey, std::move(ticket));
                    // Classic instanced batches can use their exact per-object draws while
                    // the instanced variant is compiling. Indirect draws have no CPU matrices.
                    pending = !fallback;
                }
            }
            else if (data.ShadowDepth || data.CustomDepth)
            {
                auto  resources = data.Shadows ? data.Shadows : cache.GetShadowFallback();
                auto& cached    = resources->DepthPipelines[Detail::PipelineKey(desc)];
                if (!cached)
                    cached = device->CreatePipeline(desc);
                pipeline = cached;
            }
            else
                pipeline = device->CreatePipeline(desc);
        }
        return pipeline;
    }
    static bool RecordMaterialDrawImpl(RenderAssetCache&            cache,
                                       RenderHardware::CommandList* commands,
                                       const GpuShader&             shader,
                                       const GpuMaterialBindings*   bindings,
                                       const GpuMesh&               mesh,
                                       const MaterialPassData&      data,
                                       const GpuShaderPass*         extraPass,
                                       bool*                        recorded,
                                       uint32_t*                    drawCalls)
    try
    {
        const ShaderDrawScope scope(data.DebugName.empty() && shader.Program ? shader.Program->DebugName : data.DebugName);
        if (recorded)
            *recorded = false;
        if (drawCalls)
            *drawCalls = 0;
        if (shader.Domain != ShaderDomain::Surface)
        {
            if (bindings)
                cache.WarnMaterialDomain(bindings->Shader, false);
            return true;
        }
        using namespace RenderHardware;
        auto       device        = cache.GetDevice();
        const bool skinned       = bool(mesh.Skin && data.Palette);
        const bool smoothNormals = extraPass ? extraPass->UsesSmoothNormals : shader.UsesSmoothNormals;
        const bool smoothStream =
            smoothNormals && (data.Geometry ? bool(data.Geometry->SmoothNormals) : mesh.HasSmoothNormals());
        const bool smoothFallback = smoothNormals && !smoothStream;
        if (skinned && !shader.PrepareSkinning(smoothFallback))
            return false;
        auto pipeline = data.PreparedPipeline ? *data.PreparedPipeline : Handle<Pipeline>();
        if (!pipeline)
        {
            bool pending = false;
            pipeline     = PrepareMaterialPipeline(
                cache, shader, mesh, data, extraPass, skinned, smoothNormals, smoothStream, smoothFallback, pending);
            if (pending)
            {
                if (commands)
                    ++cache.DeferredMaterialDraws;
                return false;
            }
            if (data.PreparedPipeline)
                *data.PreparedPipeline = pipeline;
        }
        if (!pipeline)
        {
            if (data.IndirectCount)
                throw std::logic_error("GPU culling requires an instanced material program");
            if (!data.InstanceData)
                return false;
            // Some authored programs observe object state in the fragment
            // stage or the original instance index. Preserve their draw semantics.
            MaterialPassData single = data;
            single.Instances        = {};
            single.InstanceData     = nullptr;
            single.PreparedPipeline = nullptr;
            bool     complete       = true;
            uint32_t count          = 0;
            for (const auto& matrices : *data.InstanceData)
            {
                const EngineObjectUniforms object {matrices.Transform, matrices.NormalMatrix, data.InstanceRender};
                const auto                 upload = data.UniformStorage->Allocate(*device, sizeof(object));
                upload.Buffer->Write(upload.Offset, &object, sizeof(object));
                single.Object       = upload.Buffer;
                single.ObjectOffset = upload.Offset;
                uint32_t one        = 0;
                complete &=
                    RecordMaterialDrawImpl(cache, commands, shader, bindings, mesh, single, extraPass, nullptr, &one);
                count += one;
            }
            if (drawCalls)
                *drawCalls = count;
            if (recorded)
                *recorded = count != 0;
            return complete;
        }
        if (!commands)
            return true;
        const auto& layout = data.Scatter ? pipeline->GetDesc().GroupLayouts.front() : shader.EngineLayout;
        auto        engine = MaterialEngineGroup(cache, shader, data, layout);
        bool        complete = true;
        auto        material = data.BindlessGroup ? data.BindlessGroup : data.MaterialGroup;
        if (!material && bindings)
        {
            const auto* instance = cache.GetInstanceMaterialBindings(*bindings, data.Parameters);
            material             = cache.GetMaterialGroup(
                shader, *instance, &complete, data.MaterialMipBias, nullptr, data.ReuseMaterialPreparation);
        }
        if (!material)
            return false;
        if (!data.Geometry && (!data.VertexSource || data.ParticleMesh) && !mesh.EnsureBuffers())
            return false;
        if (data.StandardMask < 31 && !cache.ForceStandardUber)
        {
            // Clone the complete, already transformed pipeline state (including fog, skinning
            // and attachment rewrites). The owning shader retains the original pipeline.
            const auto bit = 1u << data.StandardMask;
            cache.StandardVariants.Requested |= bit;
            auto& variant = shader.StandardVariants[{pipeline, data.StandardMask}];
            if (!variant.Ready)
            {
                if (!variant.Pending.valid())
                {
                    auto desc = pipeline->GetDesc();
                    desc.FragmentConstant = data.StandardMask;
                    desc.DebugName += "/Features/" + std::to_string(data.StandardMask);
                    variant.Pending = RenderHardware::CompileMaterialSpecialization(*device, desc);
                }
                else if (variant.Pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
                {
                    try
                    {
                        variant.Ready = variant.Pending.get();
                    }
                    catch (const std::exception& error)
                    {
                        // This optimization is optional. Keep the exact general shader and
                        // remember the failure so a bad variant isn't retried on every draw.
                        variant.Ready = pipeline;
                        if (Log::GetCoreLogger())
                            CORE_WARN("Cannot specialize {} for features {}: {}",
                                      pipeline->GetDesc().DebugName,
                                      data.StandardMask,
                                      error.what());
                    }
                    variant.Pending = {};
                }
            }
            if (variant.Ready && variant.Ready != pipeline)
            {
                pipeline = variant.Ready;
                cache.StandardVariants.Specialized |= bit;
            }
            else
                cache.StandardVariants.Fallback |= bit;
        }
        commands->BindPipeline(pipeline);
        if (data.UniformStorage)
        {
            commands->Retain(data.UniformStorage);
            // BindGroup copies the offsets. Reuse capacity across draws on this recording thread.
            thread_local std::vector<uint32_t> offsets;
            MaterialOffsets(shader.EngineLayout->GetDesc(), data.FrameOffset, data.ObjectOffset, offsets);
            commands->BindGroup(engine, offsets.data(), offsets.size());
        }
        else
            commands->BindGroup(engine);
        commands->BindGroup(material);
        if (data.Fog && !data.ShadowDepth && !data.CustomDepth && !data.DepthPrepass)
            commands->BindGroup(data.Fog->SampleGroup);
        if (data.VertexSource)
        {
            commands->BindGroup(data.VertexGroup);
            if (data.ParticleMesh)
            {
                commands->BindVertexBuffers({{0, mesh.BindVertices ? mesh.BindVertices : mesh.Vertices, 0}});
                if (smoothStream)
                    commands->BindVertexBuffers(
                        {{2, mesh.BindSmoothNormals ? mesh.BindSmoothNormals : mesh.SmoothNormals, 0}});
                commands->BindIndexBuffer(mesh.Indices, IndexType::Uint32);
                commands->DrawIndexedIndirect(data.IndirectArguments, data.IndirectOffset);
            }
            else
                commands->DrawIndirect(data.IndirectArguments);
            if (recorded)
                *recorded = true;
            if (drawCalls)
                *drawCalls = 1;
            return complete;
        }
        if (data.Geometry)
        {
            commands->Retain(data.Geometry);
            commands->BindVertexBuffers({{0, data.Geometry->Vertices, 0}});
        }
        else if (skinned)
        {
            if (data.UniformStorage)
            {
                auto palette = data.Palette ? data.Palette : mesh.BindPalette;
                auto morph   = mesh.MorphDeltas ? mesh.MorphDeltas : palette;
                // The submitted commands keep animated palettes alive through retirement.
                // Release the cached descriptor at view end so the upload pool can recycle it after that fence.
                commands->BindGroup(data.UniformStorage->Group(
                    *device,
                    {shader.SkinLayout,
                     {{0, palette, 0, palette->GetDesc().Bytes}, {1, morph, 0, morph->GetDesc().Bytes}}},
                    palette != mesh.BindPalette));
            }
            else
                BindSkinning(*device,
                             *commands,
                             shader.SkinLayout,
                             data.Palette ? data.Palette : mesh.BindPalette,
                             mesh.MorphDeltas);
            commands->BindVertexBuffers({{0, mesh.Vertices, 0}, {1, mesh.Skin, 0}});
        }
        else
        {
            commands->BindVertexBuffers(
                {{0, data.DeformedPositions || !mesh.BindVertices ? mesh.Vertices : mesh.BindVertices, 0}});
            if (data.DeformedPositions)
                commands->BindVertexBuffers({{1, data.DeformedPositions, 0}});
        }
        if (mesh.UV1 && !data.DeformedPositions)
            commands->BindVertexBuffers({{1, mesh.UV1, 0}});
        if (smoothStream && !(data.DeformedPositions && extraPass))
            commands->BindVertexBuffers({{2,
                                          data.Geometry                      ? data.Geometry->SmoothNormals :
                                          !skinned && mesh.BindSmoothNormals ? mesh.BindSmoothNormals :
                                                                               mesh.SmoothNormals,
                                          0}});
        if (data.Instances.Buffer)
            commands->BindVertexBuffers({{3, data.Instances.Buffer, data.Instances.Offset}});
        commands->BindIndexBuffer(data.ClusterIndices ? data.ClusterIndices : data.Geometry ? data.Geometry->Indices : mesh.Indices, IndexType::Uint32);
        if (data.ClusterIndices && !data.IndirectCount)
            commands->DrawIndexedIndirect(data.IndirectArguments, data.IndirectOffset);
        else if (data.IndirectCount)
            commands->DrawIndexedIndirectCount(data.IndirectArguments,
                                               data.IndirectOffset,
                                               data.IndirectArguments,
                                               *data.IndirectCount,
                                               data.IndirectCommands,
                                               data.IndirectStride);
        else
        {
            const uint32_t instances = data.Instances.Buffer ? uint32_t(data.InstanceData->size()) : data.FigureCount;
            const auto&    section   = mesh.IndexRange(data.Section, data.Lod);
            commands->DrawIndexed(section.IndexCount, instances, section.FirstIndex);
        }
        if (recorded)
            *recorded = true;
        if (drawCalls)
            *drawCalls = 1;
        return complete;
    }

    catch (const MissingShader&)
    {
        return false;
    }

    bool PrepareMaterialDrawPipeline(RenderAssetCache&       cache,
                                         const GpuShader&        shader,
                                         const GpuMesh&          mesh,
                                         const MaterialPassData& data)
    {
        return RecordMaterialDrawImpl(cache, nullptr, shader, nullptr, mesh, data, nullptr, nullptr, nullptr);
    }

    const GpuMaterialBindings* PrepareSurfaceBindings(RenderAssetCache&          cache,
                                                      const GpuShader&           shader,
                                                      const GpuMaterialBindings& base,
                                                      MaterialPassData&          pass,
                                                      bool*                      complete)
    {
        auto instance      = cache.GetInstanceMaterialBindings(base, pass.Parameters);
        pass.MaterialGroup = cache.GetMaterialGroup(
            shader, *instance, complete, pass.MaterialMipBias, nullptr, pass.ReuseMaterialPreparation);
        return instance;
    }

    bool RecordMaterialDraw(RenderAssetCache&            cache,
                            RenderHardware::CommandList& commands,
                            const GpuShader&             shader,
                            const GpuMaterialBindings&   bindings,
                            const GpuMesh&               mesh,
                            const MaterialPassData&      data,
                            const GpuShaderPass*         extraPass,
                            bool*                        recorded,
                            uint32_t*                    drawCalls)
    {
        return RecordMaterialDrawImpl(cache, &commands, shader, &bindings, mesh, data, extraPass, recorded, drawCalls);
    }

    bool RecordBoundMaterialDraw(RenderAssetCache&            cache,
                                 RenderHardware::CommandList& commands,
                                 const GpuShader&             shader,
                                 const GpuMesh&               mesh,
                                 const MaterialPassData&      data)
    {
        return RecordMaterialDrawImpl(cache, &commands, shader, nullptr, mesh, data, nullptr, nullptr, nullptr);
    }
} // namespace Kans
