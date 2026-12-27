#include "kspch.h"
#include "Kans3D/Renderer/Shading/GpuShader.h"
#include "Kans3D/RHI/Backend.h"
#include "Kans3D/Renderer/Lighting/Fog.h"
#include "Kans3D/Renderer/Particles/ParticleSprite.h"
#include "Kans3D/Renderer/Resource/GpuBuildError.h"
#include "Kans3D/Renderer/Shading/DepthNormals.h"
#include "Kans3D/Renderer/Shading/Skinning.h"
namespace Kans
{
    GpuUniformBuffer::GpuUniformBuffer(size_t bytes, const void* data, std::shared_ptr<RenderHardware::Device> device)
    {
        m_Device = device ? std::move(device) : RenderHardware::GetSharedDevice();
        m_Buffer =
            m_Device->CreateBuffer({bytes, RenderHardware::BufferUsage::Uniform, RenderHardware::MemoryUsage::Upload});
        if (data)
            m_Buffer->Write(0, data, bytes);
    }
    GpuUniformBuffer::~GpuUniformBuffer()                                      = default;
    GpuUniformBuffer::GpuUniformBuffer(GpuUniformBuffer&&) noexcept            = default;
    GpuUniformBuffer& GpuUniformBuffer::operator=(GpuUniformBuffer&&) noexcept = default;
    void              GpuUniformBuffer::Update(const void* data, size_t bytes)
    {
        m_Buffer->Write(0, data, bytes);
        ++m_Revision;
    }
    namespace
    {
        bool ReadsSmoothNormals(const std::vector<ShaderStageReflection>& reflection)
        {
            for (const auto& stage : reflection)
                if (stage.Stage == ShaderProductStage::Vertex)
                    for (const auto& input : stage.Inputs)
                        if (input.Location == 7)
                            return true;
            return false;
        }
        AssetError Failure(std::string text) { return {AssetErrorCode::InvalidData, "Material Shader: " + text}; }
    } // namespace
    std::variant<GpuShader, AssetError> GpuShader::Create(const ShaderData&                       data,
                                                          std::shared_ptr<RenderHardware::Device> device)
    {
        KANS_PROFILE_SCOPE("Create GPU shader");
        if (!device)
        {
            try
            {
                device = RenderHardware::GetSharedDevice();
            }
            catch (const std::exception&)
            {
                return AssetError {AssetErrorCode::InvalidArgument, "Shader upload requires a current context"};
            }
        }
        return Finish(Compile(data, *device), device);
    }

    std::variant<GpuShader, AssetError> GpuShader::Compile(const ShaderData& data, RenderHardware::Device& device)
    {
        if ((data.Domain == ShaderDomain::UI &&
             (uint32_t(data.PostStage) || data.HasSurface || data.OutputSpace != ShaderOutputSpace::Display ||
              !data.RenderTextureCode.Modules.empty())) ||
            uint32_t(data.Domain) > 2 || uint32_t(data.PostStage) > 1 ||
            (data.Domain != ShaderDomain::Surface && !data.Passes.empty()))
            return Failure("invalid domain/stage or post-process passes");
        auto inspected = InspectShaderProgram(data.Code);
        if (auto* error = std::get_if<AssetError>(&inspected))
            return *error;
        const auto& reflection = std::get<std::vector<ShaderStageReflection>>(inspected);
        auto        contract   = ValidateMaterialShaderInterface(reflection, data.Domain);
        if (auto* error = std::get_if<AssetError>(&contract))
            return *error;
        auto validPasses = ValidateMaterialShaderPasses(data.Code, data.Passes);
        if (auto* error = std::get_if<AssetError>(&validPasses))
            return *error;
        const auto resources = MaterialShaderResources(reflection);
        for (const auto& [name, role] : data.TextureFallbacks)
            if (std::none_of(resources.begin(), resources.end(), [&](const auto& resource) {
                    return resource.Kind == ShaderBindingKind::CombinedImageSampler && resource.Name == name;
                }))
                return Failure("texture fallback '" + name + "' does not name a material sampler");
        GpuShader shader;
        shader.UsesSmoothNormals = ReadsSmoothNormals(reflection);
        shader.OutputSpace       = data.OutputSpace;
        shader.Domain            = data.Domain;
        shader.PostStage         = data.PostStage;
        auto source              = data;
        source.Reflection        = reflection;
        MakeSurfacePositionInvariant(source);
        shader.m_Source          = std::make_shared<const ShaderData>(std::move(source));
        try
        {
            shader.Program = device.CreateShader(*shader.m_Source);
            for (const auto& pass : shader.m_Source->Passes)
            {
                ShaderData passData;
                passData.Code = pass.Code;
                passData.DebugName    = shader.Program->DebugName + "/Pass/" + pass.Name;
                passData.DebugSources = pass.DebugSources;
                shader.Passes.push_back({pass.Name, pass.Tag, pass.State, device.CreateShader(passData), {}});
                auto passReflection = InspectShaderProgram(pass.Code);
                if (auto* error = std::get_if<AssetError>(&passReflection))
                    return *error;
                shader.Passes.back().UsesSmoothNormals =
                    ReadsSmoothNormals(std::get<std::vector<ShaderStageReflection>>(passReflection));
            }
        }
        catch (const std::exception& e)
        {
            return GpuBuildError(e);
        }
        return shader;
    }

