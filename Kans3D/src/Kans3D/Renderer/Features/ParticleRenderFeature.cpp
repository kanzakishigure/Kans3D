#include "kspch.h"
#include "ParticleRenderFeature.h"
#include "Kans3D/Asset/Runtime/MaterialShaderInterface.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Renderer/2D/SpriteBatch.h"
#include "Kans3D/Renderer/Graph/PreparedGraphicsCommands.h"
#include "Kans3D/Renderer/Lighting/AreaLights.h"
#include "Kans3D/Renderer/Lighting/ShadowMaps.h"
#include "Kans3D/Renderer/Geometry/MeshLod.h"
#include "Kans3D/Renderer/Particles/ParticleSprite.h"
#include "Kans3D/Renderer/Passes/ExposureBinding.h"
#include "Kans3D/Renderer/RenderFrame.h"
#include "Kans3D/Renderer/Shading/Library/InternalShader.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFault.h"
#include "Kans3D/Renderer/Shading/Material/MaterialPass.h"
#include "Kans3D/Renderer/Shading/Material/MaterialPipeline.h"
#include "Kans3D/Renderer/Passes/Temporal.h"
#include "Kans3D/VFX/VfxGpu.h"
namespace Kans
{
    namespace
    {
        using namespace RenderHardware;

        bool UsesParticleLightingVolume(const Vfx::Renderer& renderer, const GpuMaterialBindings& bindings)
        {
            return renderer.Kind != Vfx::RendererKind::Mesh && renderer.Lighting == Vfx::LightingEvaluation::Volume &&
                   IsTransparentMaterial(bindings.Render.AlphaMode) &&
                   (IsStandardShader(bindings.Shader) || bindings.Shader == SixWaySmokeShaderID());
        }

        bool PrepareParticleShader(const GpuShader& shader, Vfx::RendererKind kind, MaterialPassData& pass, bool volume)
        {
            if (volume)
            {
                const bool ribbon = kind == Vfx::RendererKind::Ribbon;
                if (!shader.PrepareParticleVolume(ribbon))
                    return false;
                pass.VertexSource = ribbon ? shader.RibbonVolumeProgram : shader.SpriteVolumeProgram;
                pass.VertexLayout = shader.ParticleVolumeLayout;
            }
            else if (kind == Vfx::RendererKind::Ribbon)
            {
                if (!shader.PrepareParticleRibbon())
                    return false;
                pass.VertexSource = shader.RibbonProgram;
                pass.VertexLayout = shader.RibbonLayout;
            }
            else if (kind == Vfx::RendererKind::Mesh)
            {
                if (!shader.PrepareParticleMesh())
                    return false;
                pass.VertexSource = shader.MeshProgram;
                pass.VertexLayout = shader.MeshLayout;
                pass.ParticleMesh = true;
            }
            else
            {
                if (!shader.PrepareParticleSprite())
                    return false;
                pass.VertexSource = shader.SpriteProgram;
                pass.VertexLayout = shader.SpriteLayout;
            }
            return true;
        }

        AssetID MeshMaterial(const Vfx::Renderer& renderer, uint32_t entry, const GpuMesh& mesh, uint32_t section)
        {
            const auto  slot      = mesh.Sections[section].MaterialSlot;
            const auto& overrides = renderer.Meshes[entry].MaterialOverrides;
            const auto  material  = overrides.find(slot);
            return material != overrides.end()      ? material->second :
                   slot < mesh.MaterialSlots.size() ? mesh.MaterialSlots[slot].DefaultMaterial :
                                                      mesh.Material;
        }

        // Colour and shadow draws must sample the same effect inputs, including a released image.
        Ref<GpuMaterialBindings>
        BindPictures(const Vfx::SystemInstance& instance, const GpuShader& shader, const GpuMaterialBindings*& bindings)
        {
            Ref<GpuMaterialBindings> result;
            for (const auto& [name, value] : instance.Parameters())
            {
                if (value.Kind != Vfx::Type::Texture || !value.Texture.IsValid())
                    continue;
                for (const auto& sampler : MaterialShaderResources(shader.Source()->Reflection))
                {
                    if (sampler.Kind != ShaderBindingKind::CombinedImageSampler ||
                        std::string_view(name).substr(5) != sampler.Name)
                        continue;
                    if (!result)
                        result = CreateRef<GpuMaterialBindings>(bindings->Snapshot());
                    auto& textures = result->Textures;
                    auto  slot     = std::find_if(textures.begin(), textures.end(), [&](const auto& pair) {
                        return pair.first == sampler.Binding;
                    });
                    if (slot == textures.end())
                        textures.emplace_back(sampler.Binding, value.Texture);
                    else
                        slot->second = value.Texture;
                }
            }
            if (result)
                bindings = result.get();
            return result;
        }
    } // namespace

    std::vector<Bounds> ParticleRenderFeature::ShadowReceivers(RenderFrame& frame)
    {
        std::vector<Bounds> receivers;
        auto world = frame.World.GetVfxWorld();
        if (!world)
            return receivers;
        Frustum frustum(frame.SceneProjection() * frame.View.Scene.sceneCamera.viewMatrix);
        for (const auto& [id, instance] : world->Instances())
            for (const auto& e : instance->Emitters())
            {
                if (frame.View.HiddenHierarchy.count(id) || frame.View.HidesPart(id, SortPart::Particle) ||
                    !e.Failure.empty() || e.HiddenByDistance || !Vfx::GpuEmitter::CanDraw(e))
                    continue;
                const auto bounds = instance->ParticleBounds(e);
                if (bounds.IsValid() && !frustum.Intersects(bounds))
                    continue;
                const auto& renderers = e.Compiled->Settings.Renderers;
                if (std::any_of(renderers.begin(), renderers.end(), [&, &instance = instance](const auto& renderer) {
                    if (!renderer.ReceiveShadows)
                        return false;
                    auto samples = [&](AssetID material) {
                        auto bindings = frame.GetBindings(material, false);
                        if (!bindings || !bindings->Render.ReceiveShadows)
                            return false;
                        if (UsesParticleLightingVolume(renderer, *bindings))
                            return true;
                        auto shader = frame.GetShader(material, bindings->Shader);
                        return shader && std::any_of(shader->EngineResources.begin(), shader->EngineResources.end(),
                            [](const auto& resource) {
                                auto slot = resource.Binding;
                                return (slot >= uint32_t(EngineBinding::DirectionalShadow) &&
                                        slot <= uint32_t(EngineBinding::PointShadow3)) ||
                                       slot == uint32_t(EngineBinding::SpotShadowAtlas) ||
                                       slot == uint32_t(EngineBinding::SpotShadowRaw);
                            });
                    };
                    if (renderer.Kind != Vfx::RendererKind::Mesh)
                        return samples(instance->MaterialFor(renderer.Material));
                    for (uint32_t i = 0; i < renderer.Meshes.size(); ++i)
                        if (auto mesh = frame.GetMesh(renderer.Meshes[i].Mesh))
                            for (uint32_t j = 0; j < mesh->Sections.size(); ++j)
                                if (samples(instance->MaterialFor(MeshMaterial(renderer, i, *mesh, j))))
                                    return true;
                    return false;
                }))
                    receivers.push_back(bounds);
            }
        return receivers;
    }