    std::variant<GpuShader, AssetError> GpuShader::Finish(std::variant<GpuShader, AssetError>     compiled,
                                                          std::shared_ptr<RenderHardware::Device> device)
    {
        if (auto* error = std::get_if<AssetError>(&compiled))
            return *error;
        auto& shader                                   = std::get<GpuShader>(compiled);
        shader.m_Device                                = std::move(device);
        const auto&                         data       = *shader.m_Source;
        const auto&                         reflection = data.Reflection;
        const auto                          resources  = MaterialShaderResources(reflection);
        RenderHardware::BindGroupLayoutDesc engine, material;
        engine.Group   = 0;
        material.Group = 1;
        std::map<uint32_t, ShaderResourceBinding> engineBindings;
        for (const auto& stage : reflection)
            for (const auto& binding : stage.Bindings)
                if (binding.Set == 0)
                    engineBindings.emplace(binding.Binding, binding);
        for (const auto& [slot, binding] : engineBindings)
        {
            shader.EngineResources.push_back(binding);
            engine.Entries.push_back({slot,
                                      binding.Kind == ShaderBindingKind::UniformBuffer ?
                                          RenderHardware::BindingType::UniformBuffer :
                                      binding.Kind == ShaderBindingKind::ReadOnlyStorageBuffer ?
                                          RenderHardware::BindingType::ReadOnlyStorageBuffer :
                                          RenderHardware::BindingType::CombinedTextureSampler,
                                      0, slot >= uint32_t(EngineBinding::VolumeTextures) &&
                                         slot < uint32_t(EngineBinding::ShadowMask) && shader.m_Device->GetBindlessTextureLimit() != 0});
        }
        for (const auto& binding : resources)
            material.Entries.push_back({binding.Binding,
                                        binding.Kind == ShaderBindingKind::UniformBuffer ?
                                            RenderHardware::BindingType::UniformBuffer :
                                            RenderHardware::BindingType::CombinedTextureSampler});
        try
        {
            shader.EngineLayout   = shader.m_Device->CreateBindGroupLayout(engine);
            shader.MaterialLayout = shader.m_Device->CreateBindGroupLayout(material);
        }
        catch (const std::exception& e)
        {
            return GpuBuildError(e);
        }
        for (const auto& resource : resources)
        {
            if (resource.Count != 1)
                return Failure("descriptor arrays are not supported ('" + resource.Name + "')");
            if (resource.Kind == ShaderBindingKind::CombinedImageSampler)
            {
                const auto found = data.TextureFallbacks.find(resource.Name);
                const auto role  = found == data.TextureFallbacks.end() ? ShaderTextureFallback::White : found->second;
                if (uint32_t(role) > uint32_t(ShaderTextureFallback::Normal))
                    return Failure("invalid texture fallback");
                shader.m_SamplerFallbacks.emplace(resource.Binding, role);
            }
        }

        return compiled;
    }
    bool GpuShader::PrepareParticleSprite() const
    {
        if (SpriteProgram)
            return true;
        if (!m_Source)
            return false;
        auto converted = MakeParticleSpriteShader(*m_Source);
        if (auto e = std::get_if<AssetError>(&converted))
        {
            CORE_ERROR("Particle sprite shader: {0}", e->Message);
            return false;
        }
        SpriteProgram = m_Device->CreateShader(std::get<ShaderData>(converted));
        SpriteLayout  = ParticleSpriteLayout(*m_Device);
        return true;
    }
    bool GpuShader::PrepareParticleMesh() const
    {
        if (MeshProgram)
            return true;
        if (!m_Source)
            return false;
        auto converted = MakeParticleSpriteShader(*m_Source, true);
        if (auto e = std::get_if<AssetError>(&converted))
        {
            CORE_ERROR("Particle mesh shader: {0}", e->Message);
            return false;
        }
        MeshProgram = m_Device->CreateShader(std::get<ShaderData>(converted));
        MeshLayout  = ParticleSpriteLayout(*m_Device);
        return true;
    }
    bool GpuShader::PrepareParticleRibbon() const
    {
        if (RibbonProgram)
            return true;
        if (!m_Source)
            return false;
        auto converted = MakeParticleSpriteShader(*m_Source, false, true);
        if (auto e = std::get_if<AssetError>(&converted))
        {
            CORE_ERROR("Particle mesh shader: {0}", e->Message);
            return false;
        }
        RibbonProgram = m_Device->CreateShader(std::get<ShaderData>(converted));
        RibbonLayout  = ParticleSpriteLayout(*m_Device);
        return true;
    }
    bool GpuShader::PrepareParticleVolume(bool ribbon) const
    {
        auto& program = ribbon ? RibbonVolumeProgram : SpriteVolumeProgram;
        if (program)
            return true;
        if (!m_Source)
            return false;
        auto converted = MakeParticleSpriteShader(*m_Source, false, ribbon, true);
        if (auto error = std::get_if<AssetError>(&converted))
            throw std::runtime_error(error->Message);
        ParticleVolumeLayout = ParticleSpriteLayout(*m_Device, true);
        program              = m_Device->CreateShader(std::get<ShaderData>(converted));
        return true;
    }
    bool GpuShader::PrepareSkinning(bool smoothNormalFallback) const
    {
        auto& program = smoothNormalFallback ? SkinnedNormalFallbackProgram : SkinnedProgram;
        if (program)
            return true;
        if (!m_Source)
            return false;
        auto converted = MakeSkinnedShader(*m_Source, smoothNormalFallback);
        if (auto* error = std::get_if<AssetError>(&converted))
        {
            CORE_ERROR("Skinning shader: {0}", error->Message);
            return false;
        }
        auto& data = std::get<ShaderData>(converted);
        program    = m_Device->CreateShader(data);
        if (!SkinLayout)
            SkinLayout = SkinningLayout(*m_Device);
        for (size_t i = 0; i < Passes.size(); ++i)
        {
            ShaderData pass;
            pass.Code = data.Passes[i].Code;
            pass.DebugName    = program->DebugName + "/Pass/" + data.Passes[i].Name;
            pass.DebugSources = data.Passes[i].DebugSources;
            auto& passProgram =
                smoothNormalFallback ? Passes[i].SkinnedNormalFallbackProgram : Passes[i].SkinnedProgram;
            passProgram = m_Device->CreateShader(pass);
        }
        m_SkinnedSources[smoothNormalFallback ? 1 : 0] = std::make_shared<const ShaderData>(std::move(data));
        return true;
    }
    RenderHardware::Handle<RenderHardware::Shader> GpuShader::PrepareStandardDepthNormals(bool skinned,
                                                                                          bool reflections) const
    {
        auto& program = m_StandardDepthNormalsPrograms[(skinned ? 1 : 0) + (reflections ? 2 : 0)];
        if (program)
            return program;
        if (skinned && !PrepareSkinning())
            return {};
        const auto& source    = skinned ? m_SkinnedSources[0] : m_Source;
        auto        converted = MakeStandardDepthNormalsShader(*source, reflections);
        if (const auto* error = std::get_if<AssetError>(&converted))
            throw std::runtime_error("Standard depth normals: " + error->Message);
        program = m_Device->CreateShader(std::get<ShaderData>(converted));
        return program;
    }
    RenderHardware::Handle<RenderHardware::Shader> GpuShader::PrepareBindlessStandard(bool depth,
                                                                                      bool reflections) const
    {
        auto& program = m_BindlessStandardPrograms[depth ? reflections ? 2 : 1 : 0];
        if (!program)
        {
            const auto& source = GetBindlessStandardShader(depth, reflections);
            if (const auto* error = std::get_if<AssetError>(&source))
                throw std::runtime_error("Bindless standard shader: " + error->Message);
            program = m_Device->CreateShader(std::get<ShaderData>(source));
        }
        return program;
    }
    RenderHardware::Handle<RenderHardware::Shader>
    GpuShader::PrepareDepthOnlyPrepass(size_t pass, bool skinned, bool smoothNormalFallback) const
    {
        auto& program = Passes.at(pass).DepthOnlyPrepassPrograms[skinned ? (smoothNormalFallback ? 2 : 1) : 0];
        if (program)
            return program;
        auto converted = MakeDepthOnlyPrepassShader(m_Source->Passes.at(pass).Code);
        if (skinned && std::holds_alternative<ShaderData>(converted))
            converted = MakeSkinnedShader(std::get<ShaderData>(converted), smoothNormalFallback);
        if (const auto* error = std::get_if<AssetError>(&converted))
        {
            CORE_ERROR("Depth prepass shader: {0}", error->Message);
            return {};
        }
        program = m_Device->CreateShader(std::get<ShaderData>(converted));
        return program;
    }
    RenderHardware::Handle<RenderHardware::Shader>
    GpuShader::PreparePrepassInvalidation(uint32_t location, bool skinned, bool smoothNormalFallback) const
    {
        auto& program = m_PrepassInvalidationPrograms[location][skinned ? (smoothNormalFallback ? 2 : 1) : 0];
        if (program)
            return program;
        auto converted = MakePrepassInvalidationShader(m_Source->Code, location);
        if (skinned && std::holds_alternative<ShaderData>(converted))
            converted = MakeSkinnedShader(std::get<ShaderData>(converted), smoothNormalFallback);
        if (const auto* error = std::get_if<AssetError>(&converted))
            throw std::runtime_error("Prepass invalidation shader: " + error->Message);
        program = m_Device->CreateShader(std::get<ShaderData>(converted));
        return program;
    }
    RenderHardware::Handle<RenderHardware::Shader>
    GpuShader::PrepareTemporalMasks(const MaterialPipelineKey&                    key,
                                    uint32_t                                       location,
                                    const MaterialRenderState&                     render,
                                    RenderHardware::Handle<RenderHardware::Shader> vertexSource,
                                    bool                                           skinned,
                                    bool                                           smoothFallback,
                                    bool                                           invalidateNormals,
                                    const GpuShaderPass*                           extraPass) const
    {
        auto& program = m_TemporalMaskPrograms[key];
        if (program)
            return program;
        auto source = *m_Source;
        source.Passes.clear();
        if (extraPass)
            source.Code = m_Source->Passes.at(size_t(extraPass - Passes.data())).Code;
        auto checked = [](std::variant<ShaderData, AssetError> result) {
            if (const auto* error = std::get_if<AssetError>(&result))
                throw std::runtime_error(error->Message);
            return std::get<ShaderData>(std::move(result));
        };
        if (vertexSource)
            source = checked(
                MakeParticleSpriteShader(source,
                                         vertexSource == MeshProgram,
                                         vertexSource == RibbonProgram || vertexSource == RibbonVolumeProgram,
                                         vertexSource == SpriteVolumeProgram || vertexSource == RibbonVolumeProgram));
        else if (skinned)
            source = checked(MakeSkinnedShader(source, smoothFallback));
        source = checked(MakeTemporalMaskShader(source.Code, location, render));
        if (invalidateNormals && !extraPass)
            source = checked(MakePrepassInvalidationShader(source.Code, location - 1));
        program = m_Device->CreateShader(source);
        return program;
    }
    RenderHardware::Handle<RenderHardware::Shader>
    GpuShader::PrepareFog(const MaterialPipelineKey&                    key,
                          uint32_t                                       location,
                          const MaterialRenderState&                     render,
                          RenderHardware::Handle<RenderHardware::Shader> vertexSource,
                          bool                                           skinned,
                          bool                                           smoothFallback,
                          bool                                           invalidateNormals,
                          bool                                           temporal,
                          const GpuShaderPass*                           extraPass,
                          bool                                           deferFog) const
    {
        auto& program = m_FogPrograms[key];
        if (program)
            return program;
        auto source = *m_Source;
        source.Passes.clear();
        if (extraPass)
            source.Code = m_Source->Passes.at(size_t(extraPass - Passes.data())).Code;
        auto checked = [](std::variant<ShaderData, AssetError> result) {
            if (auto e = std::get_if<AssetError>(&result))
                throw std::runtime_error(e->Message);
            return std::get<ShaderData>(std::move(result));
        };
        if (vertexSource)
            source = checked(
                MakeParticleSpriteShader(source,
                                         vertexSource == MeshProgram,
                                         vertexSource == RibbonProgram || vertexSource == RibbonVolumeProgram,
                                         vertexSource == SpriteVolumeProgram || vertexSource == RibbonVolumeProgram));
        else if (skinned)
            source = checked(MakeSkinnedShader(source, smoothFallback));
        if (temporal)
            source = checked(MakeTemporalMaskShader(source.Code, location, render));
        if (invalidateNormals && !extraPass)
            source = checked(MakePrepassInvalidationShader(source.Code, location - (temporal ? 1 : 0)));
        auto fogAlpha = render.AlphaMode;
        if (extraPass && extraPass->State.Blend)
        {
            if (extraPass->State.DestinationColor == ShaderBlendFactor::One)
                fogAlpha = MaterialAlphaMode::Additive;
            else if (extraPass->State.SourceColor == ShaderBlendFactor::One)
                fogAlpha = MaterialAlphaMode::Premultiplied;
        }
        source  = checked(MakeFogShader(source.Code,
                                        uint32_t(fogAlpha) | (OutputSpace == ShaderOutputSpace::Display ? 256u : 0u) |
                                            (deferFog ? 512u : 0u)));
        program = m_Device->CreateShader(source);
        return program;
    }
    GpuShader::~GpuShader()                               = default;
    GpuShader::GpuShader(GpuShader&&) noexcept            = default;
    GpuShader& GpuShader::operator=(GpuShader&&) noexcept = default;
} // namespace Kans