    bool ParticleRenderFeature::PrewarmMaterials(RenderAssetCache&         cache,
                                                 const VfxSystemAsset&     source,
                                                 bool                      fog,
                                                 bool                      temporal,
                                                 const std::set<uint32_t>& samples,
                                                 std::set<AssetID>&        shaders)
    {
        std::shared_ptr<FogState> fogLayout;
        if (fog)
        {
            fogLayout               = std::make_shared<FogState>();
            fogLayout->SampleLayout = CreateFogSampleLayout(*cache.GetDevice());
        }
        const GpuMesh empty;
        bool          complete = true;
        for (const auto& emitter : source.GetData().Emitters)
            for (const auto& renderer : emitter.Settings.Renderers)
            {
                const auto prepare = [&](AssetID material, const GpuMesh& mesh) {
                    const auto* bindings = cache.GetMaterialBindings(material);
                    const auto* shader   = bindings ? cache.GetShader(bindings->Shader) : nullptr;
                    if (!shader || shader->Domain != ShaderDomain::Surface)
                        return;
                    MaterialPassData pass;
                    const bool       volume = UsesParticleLightingVolume(renderer, *bindings);
                    if (!PrepareParticleShader(*shader, renderer.Kind, pass, volume))
                        return;
                    if (volume)
                        Renderer::Acquire(cache.GetDevice())->GetParticleLightingPipeline();
                    shaders.insert(bindings->Shader);
                    pass.Render = bindings->Render;
                    pass.DebugName =
                        "VFX/" + source.assetID.ToString() + "/" + emitter.Settings.Name + "/Renderer/" + renderer.Guid;
                    // The first live particle can appear one tick after the first picture. Queue
                    // its actual scene target alongside the other startup draws, before it spawns.
                    if (CheckingPackagedPipelines())
                    {
                        pass.Fog = fogLayout;
                        const bool hdr = shader->OutputSpace == ShaderOutputSpace::LinearHDR || pass.Fog;
                        const auto prepareView = [&](uint32_t count, bool masks) {
                            pass.Samples      = count;
                            pass.ColorFormats = {hdr ? Format::RGBA16Float : Format::RGBA8Unorm, Format::RGBA8Unorm};
                            pass.WriteTemporalMasks = masks;
                            if (pass.WriteTemporalMasks)
                                pass.ColorFormats.push_back(Format::RG8Unorm);
                            PrepareMaterialDrawPipeline(cache, *shader, mesh, pass);
                        };
                        for (auto count : samples)
                            prepareView(count, false);
                        if (temporal)
                            prepareView(1, true);
                        return;
                    }
                    // Warm the single-output scene target for each authored sample count and both temporal modes.
                    auto editorSamples = samples;
                    editorSamples.insert(1);
                    for (const auto samplesForView : editorSamples)
                    {
                        pass.Samples = samplesForView;
                        for (const auto& fogVariant : {fogLayout, std::shared_ptr<FogState> {}})
                        {
                            pass.Fog                = fogVariant;
                            const bool hdr          = shader->OutputSpace == ShaderOutputSpace::LinearHDR || pass.Fog;
                            pass.ColorFormats       = {hdr ? Format::RGBA16Float : Format::RGBA8Unorm};
                            pass.WriteTemporalMasks = false;
                            complete &= PrepareMaterialDrawPipeline(cache, *shader, mesh, pass);
                            if (samplesForView == 1)
                            {
                                pass.WriteTemporalMasks = true;
                                pass.ColorFormats.push_back(Format::RG8Unorm);
                                complete &= PrepareMaterialDrawPipeline(cache, *shader, mesh, pass);
                            }
                            if (!fogLayout)
                                break;
                        }
                    }
                };
                if (renderer.Kind == Vfx::RendererKind::Sprite || renderer.Kind == Vfx::RendererKind::Ribbon)
                    prepare(renderer.Material, empty);
                else if (renderer.Kind == Vfx::RendererKind::Mesh)
                    for (uint32_t entry = 0; entry < renderer.Meshes.size(); ++entry)
                        if (const auto* mesh = cache.GetMesh(renderer.Meshes[entry].Mesh, false))
                            for (uint32_t section = 0; section < mesh->Sections.size(); ++section)
                                prepare(MeshMaterial(renderer, entry, *mesh, section), *mesh);
            }
        return complete;
    }

    void ParticleRenderFeature::Prepare(RenderView&, RenderFrame& frame)
    {
        auto world = frame.World.GetVfxWorld();
        if (!world || world->Instances().empty())
            return;
        frame.Output.EnsureSampledDepth();
    }
    void ParticleRenderFeature::Simulate(RenderGraph& graph, RenderFrame& frame)
    {
        // A second view of a running game must not consume queued GPU ticks.
        if (frame.View.ReadOnlyParticles)
            return;
        auto world = frame.World.GetVfxWorld();
        if (!world)
            return;
        for (const auto& [id, instance] : world->Instances())
        {
            instance->Depth = world->Depth;
            Vfx::GpuEmitter::AddSystemPasses(graph,
                                             *instance,
                                             *frame.GetDevice(),
                                             world->GetPrewarmedPrograms(*instance->Asset(), *frame.GetDevice()));
            for (const auto& e : instance->Emitters())
                frame.Stats.SimulatedParticles += e.ParticleCount;
        }
    }
    void ParticleRenderFeature::RecordMeshShadows(RenderGraph&                 graph,
                                                  RenderFrame&                 frame,
                                                  RenderHardware::CommandList& commands,
                                                  const EngineFrameUniforms&   lighting,
                                                  const ShaderData&            depthSource,
                                                  std::vector<GraphUse>&       uses,
                                                  bool                         point,
                                                  float                        constantBias,
                                                  float                        slopeBias)
    {
        using namespace RenderHardware;
        auto world = frame.World.GetVfxWorld();
        if (!world || !frame.Assets())
            return;
        auto                           device = frame.GetDevice();
        Handle<RenderHardware::Buffer> frameBuffer;
        const auto                     use = [&](GraphUse u) {
            if (std::none_of(uses.begin(), uses.end(), [&](const auto& v) {
                    return u.IsBuffer == v.IsBuffer && u.Texture == v.Texture;
                }))
                uses.push_back(u);
        };
        for (const auto& [id, instance] : world->Instances())
            for (auto& e : instance->Emitters())
            {
                if (frame.View.HiddenHierarchy.count(id) || frame.View.HidesPart(id, SortPart::Particle) ||
                    !e.Failure.empty() || e.HiddenByDistance || !Vfx::GpuEmitter::CanDraw(e))
                    continue;
                const auto first = graph.PassCount();
                try
                {
                    auto gpu = e.GPU.get();
                    for (const auto& renderer : e.Compiled->Settings.Renderers)
                    {
                        if ((renderer.Kind != Vfx::RendererKind::Mesh && renderer.Kind != Vfx::RendererKind::Ribbon) ||
                            !renderer.CastsShadows())
                            continue;
                        const auto offset = [&](const char* name) {
                            for (const auto& a : e.Compiled->Attributes)
                                if (a.Name == renderer.Bindings.at(name))
                                    return a.Offset;
                            return 0u;
                        };
                        if (renderer.Kind == Vfx::RendererKind::Ribbon)
                        {
                            auto bindings = frame.GetBindings(instance->MaterialFor(renderer.Material), false);
                            auto shader =
                                bindings ? frame.GetShader(instance->MaterialFor(renderer.Material), bindings->Shader) :
                                           nullptr;
                            if (!bindings || !shader || IsTransparentMaterial(bindings->Render.AlphaMode))
                                continue;
                            const GpuShaderPass* caster    = nullptr;
                            bool                 hasCaster = false;
                            for (const auto& pass : shader->Passes)
                                if (pass.Tag == "ShadowCaster")
                                {
                                    hasCaster = true;
                                    if (bindings->PassEnabled(pass.Name))
                                    {
                                        caster = &pass;
                                        break;
                                    }
                                }
                            if (hasCaster && !caster)
                                continue;
                            if (!caster)
                            {
                                bindings = frame.GetBindings(instance->MaterialFor(renderer.Material), true);
                                shader   = bindings ? frame.GetShader(instance->MaterialFor(renderer.Material),
                                                                      bindings->Shader) :
                                                      nullptr;
                            }
                            if (!bindings || !shader)
                                continue;
                            if (!shader->RibbonDepthProgram)
                            {
                                auto source = depthSource;
                                if (caster && shader->Source())
                                    for (const auto& pass : shader->Source()->Passes)
                                        if (pass.Name == caster->Name)
                                            source.Code = pass.Code;
                                source.Passes.clear();
                                auto converted = MakeParticleSpriteShader(source, false, true);
                                if (auto error = std::get_if<AssetError>(&converted))
                                    throw std::invalid_argument(error->Message);
                                shader->RibbonDepthProgram = device->CreateShader(std::get<ShaderData>(converted));
                            }
                            auto                   ribbon = gpu->BuildRibbon(graph,
                                                                             e,
                                                                             renderer,
                                                                             frame.View.Scene.sceneCamera.viewMatrix,
                                                                             instance->OwnerTransform());
                            ParticleSpriteUniforms uniform;
                            EngineObjectUniforms   object;
                            object.MaterialRender     = {float(bindings->Render.AlphaMode),
                                                         bindings->Render.AlphaCutoff,
                                                         float(bindings->Render.DoubleSided),
                                                         0};
                            auto             uniforms = gpu->UploadUniform(graph, &uniform, sizeof(uniform));
                            MaterialPassData pass;
                            pass.MaterialParameters = frame.View.MaterialParameters;
                            pass.MaterialMipBias   = frame.MaterialMipBias;
                            pass.DebugName         = "VFX/" + instance->Asset()->assetID.ToString() + "/" +
                                                     e.Compiled->Settings.Name + "/Shadow";
                            pass.Frame             = gpu->UploadUniform(graph, &lighting, sizeof(lighting));
                            pass.Object            = gpu->UploadUniform(graph, &object, sizeof(object));
                            pass.Render            = bindings->Render;
                            pass.VertexSource      = shader->RibbonDepthProgram;
                            pass.VertexLayout      = ParticleSpriteLayout(*device);
                            pass.IndirectArguments = ribbon.Arguments;
                            pass.ShadowDepth       = true;
                            pass.Shadows           = frame.Assets()->GetShadowFallback();
                            pass.ColorFormats.clear();
                            pass.DepthFront         = point ? FrontFace::Clockwise : FrontFace::CounterClockwise;
                            pass.ConstantBias       = constantBias;
                            pass.SlopeBias          = slopeBias;
                            pass.Environment        = frame.GetMaterialEnvironment();
                            pass.EnvironmentSampler = frame.Services.GetMaterialEnvironmentSampler();
                            pass.AreaLighting       = frame.View.AreaLighting;
                            BindGroupDesc group;
                            group.Layout  = pass.VertexLayout;
                            group.Entries = {{0, ribbon.Vertices, 0, ribbon.Vertices->GetDesc().Bytes},
                                             {1, gpu->Alive, 0, gpu->Alive->GetDesc().Bytes},
                                             {2, uniforms, 0, sizeof(uniform)}};
                            BindGroupEntry image;
                            image.Slot            = 3;
                            image.TextureResource = pass.Shadows->Directional;
                            image.SamplerResource = pass.Shadows->Raw;
                            group.Entries.push_back(image);
                            pass.VertexGroup = device->CreateBindGroup(group);
                            use({graph.ImportBuffer("VFX ribbon shadow vertices", ribbon.Vertices),
                                 GraphAccess::StorageRead});
                            use({graph.ImportBuffer("VFX ribbon shadow arguments", ribbon.Arguments),
                                 GraphAccess::IndirectRead});
                            for (auto u : {pass.Frame, pass.Object, uniforms})
                                use({graph.ImportBuffer("VFX ribbon shadow uniform", u), GraphAccess::UniformRead});
                            auto textured = BindPictures(*instance, *shader, bindings);
                            if (textured)
                                bindings = PrepareSurfaceBindings(*frame.Assets(), *shader, *bindings, pass);
                            for (auto image : bindings->Images)
                                use({graph.ImportTexture("VFX ribbon shadow material", image),
                                     GraphAccess::SampledRead});
                            use({graph.ImportTexture("VFX ribbon shadow fallback", pass.Shadows->Directional),
                                 GraphAccess::SampledRead});
                            GpuMesh empty;
                            bool    recorded = false;
                            RecordMaterialDraw(
                                *frame.Assets(), commands, *shader, *bindings, empty, pass, caster, &recorded);
                            if (recorded)
                            {
                                ++frame.Stats.DrawCalls;
                                ++frame.View.ShadowStats.DrawCalls;
                            }
                            continue;
                        }
                        if (!frameBuffer)
                            frameBuffer = gpu->UploadUniform(graph, &lighting, sizeof(lighting));
                        for (uint32_t entry = 0; entry < renderer.Meshes.size(); ++entry)
                        {
                            const auto& item = renderer.Meshes[entry];
                            auto        mesh = frame.GetMesh(item.Mesh);
                            if (!mesh)
                                continue;
                            auto bin = gpu->BinMesh(graph, renderer, entry, mesh->Sections, gpu->Alive);
                            for (uint32_t section = 0; section < mesh->Sections.size(); ++section)
                            {
                                const auto material =
                                    instance->MaterialFor(MeshMaterial(renderer, entry, *mesh, section));
                                auto bindings = frame.GetBindings(material, false);
                                auto shader   = bindings ? frame.GetShader(material, bindings->Shader) : nullptr;
                                if (!bindings || !shader || IsTransparentMaterial(bindings->Render.AlphaMode))
                                    continue;
                                const GpuShaderPass* caster    = nullptr;
                                bool                 hasCaster = false;
                                for (const auto& pass : shader->Passes)
                                    if (pass.Tag == "ShadowCaster")
                                    {
                                        hasCaster = true;
                                        if (bindings->PassEnabled(pass.Name))
                                        {
                                            caster = &pass;
                                            break;
                                        }
                                    }
                                if (hasCaster && !caster)
                                    continue;
                                if (!caster)
                                {
                                    bindings = frame.GetBindings(material, true);
                                    shader   = bindings ? frame.GetShader(material, bindings->Shader) : nullptr;
                                }
                                if (!bindings || !shader)
                                    continue;
                                if (!shader->MeshDepthProgram)
                                {
                                    auto source = depthSource;
                                    if (caster && shader->Source())
                                        for (const auto& pass : shader->Source()->Passes)
                                            if (pass.Name == caster->Name)
                                                source.Code = pass.Code;
                                    source.Passes.clear();
                                    auto converted = MakeParticleSpriteShader(source, true);
                                    if (auto error = std::get_if<AssetError>(&converted))
                                        throw std::invalid_argument(error->Message);
                                    shader->MeshDepthProgram = device->CreateShader(std::get<ShaderData>(converted));
                                }
                                ParticleSpriteUniforms uniform;
                                uniform.Owner       = instance->OwnerTransform();
                                uniform.InverseView = glm::inverse(frame.View.Scene.sceneCamera.viewMatrix);
                                uniform.Attributes0 = {
                                    offset("Position"), offset("Color"), offset("Scale"), offset("MeshOrientation")};
                                uniform.Attributes1 = {offset("Velocity"),
                                                       0,
                                                       offset("DynamicMaterialParameter"),
                                                       e.Compiled->Settings.Capacity};
                                uniform.MeshScale   = glm::vec4(item.Scale, 0);
                                uniform.MeshPivot   = glm::vec4(item.PivotOffset, 0);
                                uniform.LockedAxis  = glm::vec4(renderer.LockedAxis, float(renderer.LockedAxisEnable));
                                uniform.Options = {float(renderer.FacingMode),
                                                   0,
                                                   0,
                                                   float(e.Compiled->Settings.SimulationSpace == Vfx::Space::Local)};
                                auto                 uniforms = gpu->UploadUniform(graph, &uniform, sizeof(uniform));
                                EngineObjectUniforms object;
                                object.MaterialRender = {float(bindings->Render.AlphaMode),
                                                         bindings->Render.AlphaCutoff,
                                                         float(bindings->Render.DoubleSided),
                                                         0};
                                MaterialPassData pass;
                                pass.MaterialParameters = frame.View.MaterialParameters;
                                pass.MaterialMipBias   = frame.MaterialMipBias;
                                pass.DebugName         = "VFX/" + instance->Asset()->assetID.ToString() + "/" +
                                                         e.Compiled->Settings.Name + "/Shadow";
                                pass.Frame             = frameBuffer;
                                pass.Object            = gpu->UploadUniform(graph, &object, sizeof(object));
                                pass.Render            = bindings->Render;
                                pass.ParticleMesh      = true;
                                pass.VertexSource      = shader->MeshDepthProgram;
                                pass.VertexLayout      = ParticleSpriteLayout(*device);
                                pass.IndirectArguments = bin.Arguments;
                                pass.IndirectOffset    = section * 20;
                                pass.Section           = section;
                                pass.ShadowDepth       = true;
                                pass.Shadows           = frame.Assets()->GetShadowFallback();
                                pass.ColorFormats.clear();
                                pass.DepthFront         = point ? FrontFace::Clockwise : FrontFace::CounterClockwise;
                                pass.ConstantBias       = constantBias;
                                pass.SlopeBias          = slopeBias;
                                pass.Environment        = frame.GetMaterialEnvironment();
                                pass.EnvironmentSampler = frame.Services.GetMaterialEnvironmentSampler();
                                pass.AreaLighting       = frame.View.AreaLighting;
                                BindGroupDesc group;
                                group.Layout  = pass.VertexLayout;
                                group.Entries = {{0, gpu->Attributes, 0, gpu->Attributes->GetDesc().Bytes},
                                                 {1, bin.Indices, 0, bin.Indices->GetDesc().Bytes},
                                                 {2, uniforms, 0, sizeof(uniform)}};
                                BindGroupEntry image;
                                image.Slot            = 3;
                                image.TextureResource = pass.Shadows->Directional;
                                image.SamplerResource = pass.Shadows->Raw;
                                group.Entries.push_back(image);
                                pass.VertexGroup = device->CreateBindGroup(group);
                                for (auto u : {pass.Frame, pass.Object, uniforms})
                                    use({graph.ImportBuffer("VFX mesh shadow uniform", u), GraphAccess::UniformRead});
                                use({graph.ImportBuffer("VFX shadow attributes", gpu->Attributes),
                                     GraphAccess::StorageRead});
                                use({graph.ImportBuffer("VFX shadow alive", bin.Indices), GraphAccess::StorageRead});
                                use({graph.ImportBuffer("VFX shadow arguments", bin.Arguments),
                                     GraphAccess::IndirectRead});
                                use({graph.ImportBuffer("VFX shadow vertices", mesh->Vertices),
                                     GraphAccess::VertexRead});
                                use({graph.ImportBuffer("VFX shadow indices", mesh->Indices), GraphAccess::IndexRead});
                                auto textured = BindPictures(*instance, *shader, bindings);
                                if (textured)
                                    bindings = PrepareSurfaceBindings(*frame.Assets(), *shader, *bindings, pass);
                                for (auto image : bindings->Images)
                                    use({graph.ImportTexture("VFX shadow material", image), GraphAccess::SampledRead});
                                use({graph.ImportTexture("VFX shadow fallback", pass.Shadows->Directional),
                                     GraphAccess::SampledRead});
                                bool recorded = false;
                                RecordMaterialDraw(
                                    *frame.Assets(), commands, *shader, *bindings, *mesh, pass, caster, &recorded);
                                if (recorded)
                                {
                                    ++frame.Stats.DrawCalls;
                                    ++frame.View.ShadowStats.DrawCalls;
                                }
                            }
                        }
                    }
                }
                catch (const std::exception& error)
                {
                    e.Fail(error.what());
                }
                graph.GuardPipelineFailures(
                    first, [&e](const auto& error) { e.Fail(error); }, [&e] { return !e.Failure.empty(); });
            }
    }
    void ParticleRenderFeature::AddPasses(RenderExtensionPoint point, const RenderFeatureContext& context)
    {
        using namespace RenderHardware;
        auto frame = context.Frame;
        if (!frame)
            return;
        auto world = frame->World.GetVfxWorld();
        if (!world || world->Instances().empty())
            return;
        auto& graph = context.Graph;
        if ((point != RenderExtensionPoint::BeforeOpaque && point != RenderExtensionPoint::AfterTransparent) ||
            !frame->Assets())
            return;
        struct Draw
        {
            Vfx::SystemInstance*  System;
            Vfx::EmitterInstance* Emitter;
            const Vfx::Renderer*  Renderer;
            float                 Distance;
            const GpuMesh*        Mesh  = nullptr;
            uint32_t              Entry = 0, Section = 0;
            AssetID               Material;
            UUID                  Owner = 0;
        };
        std::vector<Draw> draws;
        bool              needsCollisionDepth = false;
        const auto        camera              = context.View.Scene.sceneCamera;
        const auto        projection          = frame->SceneProjection();
        auto& history = frame->Output.GetTemporalState();
        const float dt = context.View.FrameTimeDelta.GetSeconds();
        glm::vec3 velocity(0);
        if (dt > 0 && !context.View.CameraCut && history.SpriteFrame &&
            history.SpriteFrame + 1 == frame->Output.GetFrameNumber() && history.SpriteWorld == frame->World.GetIdentity())
            velocity = (camera.Position - history.SpriteCamera) / dt;
        if (point == RenderExtensionPoint::AfterTransparent)
        {
            history.SpriteFrame = frame->Output.GetFrameNumber();
            history.SpriteWorld = frame->World.GetIdentity();
            history.SpriteCamera = camera.Position;
        }
        Frustum frustum(projection * camera.viewMatrix);
        for (const auto& [id, instance] : world->Instances())
            for (auto& e : instance->Emitters())
            {
                if (context.View.HiddenHierarchy.count(id) || context.View.HidesPart(id, SortPart::Particle) ||
                    !e.Failure.empty())
                    continue;
                if (context.View.ParticlePick && context.View.ParticlePick->Emitter != &e)
                    continue;
                // Collision uses the previous frame, even on the first tick of a delayed burst.
                if (point == RenderExtensionPoint::AfterTransparent &&
                    e.Compiled->Settings.Target == Vfx::SimTarget::GPU)
                    for (const auto& [stage, program] : e.Compiled->Programs)
                        needsCollisionDepth |= Vfx::UsesDepthCollision(program);
                if (e.HiddenByDistance || !Vfx::GpuEmitter::CanDraw(e))
                    continue;
                const auto& settings = e.Compiled->Settings;
                const auto  bounds   = instance->ParticleBounds(e);
                if (bounds.IsValid() && !frustum.Intersects(bounds) &&
                    std::none_of(settings.Renderers.begin(), settings.Renderers.end(), [](const auto& r) {
                        return r.Kind == Vfx::RendererKind::Sprite && r.StretchMode == Vfx::Renderer::Stretch::Velocity;
                    }))
                    continue;
                const auto  centre   = bounds.IsValid() ? bounds.Center() : glm::vec3(instance->OwnerTransform()[3]);
                if (context.View.ParticlePick)
                    context.View.ParticlePick->Centre = centre;
                const float distance = point == RenderExtensionPoint::AfterTransparent ?
                                           context.View.Sorting.Distance(centre - camera.Position) :
                                           glm::distance(camera.Position, centre);
                for (const auto& renderer : settings.Renderers)
                {
                    if (renderer.Kind == Vfx::RendererKind::Sprite)
                    {
                        if (point == RenderExtensionPoint::AfterTransparent)
                            draws.push_back({instance.get(),
                                             &e,
                                             &renderer,
                                             distance,
                                             nullptr,
                                             0,
                                             0,
                                             instance->MaterialFor(renderer.Material),
                                             id});
                    }

                    else if (renderer.Kind == Vfx::RendererKind::Mesh)
                        for (uint32_t entry = 0; entry < renderer.Meshes.size(); ++entry)
                        {
                            const auto& item = renderer.Meshes[entry];
                            auto        mesh = frame->GetMesh(item.Mesh);
                            if (!mesh)
                                continue;
                            for (uint32_t section = 0; section < mesh->Sections.size(); ++section)
                            {
                                const auto material =
                                    instance->MaterialFor(MeshMaterial(renderer, entry, *mesh, section));
                                auto bindings = frame->GetBindings(material, false);
                                if (!bindings || IsTransparentMaterial(bindings->Render.AlphaMode) !=
                                                     (point == RenderExtensionPoint::AfterTransparent))
                                    continue;
                                draws.push_back(
                                    {instance.get(), &e, &renderer, distance, mesh, entry, section, material, id});
                            }
                        }
                }
            }
        for (const auto& ribbon : context.View.Ribbons)
        {
            const auto& draw = ribbon.Draw;
            if (!ribbon.Particle || (draw.HasWorldBounds && !frustum.Intersects(draw.WorldBounds)))
                continue;
            auto* instance = world->Find(draw.EntityID);
            auto [i, j]    = *ribbon.Particle;
            if (!instance || i >= instance->Emitters().size())
                continue;
            auto&       emitter   = instance->Emitters()[i];
            const auto& renderers = emitter.Compiled->Settings.Renderers;
            if (j >= renderers.size() || renderers[j].Kind != Vfx::RendererKind::Ribbon ||
                !Vfx::GpuEmitter::CanDraw(emitter))
                continue;
            auto bindings = frame->GetBindings(draw.Material, false);
            if (!bindings ||
                IsTransparentMaterial(bindings->Render.AlphaMode) != (point == RenderExtensionPoint::AfterTransparent))
                continue;
            if (context.View.HiddenHierarchy.count(draw.EntityID) ||
                context.View.HidesPart(draw.EntityID, SortPart::Particle) ||
                (context.View.ParticlePick && context.View.ParticlePick->Emitter != &emitter))
                continue;
            const auto centre =
                draw.HasWorldBounds ? draw.WorldBounds.Center() : glm::vec3(instance->OwnerTransform()[3]);
            const float distance = context.View.Sorting.Distance(centre - camera.Position);
            draws.push_back({instance, &emitter, &renderers[j], distance, nullptr, 0, 0, draw.Material, draw.EntityID});
        }
        if (draws.empty() && !needsCollisionDepth)
            return;
        std::stable_sort(draws.begin(), draws.end(), [&](const Draw& a, const Draw& b) {
            if (point == RenderExtensionPoint::AfterTransparent && context.View.Sorting.Active())
                return context.View.Sorting.Before(
                    {a.Owner, SortPart::Particle}, a.Distance, {b.Owner, SortPart::Particle}, b.Distance);
            return a.Distance > b.Distance;
        });
        const bool needsSoftDepth = std::any_of(
            draws.begin(), draws.end(), [](const auto& draw) { return draw.Renderer->DepthFadeDistance > 0; });
        const bool halfSprites =
            frame->View.HalfResolutionEffects && std::any_of(draws.begin(), draws.end(), [](const Draw& draw) {
                return draw.Renderer->Kind == Vfx::RendererKind::Sprite;
            });
        GraphTexture depth = uint32_t(-1);
        if (needsSoftDepth || needsCollisionDepth || halfSprites)
        {
            auto sourceDepth = graph.ImportTexture("VFX scene depth", frame->Output.GetDepth());
            if (frame->Samples > 1 && !frame->MSAAResolved)
            {
                auto msDepth = frame->MSDepth;
                graph.AddPass(
                    "VFX resolve scene depth",
                    {{msDepth, GraphAccess::DepthReadWrite}, {sourceDepth, GraphAccess::DepthWrite}},
                    [msDepth, sourceDepth](auto& c) {
                        RenderingDesc resolve;
                        resolve.Depth.Target        = c.Texture(msDepth);
                        resolve.Depth.Load          = LoadOp::Load;
                        resolve.Depth.Store         = StoreOp::Store;
                        resolve.Depth.ResolveTarget = c.Texture(sourceDepth);
                        c.Commands.BeginRendering(resolve);
                        c.Commands.EndRendering();
                    },
                    false,
                    GraphPassKind::Graphics,
                    RenderGraph::Recording::Parallel);
            }
            auto desc  = frame->Output.GetDepth()->GetDesc();
            desc.Usage = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::CopyDestination;
            Vfx::CollisionDepthSnapshot temporary;
            const bool saveDepth = frame->View.SaveParticleDepth.value_or(!frame->View.ReadOnlyParticles);
            if (saveDepth && !world->Depth)
                world->Depth = std::make_shared<Vfx::CollisionDepthSnapshot>();
            auto& snapshot = saveDepth ? *world->Depth : temporary;
            if (!snapshot.Texture || snapshot.Texture->GetDesc().Width != desc.Width ||
                snapshot.Texture->GetDesc().Height != desc.Height ||
                snapshot.Texture->GetDesc().PixelFormat != desc.PixelFormat)
                snapshot.Texture = frame->GetDevice()->CreateTexture(desc);
            snapshot.ViewProjection        = projection * camera.viewMatrix;
            snapshot.InverseViewProjection = glm::inverse(snapshot.ViewProjection);
            depth                          = graph.ImportTexture("VFX soft particle depth", snapshot.Texture);
            graph.AddPass(
                "VFX depth snapshot",
                GraphPassKind::Transfer,
                {{sourceDepth, GraphAccess::TransferRead}, {depth, GraphAccess::TransferWrite}},
                [sourceDepth, depth](auto& c) { c.Commands.CopyTexture(c.Texture(sourceDepth), {}, c.Texture(depth)); },
                true,
                RenderGraph::Recording::Parallel);
        }
        else if (!draws.empty())
        {
            // The shader layout always binds depth; zero fade never samples it.
            if (!m_EmptyDepth)
            {
                TextureDesc empty;
                empty.PixelFormat = Format::Depth32Float;
                empty.Usage       = RenderHardware::TextureUsage::Sampled;
                m_EmptyDepth      = frame->GetDevice()->CreateTexture(empty);
            }
            depth = graph.ImportTexture("VFX unused soft particle depth", m_EmptyDepth);
        }
        if (draws.empty())
            return;
        bool workingHDR = frame->PostProcessHDR;
        const auto                halfExtent = (frame->View.Viewport + 1u) / 2u;
        constexpr auto            invalid    = GraphTexture(-1);
        GraphTexture              halfDepth = invalid, halfColor = invalid, halfMasks = invalid;
        bool                      halfHDR = true;
        std::shared_ptr<FogState> halfFog;
        const auto                sceneColor = [&](bool hdr) {
            if (frame->Samples > 1 && !frame->MSAAResolved)
                return hdr ? frame->MSHDR : frame->MSColors[0];
            return hdr ? graph.ImportTexture("SceneHDR", frame->Output.GetHDR()) :
                         graph.ImportTexture("SceneColor0", frame->Output.GetColors()[0]);
        };
        const auto convert = [&](bool inverse) {
            const auto source = sceneColor(!inverse);
            const auto target = sceneColor(inverse);
            const auto pass   = graph.AddPass(
                "VFX color conversion",
                {{source, GraphAccess::SampledRead}, {target, GraphAccess::ColorWrite}},
                [frame, inverse](auto& c) {
                    const auto post = frame->View.GetPostProcessSettings();
                    frame->Services.GetToneMapping().Record(
                        c.Device,
                        c.Commands,
                        inverse ? frame->Colors()[0] : frame->HDR(),
                        inverse ? std::vector<Handle<RenderHardware::Texture>> {frame->HDR()} : frame->Colors(),
                        post.Exposure,
                        inverse,
                        post.ToneMapping,
                        post.ColorGrading,
                        post.ColorGrading.LUT.IsValid() ? frame->Assets()->GetTextureResource(post.ColorGrading.LUT) :
                                                          Handle<RenderHardware::Texture> {},
                        frame->View.GPUExposure);
                });
            if (pass)
                graph.OrderAfter(pass, pass - 1);
        };
        const auto flushHalf = [&] {
            if (halfColor == invalid)
                return;
            if (workingHDR != halfHDR)
                convert(halfHDR);
            AddHalfResolutionParticleComposite(graph, *frame, depth, halfColor, halfMasks, sceneColor(halfHDR));
            if (!halfHDR)
                convert(true);
            if (!frame->DeferToneMapping && frame->View.EffectiveAA != AntiAliasing::TAA)
                convert(false);
            frame->PostProcessHDR = workingHDR = true;
            halfColor = halfMasks = invalid;
        };
        const auto halfAttachment = [&](const char* name, Format format) {
            TextureDesc desc;
            desc.Width       = halfExtent.x;
            desc.Height      = halfExtent.y;
            desc.PixelFormat = format;
            desc.Usage       = RenderHardware::TextureUsage::RenderTarget | RenderHardware::TextureUsage::Sampled;
            return graph.CreateTexture(name, desc);
        };
        std::map<std::pair<Vfx::EmitterInstance*, const Vfx::Renderer*>, Handle<RenderHardware::Buffer>>      sorted;
        std::array<std::optional<ParticleLightingVolume>, 2> lightingVolumes;
        size_t                                               cursor    = 0;
        const auto&                                          view      = context.View;
        const auto&                                          materials = view.MaterialOrder;
        const bool                                           orderedBillboards =
            DrawMaterials && std::any_of(materials.begin(), materials.end(), [&](const auto& item) {
                if (item.UI || item.Text || IsTransparentMaterial(item.Render.AlphaMode))
                    return false;
                return view.InSortedPass(item);
            });
        if (DrawMaterials)
            while (cursor < materials.size() && !view.InSortedPass(materials[cursor]))
                ++cursor;
        for (const auto& draw : draws)
        {
            if (DrawMaterials)
            {
                const auto start = cursor;
                while (cursor < materials.size() && !view.Sorting.Before({draw.Owner, SortPart::Particle},
                                                                         draw.Distance,
                                                                         view.SortingOwner(materials[cursor]),
                                                                         materials[cursor].DistanceSquared))
                    ++cursor;
                if (cursor != start)
                {
                    flushHalf();
                    DrawMaterials(start, cursor);
                    workingHDR = frame->PostProcessHDR;
                }
            }
            auto& emitter = *draw.Emitter;
            if (!emitter.Failure.empty())
                continue;
            auto first = graph.PassCount();
            try
            {
                const auto& r        = *draw.Renderer;
                auto        bindings = frame->GetBindings(draw.Material, false);
                if (!bindings)
                    continue;
                auto       shader = frame->GetShader(draw.Material, bindings->Shader);
                const bool ribbon = r.Kind == Vfx::RendererKind::Ribbon;
                const bool       volumeLighting = UsesParticleLightingVolume(r, *bindings);
                const bool       receiveShadows = bindings->Render.ReceiveShadows && r.ReceiveShadows;
                MaterialPassData pass;
                if (!shader || !PrepareParticleShader(*shader, r.Kind, pass, volumeLighting))
                    continue;
                auto textured        = BindPictures(*draw.System, *shader, bindings);
                pass.MaterialMipBias = frame->MaterialMipBias;
                bindings             = PrepareSurfaceBindings(*frame->Assets(), *shader, *bindings, pass);
                if (!pass.MaterialGroup)
                    continue;
                if (frame->Assets()->IsStreamingTextures() && !bindings->Textures.empty())
                {
                    // The visible emitter bounds cover all sprites, including GPU particles without a CPU copy.
                    const auto  bounds = draw.System->ParticleBounds(emitter);
                    const float scale = std::abs(projection[1][1]) * float(frame->View.Viewport.y) *
                                        std::exp2(-frame->MaterialMipBias);
                    const float pixels = ProjectedMeshScreenSize(bounds, projection * camera.viewMatrix, scale);
                    const float grid = r.Kind == Vfx::RendererKind::Sprite ? float(std::max(r.Columns, r.Rows)) : 1.f;
                    frame->Assets()->WantMaterialTextures(*bindings, pixels * grid, draw.Mesh ? draw.Mesh->UvSpan : 1.f);
                }
                const bool materialHDR = shader->OutputSpace == ShaderOutputSpace::LinearHDR || frame->Fog;
                // The picker applies mask coverage after sampling, in the original camera projection.
                pass.PickParticle  = view.ParticlePick != nullptr;
                pass.OrderedSprite = orderedBillboards && r.Kind == Vfx::RendererKind::Sprite && !pass.PickParticle;
                pass.MaskInteraction =
                    pass.PickParticle ? 0 : view.Sorting.Get({draw.Owner, SortPart::Particle}).Interaction;
                const bool half = !pass.PickParticle && !pass.MaskInteraction && halfSprites &&
                                  r.Kind == Vfx::RendererKind::Sprite &&
                                  IsTransparentMaterial(bindings->Render.AlphaMode);
                if (halfColor != invalid && (!half || halfHDR != materialHDR))
                {
                    flushHalf();
                    first = graph.PassCount();
                }
                if (half && halfDepth == invalid)
                {
                    halfDepth = AddHalfResolutionEffectDepth(graph, *frame, depth);
                    halfFog   = MakeHalfResolutionParticleFog(graph, *frame, halfExtent);
                    first     = graph.PassCount();
                }
                if (half && halfColor == invalid)
                {
                    halfHDR   = materialHDR;
                    halfColor = halfAttachment("Half-resolution VFX color and coverage", Format::RGBA16Float);
                    if (frame->TemporalMasks != invalid)
                        halfMasks = halfAttachment("Half-resolution VFX temporal masks", Format::RG8Unorm);
                    std::vector<GraphUse> clear {{halfColor, GraphAccess::ColorWrite}};
                    if (frame->TemporalMasks != invalid)
                        clear.push_back({halfMasks, GraphAccess::ColorWrite});
                    graph.AddPass(
                        "Clear half-resolution VFX layer", std::move(clear), [halfColor, halfMasks, invalid](auto& c) {
                            RenderingDesc target;
                            target.Colors.push_back({c.Texture(halfColor), {}, LoadOp::Clear});
                            if (halfMasks != invalid)
                                target.Colors.push_back({c.Texture(halfMasks), {}, LoadOp::Clear});
                            c.Commands.BeginRendering(target);
                            c.Commands.EndRendering();
                        });
                    first = graph.PassCount();
                }
                auto                   gpu = draw.Emitter->GPU.get();
                ParticleSpriteUniforms uniforms;
                uniforms.Owner             = draw.System->OwnerTransform();
                uniforms.View              = camera.viewMatrix;
                uniforms.Projection        = projection;
                uniforms.InverseView       = glm::inverse(camera.viewMatrix);
                uniforms.InverseProjection = glm::inverse(projection);
                const auto offset          = [&](const char* binding) {
                    auto name = r.Bindings.at(binding);
                    for (const auto& a : draw.Emitter->Compiled->Attributes)
                        if (a.Name == name)
                            return a.Offset;
                    throw std::invalid_argument("Particle renderer binding has no attribute: " + name);
                };
                if (!ribbon)
                    uniforms.Attributes0 = {offset("Position"),
                                            offset("Color"),
                                            offset(draw.Mesh ? "Scale" : "SpriteSize"),
                                            offset(draw.Mesh ? "MeshOrientation" : "SpriteRotation")};
                if (!ribbon)
                    uniforms.Attributes1 = {offset("Velocity"),
                                            draw.Mesh ? 0 : offset("SubImageIndex"),
                                            offset("DynamicMaterialParameter"),
                                            draw.Emitter->Compiled->Settings.Capacity};
                if (draw.Mesh)
                {
                    uniforms.MeshScale  = glm::vec4(r.Meshes[draw.Entry].Scale, 0);
                    uniforms.MeshPivot  = glm::vec4(r.Meshes[draw.Entry].PivotOffset, 0);
                    uniforms.LockedAxis = glm::vec4(r.LockedAxis, float(r.LockedAxisEnable));
                }
                uniforms.Lighting = {float(r.NormalMode),
                                     r.Curvature,
                                     float(r.Lighting == Vfx::LightingEvaluation::PerVertex),
                                     r.Kind == Vfx::RendererKind::Sprite &&
                                             r.NormalMode == Vfx::LightingNormal::ParticleNormal ?
                                         float(offset("Normal")) :
                                         0.f};
                if (!ribbon && r.Bindings.count("DirectionalTransmittance") &&
                    !r.Bindings.at("DirectionalTransmittance").empty())
                    uniforms.SmokeShadow.x = float(offset("DirectionalTransmittance"));
                if (half)
                {
                    uniforms.SmokeShadow.y = float(halfExtent.x);
                    uniforms.SmokeShadow.z = float(halfExtent.y);
                }
                if (r.Kind == Vfx::RendererKind::Sprite && r.StretchMode == Vfx::Renderer::Stretch::Velocity)
                {
                    uniforms.Stretch = {r.SpeedScale, r.LengthScale, r.MaxLength, 1};
                    uniforms.CameraVelocity = glm::vec4(velocity * r.CameraScale, 0);
                }
                if (r.Kind == Vfx::RendererKind::Sprite && context.View.Picture.SnapParticles)
                {
                    const auto pixels         = half ? halfExtent : context.View.Viewport;
                    uniforms.CameraVelocity.w = float(pixels.x);
                    uniforms.SmokeShadow.w    = float(pixels.y);
                }
                uniforms.PivotGrid = {r.Pivot.x, r.Pivot.y, float(r.Columns), float(r.Rows)};
                uniforms.Facing =
                    glm::vec4(r.FacingVector, float(bindings->Render.AlphaMode == MaterialAlphaMode::Premultiplied));
                uniforms.Alignment = glm::vec4(r.AlignmentVector, 0);
                uniforms.Options   = {float(r.FacingMode),
                                      r.DepthFadeDistance,
                                      float(r.FrameBlending),
                                      float(draw.Emitter->Compiled->Settings.SimulationSpace == Vfx::Space::Local)};
                EngineFrameUniforms ef =
                    context.View.LightingUniforms.value_or(MakeLightingUniforms(context.View.Scene));
                frame->ApplyTemporalUniforms(ef);
                ef.View                = camera.viewMatrix;
                ef.Projection          = projection;
                ef.ViewProjection      = projection * camera.viewMatrix;
                ef.InverseView         = uniforms.InverseView;
                ef.InverseProjection   = uniforms.InverseProjection;
                ef.CameraPosition      = glm::vec4(camera.Position, 1);
                ef.Time                = context.View.Time;
                if (frame->AmbientOcclusion && context.View.Environment.AmbientOcclusion.BentNormals)
                {
                    const auto extent = half ? halfExtent : context.View.Viewport;
                    ef.Padding[0] = 1.f / extent.x;
                    ef.Padding[1] = 1.f / extent.y;
                }
                ef.LightingInfo.y      = context.View.GetPostProcessSettings().Exposure;
                float environmentAngle = glm::radians(context.View.Environment.Rotation);
                ef.EnvironmentInfo     = {context.View.Environment.DiffuseIntensity,
                                          context.View.Environment.SpecularIntensity,
                                          std::cos(environmentAngle),
                                          std::sin(environmentAngle)};
                if (view.SortingColours)
                {
                    auto hash = uint32_t(view.Sorting.Get({draw.Owner, SortPart::Particle}).Layer + 1) * 2654435761u;
                    hash ^= hash >> 16;
                    ef.DebugView = 8;
                    ef.DirectionalRadiance =
                        glm::vec4(float(hash & 255u), float((hash >> 8) & 255u), float((hash >> 16) & 255u), 255.f) /
                        255.f;
                }
                EngineObjectUniforms object;
                if (r.Kind == Vfx::RendererKind::Sprite && !pass.PickParticle)
                {
                    const auto receiver = view.ParticleReceivers.find(draw.Owner);
                    if (receiver != view.ParticleReceivers.end() && receiver->second.Slot)
                    {
                        const auto& plane = receiver->second;
                        object.NormalMatrix[3].x =
                            -float((plane.Slot << 6) | (plane.Lighting == SpriteLighting::Plane ? 2u : 1u));
                    }
                }
                object.MaterialRender = {float(bindings->Render.AlphaMode),
                                         bindings->Render.AlphaCutoff,
                                         float(bindings->Render.DoubleSided),
                                         receiveShadows ? 0.f : 1.f};
                const auto upload     = [&](const void* data, size_t bytes) {
                    return gpu->UploadUniform(graph, data, bytes);
                };
                pass.MaterialParameters = frame->View.MaterialParameters;
                pass.Fog                = half ? halfFog : frame->Fog;
                pass.ClusterLights      = frame->ClusterLights;
                pass.ProbeList = frame->View.ProbeList;
                pass.VolumeList = frame->View.VolumeList;
                pass.VolumeTextures = frame->View.VolumeTextures;
                pass.ProbeAtlas = frame->View.ProbeAtlas;
                pass.DebugName = "VFX/" + draw.System->Asset()->assetID.ToString() + "/" +
                                 emitter.Compiled->Settings.Name + "/Renderer/" + r.Guid;
                if (frame->View.GPUExposure)
                {
                    pass.Frame = frame->GetDevice()->CreateBuffer(
                        {sizeof(ef), ExposureUniformUsage(frame->View), MemoryUsage::Upload});
                    pass.Frame->Write(0, &ef, sizeof(ef));
                }
                else
                    pass.Frame = upload(&ef, sizeof(ef));
                pass.Object    = upload(&object, sizeof(object));
                auto sprite    = upload(&uniforms, sizeof(uniforms));
                pass.Render    = bindings->Render;
                auto& indices  = sorted[{draw.Emitter, &r}];
                if (!indices && !ribbon)
                    indices = gpu->SortForView(graph,
                                               *draw.Emitter,
                                               r,
                                               camera.viewMatrix,
                                               draw.System->OwnerTransform(),
                                               IsTransparentMaterial(bindings->Render.AlphaMode));
                pass.IndirectArguments = gpu->DrawArgs;
                pass.Section           = draw.Section;
                auto drawIndices = indices;
                if (draw.Mesh)
                {
                    auto bin = gpu->BinMesh(graph, r, draw.Entry, draw.Mesh->Sections, indices);
                    drawIndices = bin.Indices;
                    pass.IndirectArguments = bin.Arguments;
                    pass.IndirectOffset    = draw.Section * 20;
                }
                auto attributes = gpu->Attributes;
                if (ribbon)
                {
                    auto data =
                        gpu->BuildRibbon(graph, *draw.Emitter, r, camera.viewMatrix, draw.System->OwnerTransform());
                    attributes             = data.Vertices;
                    pass.IndirectArguments = data.Arguments;
                    drawIndices            = gpu->Alive;
                }
                pass.Environment        = frame->GetMaterialEnvironment();
                pass.EnvironmentSampler = frame->Services.GetMaterialEnvironmentSampler();
                pass.AreaLighting       = frame->View.AreaLighting;
                pass.Samples            = frame->Samples;
                pass.Shadows            = context.View.Shadows;
                pass.ColorFormats.clear();
                const bool previousHDR = workingHDR;
                pass.WriteTemporalMasks         = frame->TemporalMasks != invalid;
                auto uses = half ? std::vector<GraphUse> {{halfDepth, GraphAccess::DepthReadWrite},
                                                          {halfColor, GraphAccess::ColorReadWrite}} :
                                   context.Target;
                if (half)
                    ConfigureHalfResolutionParticle(pass);
                else
                    for (const auto& color : frame->Output.Target(LoadOp::Load, materialHDR).Colors)
                        pass.ColorFormats.push_back(color.Target->GetDesc().PixelFormat);
                if (pass.WriteTemporalMasks)
                    pass.ColorFormats.push_back(Format::RG8Unorm);
                const auto use  = [&](GraphUse entry) {
                    auto at = std::find_if(uses.begin(), uses.end(), [&](const auto& existing) {
                        return existing.IsBuffer == entry.IsBuffer && existing.Texture == entry.Texture;
                    });
                    if (at == uses.end())
                        uses.push_back(entry);
                    else if (entry.Access == GraphAccess::ColorReadWrite || entry.Access == GraphAccess::DepthReadWrite)
                        at->Access = entry.Access;
                };

                if (pass.WriteTemporalMasks)
                    use({half ? halfMasks : frame->TemporalMasks, GraphAccess::ColorReadWrite});
                if (!half)
                    use({sceneColor(true), GraphAccess::ColorReadWrite});
                use({graph.ImportBuffer("VFX attributes", attributes), GraphAccess::StorageRead});
                if (pass.ClusterLights)
                    use({graph.ImportBuffer("Cluster light lists", pass.ClusterLights), GraphAccess::StorageRead});
                for (auto u : {pass.Frame, pass.Object, sprite})
                    use({graph.ImportBuffer("VFX render uniform", u), GraphAccess::UniformRead});
                use({graph.ImportBuffer("VFX draw indices", drawIndices), GraphAccess::StorageRead});
                use({graph.ImportBuffer("VFX draw indirect", pass.IndirectArguments), GraphAccess::IndirectRead});
                if (draw.Mesh)
                {
                    use({graph.ImportBuffer("VFX mesh vertices", draw.Mesh->Vertices), GraphAccess::VertexRead});
                    use({graph.ImportBuffer("VFX mesh indices", draw.Mesh->Indices), GraphAccess::IndexRead});
                }
                if (pass.AreaLighting && !frame->View.Scene.areaLights.empty())
                    for (const auto& image : AreaLightImages(*pass.AreaLighting))
                        use({graph.ImportTexture("VFX area lighting", image), GraphAccess::SampledRead});
                if (pass.Shadows)
                {
                    use({graph.ImportTexture("VFX spot shadows", pass.Shadows->Spots), GraphAccess::SampledRead});
                    use({graph.ImportTexture("VFX spot cookies", pass.Shadows->Cookies), GraphAccess::SampledRead});
                    use({graph.ImportTexture("VFX directional shadows", pass.Shadows->Directional),
                         GraphAccess::SampledRead});
                    for (const auto& image : pass.Shadows->Points)
                        use({graph.ImportTexture("VFX point shadows", image), GraphAccess::SampledRead});
                }
                if (frame->Fog)
                    use({graph.ImportTexture("Fog integrated scattering transmittance", frame->Fog->Integrated),
                         GraphAccess::SampledRead});
                std::optional<ParticleLightingVolume> lightingVolume;
                if (volumeLighting)
                {
                    auto& sharedVolume = lightingVolumes[receiveShadows];
                    if (!sharedVolume)
                        sharedVolume = BuildParticleLightingVolume(graph, *frame, receiveShadows);
                    lightingVolume = sharedVolume;
                    for (auto id : lightingVolume->Textures)
                        use({id, GraphAccess::SampledRead});
                }
                use({depth, GraphAccess::SampledRead});
                if (ef.Padding[0] > 0 && frame->AmbientOcclusion)
                {
                    pass.AmbientOcclusion = frame->AmbientOcclusion;
                    use({graph.ImportTexture("GTAO filtered", pass.AmbientOcclusion), GraphAccess::SampledRead});
                }
                for (auto image : bindings->Images)
                    use({graph.ImportTexture("VFX material texture", image), GraphAccess::SampledRead});
                for (auto image : pass.Environment)
                    if (image)
                        use({graph.ImportTexture("VFX environment", image), GraphAccess::SampledRead});
                if (pass.MaskInteraction)
                    for (const auto& mask : view.SpriteMasks)
                        if (mask.Sprite.Texture && mask.Applies(view.Sorting, {draw.Owner, SortPart::Particle}))
                            use({graph.ImportTexture("SpriteMask", mask.Sprite.Texture->GetResource()),
                                 GraphAccess::SampledRead});
                auto a = attributes, al = drawIndices;
                auto sampler = frame->GetDevice()->CreateSampler({Filter::Nearest,
                                                                  Filter::Nearest,
                                                                  Filter::Nearest,
                                                                  AddressMode::ClampToEdge,
                                                                  AddressMode::ClampToEdge});
                const auto drawPass = graph.AddPass(std::string(ribbon    ? "VFX ribbon " :
                                                                draw.Mesh ? "VFX mesh " :
                                                                            "VFX sprite ") +
                                                        draw.Emitter->Compiled->Settings.Name,
                                                    std::move(uses),
                                                    {});
                PreparedGraphicsCommands::PrepareInOrder(
                    graph,
                    drawPass,
                    [frame,
                     owner   = draw.Owner,
                     emitter = draw.Emitter,
                     mesh    = draw.Mesh,
                     shader,
                     bindings,
                     textured,
                     pass,
                     sprite,
                     a,
                     al,
                     sampler,
                     depth,
                     half,
                     halfDepth,
                     halfColor,
                     halfMasks,
                     lightingVolume,
                     materialHDR,
                     previousHDR](auto& c) mutable {
                        BindGroupDesc group;
                        group.Layout  = pass.VertexLayout;
                        group.Entries = {{0, a, 0, a->GetDesc().Bytes},
                                         {1, al, 0, al->GetDesc().Bytes},
                                         {2, sprite, 0, sizeof(ParticleSpriteUniforms)}};
                        BindGroupEntry sceneDepth;
                        sceneDepth.Slot            = 3;
                        sceneDepth.TextureResource = c.Texture(depth);
                        sceneDepth.SamplerResource = sampler;
                        group.Entries.push_back(sceneDepth);
                        if (lightingVolume)
                            for (uint32_t i = 0; i < lightingVolume->Textures.size(); ++i)
                                group.Entries.push_back(
                                    {i + 4, {}, 0, 0, c.Texture(lightingVolume->Textures[i]), lightingVolume->Sampler});
                        pass.VertexGroup = c.Device.CreateBindGroup(group);
                        PatchFrameExposure(*frame, c.Commands, pass.Frame);
                        const auto post = frame->View.GetPostProcessSettings();
                        const auto tone = [&](bool inverse) {
                            KANS_FRAME_STAT(c.Commands.SetDrawCategory(DrawCategory::Post);)
                            frame->Services.GetToneMapping().Record(
                                c.Device,
                                c.Commands,
                                inverse ? frame->Colors()[0] : frame->HDR(),
                                inverse ? std::vector<Handle<RenderHardware::Texture>> {frame->HDR()} : frame->Colors(),
                                post.Exposure,
                                inverse,
                                post.ToneMapping,
                                post.ColorGrading,
                                post.ColorGrading.LUT.IsValid() ?
                                    frame->Assets()->GetTextureResource(post.ColorGrading.LUT) :
                                    Handle<RenderHardware::Texture> {},
                                frame->View.GPUExposure);
                        };
                        if (half)
                        {
                            RenderingDesc target;
                            target.Colors.push_back({c.Texture(halfColor), {}, LoadOp::Load});
                            if (pass.WriteTemporalMasks)
                                target.Colors.push_back({c.Texture(halfMasks), {}, LoadOp::Load});
                            target.Depth = {c.Texture(halfDepth), {}, LoadOp::Load};
                            c.Commands.BeginRendering(target);
                        }
                        else
                        {
                            const bool inputHDR = frame->Samples > 1 ? frame->PostProcessHDR : previousHDR;
                            if (!inputHDR)
                                tone(true);
                            if (!materialHDR)
                                tone(false);
                            const auto target = frame->MaterialTarget(LoadOp::Load, materialHDR);
                            c.Commands.BeginRendering(target);
                            if (pass.MaskInteraction)
                            {
                                c.Commands.SetScissor({0, 0, frame->View.Viewport.x, frame->View.Viewport.y});
                                frame->Services.GetSpriteBatch().WriteMask(
                                    c.Commands,
                                    target,
                                    frame->View,
                                    {owner, SortPart::Particle},
                                    frame->SceneProjection() * frame->View.Scene.sceneCamera.viewMatrix);
                            }
                        }
                        KANS_FRAME_STAT(c.Commands.SetDrawCategory(IsTransparentMaterial(pass.Render.AlphaMode) ?
                                                                       DrawCategory::Transparent :
                                                                       DrawCategory::Opaque);)
                        GpuMesh empty;
                        bool    recorded = false;
                        try
                        {
                            RecordMaterialDraw(*frame->Assets(),
                                               c.Commands,
                                               *shader,
                                               *bindings,
                                               mesh ? *mesh : empty,
                                               pass,
                                               nullptr,
                                               &recorded);
                        }
                        catch (const std::exception& error)
                        {
                            // Pipeline creation precedes all draw commands. Keep the HDR conversions
                            // and close rendering so later passes see the expected color representation.
                            emitter->Fail(error.what());
                        }
                        c.Commands.EndRendering();
                        if (!half)
                        {
                            if (!materialHDR)
                                tone(true);
                            frame->PostProcessHDR = true;
                            if (!frame->DeferToneMapping && frame->View.EffectiveAA != AntiAliasing::TAA)
                                tone(false);
                        }
                        if (recorded)
                        {
                            ++frame->Stats.DrawCalls;
                            ++frame->Stats.ParticleDraws;
                        }
                    });
                graph.GuardPipelineFailures(
                    first,
                    [&emitter](const auto& error) { emitter.Fail(error); },
                    [&emitter] { return !emitter.Failure.empty(); });
                if (!half)
                    frame->PostProcessHDR = workingHDR = true;
            }
            catch (const std::exception& error)
            {
                emitter.Fail(error.what());
                graph.GuardPipelineFailures(
                    first,
                    [&emitter](const auto& message) { emitter.Fail(message); },
                    [&emitter] { return !emitter.Failure.empty(); });
            }
        }
        flushHalf();
    }
} // namespace Kans