namespace Kans
{
    GpuShader GpuShader::Snapshot() const
    {
        GpuShader copy;
        copy.m_Device                     = m_Device;
        copy.Program                      = Program;
        copy.RibbonProgram                = RibbonProgram;
        copy.RibbonDepthProgram           = RibbonDepthProgram;
        copy.RibbonLayout                 = RibbonLayout;
        copy.MeshDepthProgram             = MeshDepthProgram;
        copy.MeshProgram                  = MeshProgram;
        copy.MeshLayout                   = MeshLayout;
        copy.SpriteProgram                = SpriteProgram;
        copy.SpriteLayout                 = SpriteLayout;
        copy.SpriteVolumeProgram            = SpriteVolumeProgram;
        copy.RibbonVolumeProgram            = RibbonVolumeProgram;
        copy.ParticleVolumeLayout           = ParticleVolumeLayout;
        copy.m_Source                     = m_Source;
        copy.m_SkinnedSources               = m_SkinnedSources;
        copy.m_StandardDepthNormalsPrograms = m_StandardDepthNormalsPrograms;
        copy.SkinnedNormalFallbackProgram = SkinnedNormalFallbackProgram;
        copy.SkinnedProgram               = SkinnedProgram;
        copy.SkinLayout                   = SkinLayout;
        copy.EngineLayout                 = EngineLayout;
        copy.MaterialLayout               = MaterialLayout;
        copy.EngineResources              = EngineResources;
        copy.DepthPipelines                 = DepthPipelines;
        copy.Pipelines                    = Pipelines;
        copy.Passes                       = Passes;
        copy.UsesSmoothNormals            = UsesSmoothNormals;
        copy.OutputSpace                  = OutputSpace;
        copy.Domain                       = Domain;
        copy.PostStage                    = PostStage;
        copy.m_SamplerFallbacks           = m_SamplerFallbacks;
        copy.m_PrepassInvalidationPrograms  = m_PrepassInvalidationPrograms;
        copy.m_TemporalMaskPrograms         = m_TemporalMaskPrograms;
        copy.m_FogPrograms                  = m_FogPrograms;
        return copy;
    }
} // namespace Kans
