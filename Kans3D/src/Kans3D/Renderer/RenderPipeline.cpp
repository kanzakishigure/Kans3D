#include "kspch.h"
#include "RenderPipeline.h"
#include <map>
#include <stdexcept>
#include <unordered_set>
#include "Kans3D/Renderer/2D/SpriteBatch.h"
#include "Kans3D/Renderer/2D/TextRenderer.h"
#include "Kans3D/Renderer/2D/UIRenderer.h"
#include "Kans3D/Renderer/Features/DebugDrawFeature.h"
#include "Kans3D/Renderer/Graph/PreparedGraphicsCommands.h"
#include "Kans3D/Renderer/Lighting/AreaLights.h"
#include "Kans3D/Renderer/Lighting/ClusterLights.h"
#include "Kans3D/Renderer/Lighting/ShadowMaps.h"
#include "Kans3D/Renderer/Passes/AutoExposurePass.h"
#include "Kans3D/Renderer/Passes/ExposureBinding.h"
#include "Kans3D/Renderer/Shading/Library/InternalShader.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFamily.h"
#include "Kans3D/VFX/VfxWorld.h"
#include "Camera/CameraWork.h"
#include "Features/ParticleRenderFeature.h"
#include "Passes/Fsr3Upscaler.h"
#include "RayTracing/RayVariants.h"
#include "RenderFrame.h"
#include "Shading/Material/MaterialPass.h"
#include "Passes/Temporal.h"

#include "RayTracing/PathTracer.inl"

namespace Kans
{
    namespace
    {
        std::map<std::string, RenderPipelineRegistry::Factory>& Factories()
        {
            static std::map<std::string, RenderPipelineRegistry::Factory> factories {
                {"Forward", [] { return std::make_unique<ForwardPipeline>(); }}};
            return factories;
        }
    } // namespace
    void RenderPipelineRegistry::Register(std::string name, Factory factory)
    {
        if (name.empty() || !factory)
            throw std::invalid_argument("RenderPipeline: invalid registration");
        if (!Factories().emplace(std::move(name), std::move(factory)).second)
            throw std::invalid_argument("RenderPipeline: duplicate registration");
    }
    std::unique_ptr<RenderPipeline> RenderPipelineRegistry::Create(const std::string& name)
    {
        auto it = Factories().find(name);
        if (it == Factories().end())
            throw std::invalid_argument("RenderPipeline: unknown pipeline '" + name + "'");
        auto pipeline = it->second();
        if (!pipeline)
            throw std::invalid_argument("RenderPipeline: factory returned null");
        return pipeline;
    }
    static bool MixParticles(const RenderFeatureContext& context)
    {
        if (!context.View.Sorting.Active() || context.View.MaterialOrder.empty() || !context.Frame)
            return false;
        const auto* world = context.Frame->World.GetVfxWorld();
        return world && !world->Instances().empty();
    }

    template<typename Record>
    static void RecordTransparent(const RenderFeatureContext& context, Record record)
    {
        size_t cursor = 0;
        if (MixParticles(context))
        {
            ParticleRenderFeature particles;
            particles.DrawMaterials = [&](size_t first, size_t end) {
                record(first, end);
                cursor = end;
            };
            particles.AddPasses(RenderExtensionPoint::AfterTransparent, context);
        }
        if (cursor < context.View.MaterialOrder.size())
            record(cursor, context.View.MaterialOrder.size());
    }

    void RenderPipeline::Inject(RenderExtensionPoint point, const RenderFeatureContext& context)
    {
        ParticleRenderFeature particles;
        if (particles.RunsAt(point) && !(point == RenderExtensionPoint::AfterTransparent && MixParticles(context)))
            particles.AddPasses(point, context); // Contains failures per emitter.
        DebugDrawFeature debug;
        if (debug.RunsAt(point))
        {
            const auto first       = context.Graph.PassCount();
            bool       failedBuild = false;
            try
            {
                debug.AddPasses(point, context);
            }
            catch (const RenderHardware::PipelineCreationError& error)
            {
                failedBuild = true;
                RenderFeatureSet::ReportPipelineFailure(error.what());
            }
            if (context.Graph.PassCount() != first)
            {
                // DebugDrawFeature is local; keep only its failure flag alive for deferred recording.
                auto failed = std::make_shared<bool>(failedBuild);
                context.Graph.GuardPipelineFailures(
                    first,
                    [failed](const auto& error) {
                        *failed = true;
                        RenderFeatureSet::ReportPipelineFailure(error);
                    },
                    [failed] { return *failed; });
            }
        }
        if (context.View.Features)
            context.View.Features->Inject(point, context);
    }
    void ForwardPipeline::Prepare(RenderView& view)
    {
        using namespace RenderHardware;
        const auto projection =
            DeviceProjection(view.Scene.sceneCamera.camera.GetProjectionMatrix(),
                             {ClipYDirection::Down, DepthRange::ZeroToOne, FramebufferOrigin::UpperLeft});
        const Frustum frustum(projection * view.Scene.sceneCamera.viewMatrix);
        ExtractDrawLists(view, &frustum);
    }
    void ForwardPipeline::Begin(RenderGraph& graph, RenderFrame& renderer)
    {
        KANS_PROFILE_SCOPE("Forward pipeline setup");
        if (HasSpotBeams(renderer))
            renderer.Output.EnsureSampledDepth();
        const auto& view = renderer.View;
        using namespace RenderHardware;
        std::vector<GraphUse> clear;
        for (size_t i = 0; i < renderer.Output.GetColors().size(); ++i)
        {
            auto image = graph.ImportTexture("SceneColor" + std::to_string(i), renderer.Output.GetColors()[i]);
            clear.push_back(
                {image, view.EffectiveAA == AntiAliasing::TAA ? GraphAccess::ColorReadWrite : GraphAccess::ColorWrite});
            graph.ExportTexture(image);
        }
        const auto depth = graph.ImportTexture("SceneDepthStencil", renderer.Output.GetDepth());
        clear.push_back({depth, GraphAccess::DepthWrite});
        graph.ExportTexture(depth);
        if (view.EffectiveAA == AntiAliasing::TAA)
            clear.push_back({graph.ImportTexture("SceneHDR", renderer.Output.GetHDR()), GraphAccess::ColorWrite});
        if (view.CapturingProbe || (view.LinearCapture && view.EffectiveAA != AntiAliasing::TAA))
        {
            auto hdr = graph.ImportTexture("SceneHDR",renderer.Output.GetHDR());
            graph.ExportTexture(hdr);
            clear.push_back({hdr, GraphAccess::ColorWrite});
            renderer.PostProcessHDR = true;
        }
        graph.AddPass("Clear", clear, [&renderer](auto& context) {
            auto initial = renderer.SceneTarget(LoadOp::Clear);
            if (renderer.View.PreserveCameraDepth)
                initial.Depth.Load = LoadOp::Load;
            context.Commands.BeginRendering(initial);
            context.Commands.EndRendering();
            if (renderer.View.CapturingProbe ||
                (renderer.View.LinearCapture && renderer.View.EffectiveAA != AntiAliasing::TAA))
            {
                RenderingDesc hdr;
                hdr.Colors.push_back({renderer.Output.GetHDR(), {}, LoadOp::Clear});
                if (renderer.View.LinearCapture)
                    hdr.Colors.front().ClearColor = initial.Colors.front().ClearColor;
                context.Commands.BeginRendering(hdr);
                context.Commands.EndRendering();
            }
            if (renderer.View.EffectiveAA == AntiAliasing::TAA)
            {
                // The compatibility clear is display-space .02. Decode it with the same
                // exposure/tone curve used at existing display-to-HDR batch boundaries.
                // Every pixel holds the clear value, so the inverse is solved once.
                renderer.Services.GetToneMapping().RecordUniformInverse(
                    context.Device,
                    context.Commands,
                    renderer.Output.GetColors()[0],
                    renderer.Output.GetHDR(),
                    renderer.View.GetPostProcessSettings().Exposure,
                    renderer.View.GetPostProcessSettings().ToneMapping,
                    renderer.View.GetPostProcessSettings().ColorGrading,
                    renderer.View.Assets && renderer.View.GetPostProcessSettings().ColorGrading.LUT.IsValid() ?
                        renderer.View.Assets->GetTextureResource(
                            renderer.View.GetPostProcessSettings().ColorGrading.LUT) :
                        RenderHardware::Handle<RenderHardware::Texture> {},
                    renderer.View.GPUExposure);
            }
        });
        if (view.EffectiveAA == AntiAliasing::TAA)
            renderer.PostProcessHDR = true;
    }
    void ForwardPipeline::PreparePostMaterials(RenderFrame& frame)
    {
        m_PostDraws.clear();
        if (!frame.Assets())
            return;
        for (const auto& entry : frame.View.GetPostProcessSettings().Materials)
        {
            if (!entry.Enabled || !entry.Material.IsValid())
                continue;
            // Explicit per-view snapshots are used by previews and deterministic GPU fixtures.
            if (!frame.View.MaterialResources.count(entry.Material))
            {
                auto status = frame.Assets()->GetAssetManager().Request<MaterialDataAsset>(entry.Material);
                if (!status.IsReady())
                {
                    frame.Complete &= status.State != AssetLoadState::Loading;
                    continue;
                }
                const auto* material = frame.Assets()->GetMaterial(entry.Material);
                if (!material)
                    continue;
                const auto* shader = frame.Assets()->GetShader(material->Shader);
                if (!shader)
                {
                    auto state = frame.Assets()->GetAssetManager().Request<ShaderDataAsset>(material->Shader);
                    frame.Complete &= state.State != AssetLoadState::Loading;
                    continue;
                }
            }
            const auto* bindings = frame.GetBindings(entry.Material, false);
            const auto* shader   = bindings ? frame.GetShader(entry.Material, bindings->Shader) : nullptr;
            if (!bindings || !shader)
                continue;
            if (shader->Domain != ShaderDomain::PostProcess)
            {
                frame.Assets()->WarnMaterialDomain(entry.Material, true);
                continue;
            }
            bool complete = true;
            auto group    = frame.Assets()->GetMaterialGroup(*shader, *bindings, &complete);
            frame.Complete &= complete;
            if (!group)
                continue;
            m_PostDraws.push_back(
                {std::make_shared<GpuShader>(shader->Snapshot()), group, bindings->Images, entry.Material});
        }
        if (!m_PostDraws.empty())
            frame.Output.EnsureSampledDepth();
        if (std::any_of(m_PostDraws.begin(), m_PostDraws.end(), [](const auto& draw) {
                return draw.Shader->PostStage == PostProcessStage::BeforeToneMap;
            }))
            frame.DeferToneMapping = true;
    }
    void ForwardPipeline::AddPostMaterials(RenderGraph& graph, RenderFrame& frame, PostProcessStage stage)
    {
        using namespace RenderHardware;
        const bool hdr    = stage == PostProcessStage::BeforeToneMap;
        const auto append = [&](std::string name, std::vector<GraphUse> uses, RenderGraph::Record record) {
            const auto pass = graph.AddPass(std::move(name), std::move(uses), std::move(record));
            if (pass)
                graph.OrderAfter(pass, pass - 1);
        };
        GraphTexture layers = 0;
        for (const auto& draw : m_PostDraws)
        {
            if (draw.Shader->PostStage != stage)
                continue;
            const auto image  = hdr ? frame.Output.GetHDR() : frame.Output.GetColors()[0];
            const auto output = graph.ImportTexture(hdr ? "SceneHDR" : "SceneColor0", image);
            if (hdr && !frame.PostProcessHDR)
            {
                const auto display = graph.ImportTexture("Post display input", frame.Output.GetColors()[0]);
                append("Post material HDR prefill",
                       {{display, GraphAccess::SampledRead}, {output, GraphAccess::ColorWrite}},
                       [&frame](auto& c) {
                           frame.Services.GetToneMapping().Record(
                               c.Device,
                               c.Commands,
                               frame.Output.GetColors()[0],
                               {frame.Output.GetHDR()},
                               frame.View.GetPostProcessSettings().Exposure,
                               true,
                               frame.View.GetPostProcessSettings().ToneMapping,
                               frame.View.GetPostProcessSettings().ColorGrading,
                               frame.View.Assets && frame.View.GetPostProcessSettings().ColorGrading.LUT.IsValid() ?
                                   frame.View.Assets->GetTextureResource(
                                       frame.View.GetPostProcessSettings().ColorGrading.LUT) :
                                   RenderHardware::Handle<RenderHardware::Texture> {},
                               frame.View.GPUExposure);
                       });
            }
            auto desc        = image->GetDesc();
            desc.Usage       = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::CopyDestination;
            const auto input = graph.CreateTexture("Post material input", desc);
            append("Post material input copy",
                   {{output, GraphAccess::TransferRead}, {input, GraphAccess::TransferWrite}},
                   [output, input](auto& c) { c.Commands.CopyTexture(c.Texture(output), {}, c.Texture(input)); });
            const auto            depth = graph.ImportTexture("Post scene depth", frame.Output.GetDepth());
            std::vector<GraphUse> uses {{input, GraphAccess::SampledRead},
                                        {depth, GraphAccess::SampledRead},
                                        {m_CustomDepth, GraphAccess::SampledRead},
                                        {output, GraphAccess::ColorReadWrite}};
            for (const auto& resource : draw.Shader->EngineResources)
                if (resource.Binding == 15)
                {
                    if (!layers)
                        layers = BuildCustomDepthPass(graph, frame, true);
                    uses.push_back({layers, GraphAccess::SampledRead});
                }
            for (const auto& texture : draw.Images)
            {
                const auto id = graph.ImportTexture("Post material texture", texture);
                if (std::none_of(uses.begin(), uses.end(), [&](auto u) { return u.Texture == id; }))
                    uses.push_back({id, GraphAccess::SampledRead});
            }
            auto uniforms              = frame.View.LightingUniforms.value_or(MakeLightingUniforms(frame.View.Scene));
            uniforms.View              = frame.View.Scene.sceneCamera.viewMatrix;
            uniforms.Projection        = DeviceProjection(frame.View.Scene.sceneCamera.camera.GetProjectionMatrix(),
                                                          frame.GetDevice()->GetCoordinateConventions());
            uniforms.ViewProjection    = uniforms.Projection * uniforms.View;
            // TAA has already resolved SceneHDR to the unjittered display grid.
            if (hdr && frame.View.EffectiveAA != AntiAliasing::TAA)
                frame.ApplyTemporalUniforms(uniforms);
            uniforms.InverseView       = glm::inverse(uniforms.View);
            uniforms.InverseProjection = glm::inverse(uniforms.Projection);
            uniforms.CameraPosition    = glm::vec4(frame.View.Scene.sceneCamera.Position, 1);
            uniforms.Time              = frame.View.Time;
            uniforms.LightingInfo.y    = frame.View.GetPostProcessSettings().Exposure;
            const auto custom = m_CustomDepth;
            if (!m_PostLinearSampler)
            {
                SamplerDesc sampler;
                sampler.U = sampler.V = sampler.W = AddressMode::ClampToEdge;
                sampler.Min = sampler.Mag = Filter::Linear;
                sampler.Mip               = Filter::Nearest;
                sampler.MaxLod            = 0;
                m_PostLinearSampler       = frame.GetDevice()->CreateSampler(sampler);
                sampler.Min = sampler.Mag = Filter::Nearest;
                m_PostPointSampler        = frame.GetDevice()->CreateSampler(sampler);
            }
            append(std::string("Post material ") + (hdr ? "before_tonemap " : "after_tonemap ") + draw.ID.ToString(),
                   std::move(uses),
                   [draw,
                    &frame,
                    uniforms,
                    input,
                    output,
                    depth,
                    custom,
                    layers,
                    linear = m_PostLinearSampler,
                    point  = m_PostPointSampler](auto& c) {
                       // Upload in graph order, after deferred scene draws have written their jittered uniforms.
                       auto range = frame.AllocateUniforms(c.Commands, sizeof(uniforms), bool(frame.View.GPUExposure));
                       range.Buffer->Write(range.Offset, &uniforms, sizeof(uniforms));
                       PatchFrameExposure(frame, c.Commands, range.Buffer);
                       PipelineDesc pipeline;
                       pipeline.Program         = draw.Shader->Program;
                       pipeline.GroupLayouts    = {draw.Shader->EngineLayout, draw.Shader->MaterialLayout};
                       pipeline.ColorFormats    = {c.Texture(output)->GetDesc().PixelFormat};
                       pipeline.Rasterizer.Cull = CullMode::None;
                       pipeline.Blends.resize(1);
                       pipeline.Blends[0].WriteMask = 7; // Opaque RGB replace, preserve destination alpha.
                       BindGroupDesc engine;
                       engine.Layout = draw.Shader->EngineLayout;
                       for (const auto& resource : draw.Shader->EngineResources)
                       {
                           BindGroupEntry entry;
                           entry.Slot = resource.Binding;
                           if (resource.Binding == 0)
                           {
                               entry.BufferResource = range.Buffer;
                               entry.Offset         = range.Offset;
                               entry.Bytes          = sizeof(uniforms);
                           }
                           else if (resource.Binding == uint32_t(EngineBinding::MaterialParameters))
                               entry.BufferResource =
                                   frame.Assets()->GetMaterialParameterBuffer(frame.View.MaterialParameters);
                           else
                           {
                               entry.TextureResource = c.Texture(resource.Binding == 11 ? input :
                                                                 resource.Binding == 12 ? depth :
                                                                 resource.Binding == 15 ? layers :
                                                                                          custom);
                               entry.SamplerResource = resource.Binding == 11 ? linear : point;
                               if (resource.Binding == 14)
                               {
                                   entry.Aspect      = TextureAspect::Stencil;
                                   entry.Subresource = TextureSubresource {};
                               }
                           }
                           engine.Entries.push_back(entry);
                       }
                       RenderingDesc render;
                       render.Colors.push_back({c.Texture(output), {}, LoadOp::Load});
                       c.Commands.BeginRendering(render);
                       c.Commands.SetViewport({0, 0, float(frame.View.Viewport.x), float(frame.View.Viewport.y)});
                       c.Commands.SetScissor({0, 0, frame.View.Viewport.x, frame.View.Viewport.y});
                       c.Commands.BindPipeline(frame.Services.CachedPipeline(pipeline));
                       c.Commands.BindGroup(c.Device.CreateBindGroup(engine));
                       c.Commands.BindGroup(draw.Material);
                       c.Commands.Draw(3);
                       c.Commands.EndRendering();
                   });
            if (hdr)
                frame.DeferToneMapping = frame.PostProcessHDR = true;
        }
    }
    void ForwardPipeline::Build(RenderGraph& graph, RenderFrame& renderer)
    {
        KANS_PROFILE_SCOPE("Forward pipeline passes");
        {
            KANS_PROFILE_SCOPE("Forward build Post materials");
            PreparePostMaterials(renderer);
        }
        if (renderer.View.PostOnly)
        {
            if (renderer.View.SkipPostEffects)
            {
                graph.ExportTexture(graph.ImportTexture("SceneColor0", renderer.Output.GetColors().front()));
                AddScreenUI(graph, renderer);
                return;
            }
            // The camera views resolve to display colour. Use the usual inverse
            // conversion at the boundary before running the shared HDR passes.
            auto source = graph.ImportTexture("SceneColor0", renderer.Output.GetColors().front());
            auto hdr    = graph.ImportTexture("SceneHDR", renderer.Output.GetHDR());
            graph.AddPass("Camera picture",
                          {{source, GraphAccess::SampledRead}, {hdr, GraphAccess::ColorWrite}},
                          [&renderer](auto& context) {
                              const PostProcessSettings base;
                              renderer.Services.GetToneMapping().Record(context.Device,
                                                                        context.Commands,
                                                                        renderer.Output.GetColors().front(),
                                                                        {renderer.Output.GetHDR()},
                                                                        base.Exposure,
                                                                        true,
                                                                        base.ToneMapping,
                                                                        base.ColorGrading);
                          });
            renderer.DeferToneMapping = renderer.PostProcessHDR = true;
            Finish(graph, renderer);
            return;
        }
        if (renderer.View.DebugMode == SceneViewMode::PathTraced)
        {
            if (!TraceReference(graph, renderer)) return;
            Begin(graph, renderer);
            renderer.DeferToneMapping = renderer.PostProcessHDR = true;
            Finish(graph, renderer);
            return;
        }
        const auto& view = renderer.View;
        if (HasSpotBeams(renderer) || (view.HalfResolutionEffects && view.Environment.Fog.Enabled))
            renderer.Output.EnsureSampledDepth();
        using namespace RenderHardware;
        const auto contactEnabled = [](const auto& light) {
            const auto s = light.ContactShadows.Validated();
            return s.Enabled && s.Length > 0;
        };
        const bool contact = renderer.Samples == 1 &&
                             (((view.Scene.HasDirectionalLight || LightRadiance(view.Scene.dirLight) != glm::vec3(0)) &&
                               contactEnabled(view.Scene.dirLight)) ||
                              (view.Scene.pointLights.empty() && contactEnabled(view.Scene.pointLight)) ||
                              std::any_of(view.Scene.pointLights.begin(),
                                          view.Scene.pointLights.begin() +
                                              std::min(view.Scene.pointLights.size(), size_t(EnginePointLightLimit)),
                                          contactEnabled) ||
                              std::any_of(view.Scene.spotLights.begin(),
                                          view.Scene.spotLights.begin() +
                                              std::min(view.Scene.spotLights.size(), size_t(EngineSpotLightLimit)),
                                          contactEnabled));
        const bool ssr         = renderer.HasReflections();
        if (!renderer.HasSubsurface)
            renderer.Output.DiffusionTargets = {};
        const bool reconstruct = view.LinearCapture ||
                                 (view.EnvironmentMaps.Skybox && !view.EnvironmentMaps.Source.empty() &&
                                  view.DrawEnvironment && view.Environment.ShowSkybox) ||
                                 renderer.HasSubsurface || ssr || view.CapturingProbe || renderer.ReconstructsHDR() ||
                                 renderer.View.Environment.Fog.Enabled || view.Environment.AmbientOcclusion.Enabled ||
                                 contact;
        if (reconstruct)
            renderer.DeferToneMapping = true;
        if (renderer.Samples > 1)
        {
            if (renderer.TraceShadows)
                renderer.Output.EnsureSampledDepth();
            {
                KANS_PROFILE_SCOPE("Forward build Ambient occlusion");
                renderer.BuildGtao(graph);
            } // Release single-sample history when switching to MSAA.
            KANS_PROFILE_SCOPE("Forward build MSAA");
            BuildMSAA(graph, renderer);
            return;
        }
        if (renderer.HasSubsurface || !renderer.ClusterMeshes.empty() || renderer.TraceShadows || ssr || contact || HasSpotBeams(renderer) || view.HalfResolutionEffects || view.DepthPrepass ||
            view.Environment.AmbientOcclusion.Enabled || renderer.VelocityActive ||
            view.DebugBuffer == RenderView::DebugBuffer::NormalRoughness)
            renderer.Output.EnsureSampledDepth();
        if (!graph.PassCount())
            Begin(graph, renderer);
        if (renderer.HasBackgroundColor())
        {
            std::vector<GraphUse> background {
                {graph.ImportTexture("SceneHDR", renderer.Output.GetHDR()), GraphAccess::ColorWrite}};
            for (size_t i = 0; i < renderer.Output.GetColors().size(); ++i)
                background.push_back(
                    {graph.ImportTexture("SceneColor" + std::to_string(i), renderer.Output.GetColors()[i]),
                     GraphAccess::ColorReadWrite});
            graph.AddPass("Scene background (linear HDR)", background, [&renderer](auto& context) {
                renderer.ClearBackground(context.Commands);
            });
            renderer.PostProcessHDR = true;
        }
        {
            KANS_PROFILE_SCOPE("Forward build Camera culling");
            renderer.PrepareCameraCulling(graph);
        }
        {
            KANS_PROFILE_SCOPE("Forward build Particle simulation");
            ParticleRenderFeature::Simulate(graph, renderer);
        }
        BuildShadowPasses(graph, renderer);
        {
            KANS_PROFILE_SCOPE("Forward build Dynamic GI");
            renderer.BuildDynamicGI(graph);
        }
        {
            KANS_PROFILE_SCOPE("Forward build Area lights");
            PrepareAreaLights(renderer);
        }
        {
            KANS_PROFILE_SCOPE("Forward build Cluster lights");
            BuildClusterLights(graph, renderer, contact);
        }
        std::vector<GraphUse> target;
        target.reserve(8 + view.VolumeTextures.size());
        for (size_t i = 0; i < renderer.Output.GetColors().size(); ++i)
            target.push_back({graph.ImportTexture("SceneColor" + std::to_string(i), renderer.Output.GetColors()[i]),
                              GraphAccess::ColorReadWrite});
        const auto depth = graph.ImportTexture("SceneDepthStencil", renderer.Output.GetDepth());
        if (view.VolumeList)
        {
            target.push_back({graph.ImportBuffer("Irradiance volumes", view.VolumeList), GraphAccess::StorageRead});
            for (auto& image : view.VolumeTextures)
                if (image) target.push_back({graph.ImportTexture("Irradiance volume", image), GraphAccess::SampledRead});
        }
        if (view.ProbeList)
            target.push_back({graph.ImportBuffer("Reflection probes", view.ProbeList), GraphAccess::StorageRead});
        if (view.ProbeAtlas)
            target.push_back({graph.ImportTexture("Reflection probe atlas", view.ProbeAtlas), GraphAccess::SampledRead});
        target.push_back({depth, GraphAccess::DepthReadWrite});
        // Preserve deterministic legacy order, even when two passes have disjoint writes.
        auto append = [&](std::string name, std::vector<GraphUse> uses, RenderGraph::Record record) {
            auto pass = graph.AddPass(std::move(name), std::move(uses), std::move(record));
            if (pass)
                graph.OrderAfter(pass, pass - 1);
            return pass;
        };
        auto sampled =
            [&](std::vector<GraphUse>& uses, const Handle<RenderHardware::Texture>& image, std::string name) {
                if (!image)
                    return;
                auto texture = graph.ImportTexture(std::move(name), image);
                if (std::none_of(
                        uses.begin(), uses.end(), [&](auto use) { return !use.IsBuffer && use.Texture == texture; }))
                    uses.push_back({texture, GraphAccess::SampledRead});
            };
        RenderFeatureContext featureContext {graph, view, target, &renderer};
        for (const auto& immediate : view.ImmediateOrder)
        {
            KANS_PROFILE_SCOPE("Forward build immediate");
            // Single-sample immediate draws use the compatibility display target.
            // A skipped skybox must leave the scene-linear background available.
            if (renderer.HasBackgroundColor() && !reconstruct &&
                (immediate.Kind != ViewImmediateKind::Skybox ||
                 (view.Skyboxes.at(immediate.Index).Texture && view.Environment.ShowSkybox)))
                renderer.PostProcessHDR = false;
            featureContext.Immediate = &immediate;
            Inject(RenderExtensionPoint::Immediate, featureContext);
            auto uses = target;
            if (reconstruct && immediate.Kind != ViewImmediateKind::Skybox && renderer.PostProcessHDR)
            {
                auto resolveUses = target;
                resolveUses.pop_back();
                resolveUses.push_back(
                    {graph.ImportTexture("SceneHDR", renderer.Output.GetHDR()), GraphAccess::SampledRead});
                const auto recordStart = RenderClockMilliseconds();
                auto commands = renderer.GetDevice()->CreateCommandList();
                renderer.Services.GetToneMapping().Record(
                    *renderer.GetDevice(),
                    *commands,
                    renderer.Output.GetHDR(),
                    renderer.Output.GetColors(),
                    view.GetPostProcessSettings().Exposure,
                    false,
                    view.GetPostProcessSettings().ToneMapping,
                    view.GetPostProcessSettings().ColorGrading,
                    view.Assets && view.GetPostProcessSettings().ColorGrading.LUT.IsValid() ?
                        view.Assets->GetTextureResource(view.GetPostProcessSettings().ColorGrading.LUT) :
                        RenderHardware::Handle<RenderHardware::Texture> {},
                    view.GPUExposure);
                auto pass = graph.AddRecordedPass("Immediate display prefill",
                                                  std::move(resolveUses),
                                                  commands,
                                                  RenderClockMilliseconds() - recordStart);
                if (pass)
                    graph.OrderAfter(pass, pass - 1);
                renderer.PostProcessHDR = false;
            }
            if (immediate.Kind == ViewImmediateKind::RecordedSprites)
            {
                const auto& batch = view.SpriteBatches.at(immediate.Index);
                if (renderer.TemporalActive && (view.TemporalJitter || view.EffectiveAA == AntiAliasing::TAA))
                {
                    if (!batch.ProjectionBuffer)
                        throw std::invalid_argument(
                            "Temporal recorded sprites require SpriteBatch projection metadata");
                    const auto projection = JitterProjection(
                        batch.Projection, 2.f * renderer.Output.GetJitter() / glm::vec2(view.Viewport));
                    batch.ProjectionBuffer->Write(0, &projection, sizeof(projection));
                }
                sampled(uses, batch.Texture, "SpriteTexture");
                auto commands = batch.Commands;
                std::optional<double> recordMilliseconds;
                if (renderer.DisplayFrame)
                {
                    if (!batch.RecordAtSize)
                        throw std::invalid_argument("Upscaling recorded sprites requires SpriteBatch draw metadata");
                    const auto recordStart = RenderClockMilliseconds();
                    commands = batch.RecordAtSize(renderer.SceneTarget(LoadOp::Load), view.Viewport);
                    recordMilliseconds     = RenderClockMilliseconds() - recordStart;
                }
                auto pass =
                    graph.AddRecordedPass("Renderer2D batch", std::move(uses), std::move(commands), recordMilliseconds);
                KANS_FRAME_STAT(graph.SetPassDrawCategory(pass, DrawCategory::Transparent);)
                if (pass)
                    graph.OrderAfter(pass, pass - 1);
            }
            else if (immediate.Kind == ViewImmediateKind::Sprites)
            {
                // All texture runs share the target and projection. Keep their exact blend
                // order in one command list and declare each image, including the white fallback.
                const auto recordStart = RenderClockMilliseconds();
                auto       commands    = renderer.GetDevice()->CreateCommandList();
                auto&      sprites     = renderer.Services.GetSpriteBatch();
                sprites.ResetStats();
                sprites.SetTarget(renderer.GetDevice(), renderer.SceneTarget(LoadOp::Load));
                std::unordered_set<GraphTexture> declared;
                for (const auto& use : uses)
                    if (!use.IsBuffer)
                        declared.insert(use.Texture);
                sprites.SetCommandList(commands.get(), [&](const auto& image) {
                    const auto texture = graph.ImportTexture("SpriteTexture", image);
                    if (declared.insert(texture).second)
                        uses.push_back({texture, GraphAccess::SampledRead});
                });
                ImmediatePassState spriteState;
                spriteState.DepthCompare = CompareOp::Always;
                if (renderer.TemporalActive && (view.TemporalJitter || view.EffectiveAA == AntiAliasing::TAA))
                    sprites.BeginScene(renderer.SceneCamera(), view.Scene.sceneCamera.viewMatrix, spriteState);
                else
                    sprites.BeginScene(view.Scene.sceneCamera.camera, view.Scene.sceneCamera.viewMatrix, spriteState);
                const auto end = immediate.Count == SIZE_MAX ? view.Sprites.size() : immediate.Index + immediate.Count;
                for (size_t i = immediate.Index; i < end; ++i)
                {
                    const auto& sprite = view.Sprites.at(i);
                    if (!view.SeparatePixelSprites || !sprite.HardPixels())
                        sprites.DrawSprite(sprite);
                }
                sprites.EndScene();
                renderer.SpriteStats.DrawCalls += sprites.GetStats().DrawCalls;
                renderer.SpriteStats.QuadCount += sprites.GetStats().QuadCount;
                sprites.ClearTarget();
                if (sprites.GetStats().DrawCalls)
                {
                    auto pass = graph.AddRecordedPass("Renderer2D sprites",
                                                      std::move(uses),
                                                      std::move(commands),
                                                      RenderClockMilliseconds() - recordStart);
                    KANS_FRAME_STAT(graph.SetPassDrawCategory(pass, DrawCategory::Transparent);)
                    if (pass)
                        graph.OrderAfter(pass, pass - 1);
                }
            }
            else
            {
                sampled(uses, view.Skyboxes.at(immediate.Index).Texture, "Skybox");
                if (reconstruct)
                {
                    uses.push_back(
                        {graph.ImportTexture("SceneHDR", renderer.Output.GetHDR()), GraphAccess::ColorReadWrite});
                    const auto recordStart = RenderClockMilliseconds();
                    auto commands = renderer.GetDevice()->CreateCommandList();
                    renderer.DrawSkybox(view.Skyboxes.at(immediate.Index), *commands);
                    auto pass = graph.AddRecordedPass("Skybox (HDR reconstruction input)",
                                                      std::move(uses),
                                                      commands,
                                                      RenderClockMilliseconds() - recordStart);
                    if (pass)
                        graph.OrderAfter(pass, pass - 1);
                }
                else
                    append("Skybox", std::move(uses), [&renderer, &view, immediate](auto& context) {
                        renderer.DrawSkybox(view.Skyboxes.at(immediate.Index), context.Commands);
                    });
            }
        }
        {
            KANS_PROFILE_SCOPE("Forward build Fog");
            BuildFogPasses(graph, renderer);
        }
        AddFogBackground(graph, renderer);

        featureContext.Immediate = nullptr;
        // Immediates retain their original cleared-depth behavior. Test camera
        // geometry against their depth before the opaque lighting pass.
        {
            KANS_PROFILE_SCOPE("Forward build Mesh clusters");
            renderer.PrepareClusters(graph);
        }
        if (renderer.Clusters && renderer.Samples == 1)
        {
            renderer.ClusterEarly = true;
            renderer.CullClusters(graph, true);
            {
                KANS_PROFILE_SCOPE("Forward build Depth prepass");
                renderer.BuildDepthPrepass(graph);
            }
            renderer.ClusterEarly = false;
        }
        {
            KANS_PROFILE_SCOPE("Forward build cluster culling");
            renderer.CullClusters(graph, false);
        }
        if (renderer.TraceShadows || ssr || contact || view.DepthPrepass || view.Environment.AmbientOcclusion.Enabled ||
            view.DebugBuffer == RenderView::DebugBuffer::NormalRoughness)
        {
            KANS_PROFILE_SCOPE("Forward build Depth prepass");
            renderer.BuildDepthPrepass(graph);
        }
        else if (!renderer.Clusters && renderer.CameraCullSource.Index != uint32_t(-1))
            renderer.BuildDepthPrepass(graph, true);
        if (contact)
        {
            renderer.ContactDepth = renderer.Output.EnsureContactDepth();
            const auto source     = graph.ImportTexture("SceneDepthStencil", renderer.Output.GetDepth());
            const auto snapshot   = graph.ImportTexture("Contact shadow depth", renderer.ContactDepth);
            graph.AddPass(
                "Contact shadow depth snapshot",
                {{source, GraphAccess::TransferRead}, {snapshot, GraphAccess::TransferWrite}},
                [source, snapshot](auto& c) { c.Commands.CopyTexture(c.Texture(source), {}, c.Texture(snapshot)); });
        }
        const bool earlyVelocity =
            (renderer.TraceShadows && renderer.World.Settings.RayTracedShadows.Denoise) ||
            ssr || (view.Environment.AmbientOcclusion.Enabled &&
                    (view.EffectiveAA != AntiAliasing::TAA ||
                     (view.Environment.AmbientOcclusion.Method == AmbientOcclusionMethod::RayTraced &&
                      view.Assets && RayTracingScene::Available(*renderer.GetDevice(), renderer.World))));
        if (earlyVelocity)
        {
            KANS_PROFILE_SCOPE("Forward build early velocity");
            renderer.BuildVelocity(graph, RenderFrame::VelocityPass::Prepass);
        }
        if (renderer.TraceShadows)
        {
            KANS_PROFILE_SCOPE("Forward build Ray shadows");
            renderer.BuildRayShadows(graph);
        }
        if (ssr)
        {
            KANS_PROFILE_SCOPE("Forward build Reflections");
            renderer.BuildReflections(graph);
        }
        else
            renderer.Output.GetTemporalState().ReflectionValid = false;
        {
            KANS_PROFILE_SCOPE("Forward build Ambient occlusion");
            renderer.BuildGtao(graph);
        }
        GraphTexture opaqueOnly = uint32_t(-1);
        if (view.EffectiveAA == AntiAliasing::TAA)
        {
            renderer.SceneGraph = &graph;
            renderer.TemporalMasks =
                graph.ImportTexture("Temporal material masks", renderer.Output.EnsureTemporalMasks());
            append("Clear temporal material masks",
                   {{renderer.TemporalMasks, GraphAccess::ColorWrite}},
                   [mask = renderer.TemporalMasks](auto& c) {
                       RenderingDesc clear;
                       clear.Colors.push_back({c.Texture(mask), {}, LoadOp::Clear});
                       c.Commands.BeginRendering(clear);
                       c.Commands.EndRendering();
                   });
            if (!renderer.PostProcessHDR)
            {
                append("TAA opaque HDR prefill",
                       {{graph.ImportTexture("SceneColor0", renderer.Output.GetColors()[0]), GraphAccess::SampledRead},
                        {graph.ImportTexture("SceneHDR", renderer.Output.GetHDR()), GraphAccess::ColorWrite}},
                       [&renderer, &view](auto& c) {
                           renderer.Services.GetToneMapping().Record(
                               c.Device,
                               c.Commands,
                               renderer.Output.GetColors()[0],
                               {renderer.Output.GetHDR()},
                               view.GetPostProcessSettings().Exposure,
                               true,
                               view.GetPostProcessSettings().ToneMapping,
                               view.GetPostProcessSettings().ColorGrading,
                               view.Assets && view.GetPostProcessSettings().ColorGrading.LUT.IsValid() ?
                                   view.Assets->GetTextureResource(view.GetPostProcessSettings().ColorGrading.LUT) :
                                   RenderHardware::Handle<RenderHardware::Texture> {},
                               view.GPUExposure);
                       });
                renderer.PostProcessHDR = true;
            }
        }
        const auto beforeOpaque = graph.PassCount();
        {
            KANS_PROFILE_SCOPE("Forward build before opaque features");
            Inject(RenderExtensionPoint::BeforeOpaque, featureContext);
        }
        if (graph.PassCount() != beforeOpaque)
            renderer.CameraCullDepth = GraphTexture(-1);
        const auto prepareCull = [&](bool transparent) {
            return !transparent && renderer.CameraCullSource.Index != uint32_t(-1) ?
                       renderer.GpuCulling->Prepare(*renderer.GetDevice(), view.Draws.size()) :
                       GpuMeshCullPass();
        };
        const auto scheduleCull = [&](GpuMeshCullPass cull, auto& uses) {
            renderer.UseClusters(uses);
            if (!cull.Empty())
                renderer.GpuCulling->Schedule(graph,
                                              *renderer.GetDevice(),
                                              std::move(cull),
                                              renderer.CameraCullSource,
                                              renderer.CameraCullProjection(false),
                                              uses,
                                              "Camera opaque/mask",
                                              DrawCategory::Opaque,
                                              renderer.CameraCullDepth,
                                              renderer.CameraCullProjection(true),
                                              nullptr,
                                              &renderer.CameraCullTable,
                                              renderer.UniformStorage);
        };
        if (MixParticles(featureContext) || renderer.HasSubsurface || view.EffectiveAA == AntiAliasing::TAA ||
            HasSpotBeams(renderer) || renderer.AmbientOcclusion || contact || renderer.TraceShadows || ssr ||
            (renderer.Fog && view.HalfResolutionEffects) ||
            (view.Features && view.Features->RunsAt(RenderExtensionPoint::AfterOpaque)))
        {
            KANS_PROFILE_SCOPE("Forward build material passes");
            auto materialUses = target;
            materialUses.reserve(target.size() + 32);
            ReadClusterLights(graph, renderer, materialUses);
            if (renderer.ShadowMask)
            {
                sampled(materialUses, renderer.ShadowMask, "Ray shadow mask");
                if (renderer.HasSubsurface)
                    if (auto thickness = RayThickness(renderer.Output.RayShadows))
                        sampled(materialUses, thickness, "Ray transmission");
                materialUses.emplace_back(graph.ImportBuffer("Shadow slices", renderer.ShadowSlices), GraphAccess::StorageRead);
            }
            if (renderer.ContactDepth)
                sampled(materialUses, renderer.ContactDepth, "Contact shadow depth");
            if (renderer.Reflections)
                sampled(materialUses, renderer.Reflections, "SSR filtered reflection");
            if (renderer.AmbientOcclusion)
                sampled(materialUses, renderer.AmbientOcclusion, "GTAO filtered");
            if (renderer.Fog)
                sampled(materialUses, renderer.Fog->Integrated, "Fog integrated scattering transmittance");
            const auto hdr          = graph.ImportTexture("SceneHDR", renderer.Output.GetHDR());
            materialUses.push_back({hdr, GraphAccess::ColorReadWrite});
            if (renderer.TemporalMasks != uint32_t(-1))
                materialUses.push_back({renderer.TemporalMasks, GraphAccess::ColorReadWrite});
            if (auto normal = renderer.Output.GetNormalRoughness())
                materialUses.push_back(
                    {graph.ImportTexture("SceneNormalRoughness", normal), GraphAccess::ColorReadWrite});
            for (const auto& mask : view.SpriteMasks)
                if (mask.Sprite.Texture)
                    sampled(materialUses, mask.Sprite.Texture->GetResource(), "SpriteMask");
            for (const auto& image : renderer.Services.GetUIRenderer().Textures())
                sampled(materialUses, image, "UITexture");
            for (const auto& image : renderer.Services.GetTextRenderer().Textures())
                sampled(materialUses, image, "FontAtlas");
            for (const auto& image : renderer.GetMaterialEnvironment())
                sampled(materialUses, image, "MaterialEnvironment");
            if (view.AreaLighting && !view.Scene.areaLights.empty())
                for (const auto& image : AreaLightImages(*view.AreaLighting))
                    sampled(materialUses, image, "AreaLighting");
            if (view.Shadows)
            {
                sampled(materialUses, view.Shadows->Directional, "DirectionalShadowAtlas");
                sampled(materialUses, view.Shadows->Spots, "SpotShadowAtlas");
                sampled(materialUses, view.Shadows->Cookies, "SpotCookieAtlas");
                for (const auto& image : view.Shadows->Points)
                    sampled(materialUses, image, "PointShadowCube");
            }
            std::array<GraphTexture, 3> scatterTargets {};
            if (renderer.HasSubsurface)
            {
                auto desc = renderer.Output.GetHDR()->GetDesc();
                desc.Usage = RenderHardware::TextureUsage::RenderTarget | RenderHardware::TextureUsage::Sampled;
                auto& images = renderer.Output.DiffusionTargets;
                std::vector<GraphUse> clearUses;
                for (size_t i = 0; i < images.size(); ++i)
                {
                    desc.PixelFormat = i == 2 ? Format::RGBA8Unorm : Format::RGBA16Float;
                    if (!images[i] || images[i]->GetDesc().Width != desc.Width || images[i]->GetDesc().Height != desc.Height)
                        images[i] = renderer.GetDevice()->CreateTexture(desc);
                    scatterTargets[i] = graph.ImportTexture("Subsurface " + std::to_string(i), images[i]);
                    clearUses.emplace_back(scatterTargets[i], GraphAccess::ColorWrite);
                }
                renderer.Scattering = images;
                append("Clear subsurface", std::move(clearUses), [scatterTargets](auto& c) {
                    RenderingDesc clear;
                    for (auto id : scatterTargets)
                        clear.Colors.push_back({c.Texture(id), {}, LoadOp::Clear});
                    c.Commands.BeginRendering(clear);
                    c.Commands.EndRendering();
                });
            }
            // Prepare Main before planning velocity so only drawn surfaces and retained descriptors contribute.
            const auto recordMaterials =
                [&](const char* name, bool transparent, size_t first = 0, size_t end = SIZE_MAX) {
                    KANS_PROFILE_SCOPE("Forward build material draws");
                    auto uses = materialUses;
                    uses.reserve(materialUses.size() + 32);
                    if (!transparent && renderer.HasSubsurface)
                        for (auto id : scatterTargets)
                            uses.emplace_back(id, GraphAccess::ColorReadWrite);
                    const auto               start = RenderClockMilliseconds();
                    PreparedGraphicsCommands commands;
                    // Carry the actual HDR state across opaque and blend. Resolving here clips
                    // emissive radiance before bloom and forces a lossy display-to-HDR prefill.
                    auto cull = prepareCull(transparent);
                    renderer.DrawShaderMaterials(
                        commands,
                        [&](const auto& image) { sampled(uses, image, "MaterialTexture"); },
                        {},
                        nullptr,
                        nullptr,
                        transparent,
                        !transparent && renderer.CameraCullSource.Index != uint32_t(-1) ? &cull : nullptr,
                        first,
                        end);
                    const double recordMilliseconds = RenderClockMilliseconds() - start;
                    scheduleCull(std::move(cull), uses);
                    auto pass = std::move(commands).AddPass(graph, name, std::move(uses), recordMilliseconds);
                    if (pass)
                        graph.OrderAfter(pass, pass - 1);
                };
            if (!view.MaterialOrder.empty())
                recordMaterials("Materials (opaque/mask)", false);
            if (earlyVelocity)
                renderer.BuildVelocity(graph, RenderFrame::VelocityPass::Uncovered);
            if (renderer.HasSubsurface)
            {
                std::vector<GraphUse> uses {{hdr, GraphAccess::ColorReadWrite}, {depth, GraphAccess::SampledRead}};
                for (auto id : scatterTargets)
                    uses.emplace_back(id, GraphAccess::SampledRead);
                append("Subsurface diffusion", std::move(uses), [&renderer, depth, hdr](auto& c) {
                    renderer.Output.Diffusion.Record(c.Device, c.Commands, renderer.Scattering,
                                                     c.Texture(depth), c.Texture(hdr));
                });
            }
            Inject(RenderExtensionPoint::AfterOpaque, featureContext);
            AddHalfResolutionFog(graph, renderer);
            BuildSpotBeamPasses(graph, renderer);
            if (view.EffectiveAA == AntiAliasing::TAA)
            {
                auto opaqueDesc  = renderer.Output.GetHDR()->GetDesc();
                opaqueDesc.Usage = RenderHardware::TextureUsage::CopyDestination |
                                   RenderHardware::TextureUsage::CopySource | RenderHardware::TextureUsage::Sampled;
                opaqueOnly       = graph.CreateTexture("Temporal opaque color", opaqueDesc);
                append(
                    "Opaque HDR snapshot",
                    {{hdr, GraphAccess::TransferRead}, {opaqueOnly, GraphAccess::TransferWrite}},
                    [hdr, opaqueOnly](auto& c) { c.Commands.CopyTexture(c.Texture(hdr), {}, c.Texture(opaqueOnly)); });
            }
            if (!view.MaterialOrder.empty())
                RecordTransparent(featureContext, [&](size_t first, size_t end) {
                    recordMaterials("Materials (blend)", true, first, end);
                });
            if (renderer.VelocityActive && !earlyVelocity)
            {
                KANS_PROFILE_SCOPE("Forward build Velocity");
                renderer.BuildVelocity(graph);
            }
        }
        else if (!view.MaterialOrder.empty())
        {
            KANS_PROFILE_SCOPE("Forward build combined materials");
            auto uses = target;
            ReadClusterLights(graph, renderer, uses);
            if (renderer.Fog)
                sampled(uses, renderer.Fog->Integrated, "Fog integrated scattering transmittance");
            if (auto normal = renderer.Output.GetNormalRoughness())
                uses.push_back({graph.ImportTexture("SceneNormalRoughness", normal), GraphAccess::ColorReadWrite});
            for (const auto& mask : view.SpriteMasks)
                if (mask.Sprite.Texture)
                    sampled(uses, mask.Sprite.Texture->GetResource(), "SpriteMask");
            for (const auto& image : renderer.Services.GetUIRenderer().Textures())
                sampled(uses, image, "UITexture");
            for (const auto& image : renderer.Services.GetTextRenderer().Textures())
                sampled(uses, image, "FontAtlas");
            for (const auto& image : renderer.GetMaterialEnvironment())
                sampled(uses, image, "MaterialEnvironment");
            if (view.AreaLighting && !view.Scene.areaLights.empty())
                for (const auto& image : AreaLightImages(*view.AreaLighting))
                    sampled(uses, image, "AreaLighting");
            if (view.Shadows)
            {
                sampled(uses, view.Shadows->Directional, "DirectionalShadowAtlas");
                sampled(uses, view.Shadows->Spots, "SpotShadowAtlas");
                sampled(uses, view.Shadows->Cookies, "SpotCookieAtlas");
                for (const auto& point : view.Shadows->Points)
                    sampled(uses, point, "PointShadowCube");
            }
            // Resolve asynchronous material textures once while preparing the draws so the graph
            // can declare the exact images retained by the worker recording.
            const auto hdr = graph.ImportTexture("SceneHDR", renderer.Output.GetHDR());
            uses.push_back({hdr, GraphAccess::ColorReadWrite});
            const auto          recordStart = RenderClockMilliseconds();
            PreparedGraphicsCommands commands;
            Handle<CommandList> post;
            auto                cull = prepareCull(false);
            renderer.DrawShaderMaterials(
                commands,
                [&](const auto& image) { sampled(uses, image, "MaterialTexture"); },
                {},
                nullptr,
                &post,
                {},
                renderer.CameraCullSource.Index != uint32_t(-1) ? &cull : nullptr);
            const double recordMilliseconds =
                RenderClockMilliseconds() - recordStart - renderer.FinalPostRecordMilliseconds.value_or(0);
            scheduleCull(std::move(cull), uses);
            auto pass = std::move(commands).AddPass(
                graph, view.CapturingProbe ? "Reflection probe capture" : "Materials (opaque/mask, blend)", std::move(uses), recordMilliseconds);
            if (pass)
                graph.OrderAfter(pass, pass - 1);
            if (renderer.VelocityActive)
            {
                KANS_PROFILE_SCOPE("Forward build Velocity");
                renderer.BuildVelocity(graph);
            }
            if (post)
            {
                auto postUses = target;
                postUses.pop_back(); // Fullscreen conversion does not access depth/stencil.
                postUses.push_back({hdr, GraphAccess::SampledRead});
                auto resolve = graph.AddRecordedPass("Tone mapping (ACES fitted + sRGB)",
                                                     std::move(postUses),
                                                     post,
                                                     renderer.FinalPostRecordMilliseconds);
                graph.OrderAfter(resolve, resolve - 1);
            }
        }
        else if (renderer.VelocityActive)
        {
            KANS_PROFILE_SCOPE("Forward build Velocity");
            renderer.BuildVelocity(graph);
        }
        {
            KANS_PROFILE_SCOPE("Forward build velocity history and transparent features");
            renderer.CommitVelocityHistory();
            Inject(RenderExtensionPoint::AfterTransparent, featureContext);
        }
        if (view.CapturingProbe) return;
        if (ssr)
            renderer.CaptureReflectionHistory(graph);
        if (renderer.DisplayFrame && view.DebugBuffer != RenderView::DebugBuffer::None)
        {
            renderer.BuildDebugBuffer(graph);
            renderer.PostProcessHDR = false;
        }
        if (view.EffectiveAA == AntiAliasing::TAA)
        {
            KANS_PROFILE_SCOPE("Forward build temporal resolve");
            if (!renderer.PostProcessHDR)
            {
                std::vector<GraphUse> uses {
                    {graph.ImportTexture("SceneColor0", renderer.Output.GetColors()[0]), GraphAccess::SampledRead},
                    {graph.ImportTexture("SceneHDR", renderer.Output.GetHDR()), GraphAccess::ColorWrite}};
                append("TAA HDR prefill", std::move(uses), [&renderer, &view](auto& c) {
                    renderer.Services.GetToneMapping().Record(
                        c.Device,
                        c.Commands,
                        renderer.Output.GetColors()[0],
                        {renderer.Output.GetHDR()},
                        view.GetPostProcessSettings().Exposure,
                        true,
                        view.GetPostProcessSettings().ToneMapping,
                        view.GetPostProcessSettings().ColorGrading,
                        view.Assets && view.GetPostProcessSettings().ColorGrading.LUT.IsValid() ?
                            view.Assets->GetTextureResource(view.GetPostProcessSettings().ColorGrading.LUT) :
                            RenderHardware::Handle<RenderHardware::Texture> {},
                        view.GPUExposure);
                });
            }
            auto& displayOutput = renderer.DisplayFrame ? renderer.DisplayFrame->Output : renderer.Output;
            auto& fsr           = displayOutput.EnsureFsr3Upscaler();
            Fsr3Upscaler::Inputs inputs;
            inputs.RenderSize     = view.Viewport;
            inputs.DisplaySize    = displayOutput.GetSize();
            inputs.Color          = renderer.Output.GetHDR();
            inputs.Depth          = renderer.Output.GetDepth();
            inputs.MotionVectors  = renderer.Output.GetVelocity();
            inputs.Projection     = view.Scene.sceneCamera.camera.GetProjectionMatrix();
            inputs.Jitter         = renderer.Output.GetJitter();
            inputs.FrameTimeDelta = view.FrameTimeDelta;
            inputs.Exposure       = view.GPUExposure;
            inputs.Reset          = renderer.Output.GetTemporalState().Reset;
            inputs.OpaqueOnly     = opaqueOnly;
            inputs.MaterialMasks  = renderer.TemporalMasks;
            inputs.Settings       = view.GetPostProcessSettings().Temporal;
            const auto resolved   = fsr.AddPasses(graph, inputs);
            const auto hdr        = graph.ImportTexture("SceneHDR", displayOutput.GetHDR());
            graph.AddPass(
                "FSR resolve to SceneHDR",
                {{resolved, GraphAccess::TransferRead}, {hdr, GraphAccess::TransferWrite}},
                [resolved, hdr](auto& c) { c.Commands.CopyTexture(c.Texture(resolved), {}, c.Texture(hdr)); });
            renderer.PostProcessHDR = true;
        }
        if (renderer.DisplayFrame)
        {
            renderer.BuildDisplayDepth(graph, *renderer.DisplayFrame);
            renderer.DisplayFrame->DeferToneMapping = renderer.DisplayFrame->PostProcessHDR = true;
            Finish(graph, *renderer.DisplayFrame);
        }
        else
            Finish(graph, renderer);
    }
    static void AddAutoExposure(RenderGraph& graph, RenderFrame& frame)
    {
        if (frame.View.GetPostProcessSettings().Exposure.Mode != ExposureMode::Automatic)
            return;
        auto state = frame.Output.GetAutoExposure();
        if (!state)
            return;
        auto hdr      = graph.ImportTexture("Exposure meter HDR", frame.Output.GetHDR());
        auto previous = graph.ImportTexture("Automatic exposure", state->Input());
        auto next     = graph.ImportTexture("Exposure next", state->Output());
        graph.ExportTexture(next);
        auto pass = graph.AddPass(
            "Exposure histogram and adaptation",
            GraphPassKind::Compute,
            {{hdr, GraphAccess::SampledRead}, {previous, GraphAccess::SampledRead}, {next, GraphAccess::StorageWrite}},
            [&frame, state, hdr](auto& c) {
                const auto exposure = frame.View.GetPostProcessSettings().Exposure;
                state->Record(c.Device,
                              c.Commands,
                              c.Texture(hdr),
                              exposure.Automatic,
                              exposure.Compensation,
                              frame.View.FrameTimeDelta.GetSeconds());
            });
        if (pass)
            graph.OrderAfter(pass, pass - 1);
    }
    void ForwardPipeline::Finish(RenderGraph& graph, RenderFrame& renderer)
    {
        KANS_PROFILE_SCOPE("Forward pipeline finish");
        using namespace RenderHardware;
        const auto&           view = renderer.View;
        std::vector<GraphUse> target;
        target.reserve(8 + view.VolumeTextures.size());
        for (size_t i = 0; i < renderer.Output.GetColors().size(); ++i)
        {
            const auto color = graph.ImportTexture("SceneColor" + std::to_string(i), renderer.Output.GetColors()[i]);
            target.push_back({color, GraphAccess::ColorReadWrite});
            graph.ExportTexture(color);
        }
        target.push_back(
            {graph.ImportTexture("SceneDepthStencil", renderer.Output.GetDepth()), GraphAccess::DepthReadWrite});
        graph.ExportTexture(target.back().Texture);
        RenderFeatureContext featureContext {graph, renderer.View, target, &renderer};
        auto                 append = [&](std::string name, std::vector<GraphUse> uses, RenderGraph::Record record) {
            auto pass = graph.AddPass(std::move(name), std::move(uses), std::move(record));
            if (pass)
                graph.OrderAfter(pass, pass - 1);
            return pass;
        };
        KANS_FRAME_STAT(const auto firstPostPass = graph.PassCount();)
        // The reference tracer produces one radiance image without separate material passes.
        if (view.DebugMode == SceneViewMode::PathTraced)
            Inject(RenderExtensionPoint::AfterOpaque, featureContext);
        AddReconstructionFilter(graph, renderer);
        if (!m_PostDraws.empty())
            m_CustomDepth = BuildCustomDepthPass(graph, renderer);
        AddPostMaterials(graph, renderer, PostProcessStage::BeforeToneMap);
        AddAutoExposure(graph, renderer);
        if (!view.SkipPostEffects)
            Inject(RenderExtensionPoint::BeforePostProcess, featureContext);
        if (renderer.DeferToneMapping && renderer.PostProcessHDR)
        {
            renderer.View.LinearResult = view.LinearCapture;
            auto uses = target;
            uses.pop_back(); // The final resolve does not access depth/stencil.
            uses.push_back({graph.ImportTexture("SceneHDR", renderer.Output.GetHDR()), GraphAccess::SampledRead});
            append("Tone mapping (ACES fitted + sRGB)", std::move(uses), [&renderer, &view](auto& context) {
                const float exposure = view.GetPostProcessSettings().Exposure;
                renderer.Services.GetToneMapping().Record(
                    context.Device,
                    context.Commands,
                    renderer.Output.GetHDR(),
                    renderer.Output.GetColors(),
                    exposure,
                    false,
                    view.GetPostProcessSettings().ToneMapping,
                    view.GetPostProcessSettings().ColorGrading,
                    view.Assets && view.GetPostProcessSettings().ColorGrading.LUT.IsValid() ?
                        view.Assets->GetTextureResource(view.GetPostProcessSettings().ColorGrading.LUT) :
                        RenderHardware::Handle<RenderHardware::Texture> {},
                    view.GPUExposure,
                    view.GetPostProcessSettings().Lens,
                    uint32_t(renderer.Output.GetFrameNumber()));
            });
        }
        // Display-space overlays follow every post effect and the final tone mapping.
        renderer.DeferToneMapping = renderer.PostProcessHDR = false;
        AddPostMaterials(graph, renderer, PostProcessStage::AfterToneMap);
        if (view.EffectiveAA == AntiAliasing::FXAA)
            AddFXAA(graph, renderer);
        if (!renderer.RenderSource)
            renderer.BuildDebugBuffer(graph);
        KANS_FRAME_STAT(for (size_t pass = firstPostPass; pass < graph.PassCount(); ++pass)
                            graph.SetPassDrawCategory(GraphPass(pass), DrawCategory::Post);)
        AddScreenUI(graph, renderer);
        Inject(RenderExtensionPoint::Overlay, featureContext);
    }

    void ForwardPipeline::DrawFade(RenderGraphContext& c, RenderFrame& frame, GraphTexture srgb)
    {
        using namespace RenderHardware;
        if (!m_FadeShader)
        {
            auto built = Shaders::Fade().Create(c.Device);
            if (auto* error = std::get_if<AssetError>(&built))
                throw std::runtime_error(error->Message);
            m_FadeShader = std::get<Handle<Shader>>(std::move(built));
        }
        PipelineDesc pipeline;
        pipeline.Program           = m_FadeShader;
        pipeline.PushConstantBytes = sizeof(glm::vec4);
        pipeline.ColorFormats      = {Format::RGBA8Srgb};
        pipeline.Rasterizer.Cull   = CullMode::None;
        auto& blend                = pipeline.Blends.emplace_back();
        blend.Enabled              = true;
        blend.SourceColor          = BlendFactor::SourceAlpha;
        blend.DestinationColor     = BlendFactor::OneMinusSourceAlpha;
        blend.WriteMask            = 7;
        auto          state        = frame.Services.CachedPipeline(pipeline);
        const auto    size         = frame.View.Viewport;
        RenderingDesc target;
        target.Colors.push_back({c.Texture(srgb), {}, LoadOp::Load});
        c.Commands.BeginRendering(target);
        c.Commands.SetViewport({0, 0, float(size.x), float(size.y)});
        c.Commands.SetScissor({0, 0, size.x, size.y});
        c.Commands.BindPipeline(state);
        c.Commands.PushConstants(0, &frame.View.Fade, sizeof(glm::vec4));
        c.Commands.Draw(3);
        c.Commands.EndRendering();
    }
    void ForwardPipeline::AddScreenUI(RenderGraph& graph, RenderFrame& frame)
    {
        using namespace RenderHardware;
        const bool worldOverlays = frame.View.EffectiveAA == AntiAliasing::TAA;
        const bool overlayText =
            worldOverlays && std::any_of(frame.View.Texts.begin(), frame.View.Texts.end(), [](auto& t) {
                return t.Style.AlwaysOnTop && !t.Style.Text.empty();
            });
        if (frame.View.Fade.a <= 0 && !overlayText &&
            std::none_of(frame.View.UIs.begin(), frame.View.UIs.end(), [&](auto& ui) {
                return ui.Screen || (worldOverlays && ui.AlwaysOnTop);
            }))
            return;
        auto output      = graph.ImportTexture("SceneColor0", frame.Output.GetColors()[0]);
        auto desc        = frame.Output.GetColors()[0]->GetDesc();
        desc.PixelFormat = Format::RGBA8Srgb;
        desc.Usage       = RenderHardware::TextureUsage::RenderTarget | RenderHardware::TextureUsage::CopySource |
                           RenderHardware::TextureUsage::CopyDestination;
        auto srgb        = graph.CreateTexture("UI sRGB composite", desc);
        auto append      = [&](const char* name, std::vector<GraphUse> uses, RenderGraph::Record record) {
            auto p = graph.AddPass(name, std::move(uses), std::move(record));
            KANS_FRAME_STAT(graph.SetPassDrawCategory(p, DrawCategory::UI);)
            if (p)
                graph.OrderAfter(p, p - 1);
        };
        // Compatible UNORM/sRGB copies preserve encoded bytes. Hardware blending decodes/encodes sRGB.
        append("UI background copy",
               {{output, GraphAccess::TransferRead}, {srgb, GraphAccess::TransferWrite}},
               [output, srgb](auto& c) { c.Commands.CopyTexture(c.Texture(output), {}, c.Texture(srgb)); });
        std::vector<GraphUse> uses {{srgb, GraphAccess::ColorReadWrite}};
        for (auto& image : frame.Services.GetUIRenderer().Textures())
            uses.push_back({graph.ImportTexture("UI image/atlas", image), GraphAccess::SampledRead});
        GraphTexture overlayDepth = uint32_t(-1);
        if (overlayText && frame.View.Sorting.Masked)
        {
            auto depth   = frame.Output.GetDepth()->GetDesc();
            depth.Width  = desc.Width;
            depth.Height = desc.Height;
            overlayDepth = graph.CreateTexture("Display text masks", depth);
            uses.push_back({overlayDepth, GraphAccess::DepthWrite});
            for (const auto& mask : frame.View.SpriteMasks)
                if (mask.Sprite.Texture)
                {
                    auto image = graph.ImportTexture("Display mask", mask.Sprite.Texture->GetResource());
                    if (std::none_of(uses.begin(), uses.end(), [&](auto use) { return use.Texture == image; }))
                        uses.push_back({image, GraphAccess::SampledRead});
                }
        }
        if (overlayText && frame.View.PlaneData)
            ReadClusterLights(graph, frame, uses);
        if (overlayText)
            for (auto& image : frame.Services.GetTextRenderer().Textures())
            {
                const auto texture = graph.ImportTexture("Overlay text atlas", image);
                if (std::none_of(uses.begin(), uses.end(), [&](auto use) { return use.Texture == texture; }))
                    uses.push_back({texture, GraphAccess::SampledRead});
            }
        frame.Services.GetUIRenderer().AddScreenPasses(
            graph,
            "Screen UI (linear blending, sRGB output)",
            std::move(uses),
            frame.View.Viewport,
            frame.View.UIs.data(),
            frame.View.UIs.size(),
            [&frame, srgb, overlayDepth](auto& c, RenderingDesc& target) {
                if (overlayDepth != uint32_t(-1))
                    target.Depth.Target = c.Texture(overlayDepth);
                target.Colors.push_back({c.Texture(srgb)});
                target.Colors[0].Load = LoadOp::Load;
                c.Commands.BeginRendering(target);
                auto viewport = frame.View.Viewport;
                c.Commands.SetViewport({0, 0, float(viewport.x), float(viewport.y)});
                const auto worldProjection = DeviceProjection(
                    frame.View.Scene.sceneCamera.camera.GetProjectionMatrix() * frame.View.Scene.sceneCamera.viewMatrix,
                    c.Device.GetCoordinateConventions());
                if (frame.View.EffectiveAA == AntiAliasing::TAA)
                {
                    for (const auto& item : frame.View.MaterialOrder)
                    {
                        if (!item.AlwaysOnTop)
                            continue;
                        if (item.Text)
                        {
                            auto text            = frame.View.Texts[item.DrawIndex];
                            text.MaskInteraction = frame.View.Sorting.Get({text.EntityID, SortPart::Text}).Interaction;
                            if (text.MaskInteraction)
                                frame.Services.GetSpriteBatch().WriteMask(
                                    c.Commands, target, frame.View, {text.EntityID, SortPart::Text}, worldProjection);
                            text.Transform = TextWorldTransform(text.Style,
                                                                text.Transform,
                                                                frame.View.Scene.sceneCamera.Position,
                                                                frame.View.Scene.sceneCamera.viewMatrix);
                            frame.Services.GetTextRenderer().Draw(c.Commands,
                                                                  text,
                                                                  worldProjection,
                                                                  target,
                                                                  false,
                                                                  {},
                                                                  0,
                                                                  0,
                                                                  false,
                                                                  frame.UniformStorage,
                                                                  0,
                                                                  false,
                                                                  frame.ClusterLights);
                            ++frame.Stats.DrawCalls;
                            frame.Stats.Triangles += text.Layout->Get().Glyphs.size() * 2;
                        }
                        else if (item.UI)
                            frame.Services.GetUIRenderer().Draw(
                                c.Commands, frame.View.UIs[item.DrawIndex], worldProjection, target, viewport);
                    }
                }
            });
        if (frame.View.Fade.a > 0)
            append("Timeline fade", {{srgb, GraphAccess::ColorReadWrite}}, [this, &frame, srgb](auto& c) {
                DrawFade(c, frame, srgb);
            });
        append("UI display copy",
               {{srgb, GraphAccess::TransferRead}, {output, GraphAccess::TransferWrite}},
               [output, srgb](auto& c) { c.Commands.CopyTexture(c.Texture(srgb), {}, c.Texture(output)); });
    }
    void ForwardPipeline::AddReconstructionFilter(RenderGraph& graph, RenderFrame& frame)
    {
        const float radius = frame.View.GetPostProcessSettings().FilterSize;
        if (radius < 1)
            return;
        using namespace RenderHardware;
        const auto hdr    = graph.ImportTexture("SceneHDR", frame.Output.GetHDR());
        auto       append = [&](const char* name, std::vector<GraphUse> uses, RenderGraph::Record record) {
            const auto pass = graph.AddPass(name, std::move(uses), std::move(record));
            if (pass)
                graph.OrderAfter(pass, pass - 1);
        };
        if (!frame.PostProcessHDR)
        {
            const auto display = graph.ImportTexture("Reconstruction display input", frame.Output.GetColors()[0]);
            append("Reconstruction HDR prefill",
                   {{display, GraphAccess::SampledRead}, {hdr, GraphAccess::ColorWrite}},
                   [&frame](auto& c) {
                       frame.Services.GetToneMapping().Record(
                           c.Device,
                           c.Commands,
                           frame.Output.GetColors()[0],
                           {frame.Output.GetHDR()},
                           frame.View.GetPostProcessSettings().Exposure,
                           true,
                           frame.View.GetPostProcessSettings().ToneMapping,
                           frame.View.GetPostProcessSettings().ColorGrading,
                           frame.View.Assets && frame.View.GetPostProcessSettings().ColorGrading.LUT.IsValid() ?
                               frame.View.Assets->GetTextureResource(
                                   frame.View.GetPostProcessSettings().ColorGrading.LUT) :
                               RenderHardware::Handle<RenderHardware::Texture> {},
                           frame.View.GPUExposure);
                   });
        }
        auto desc        = frame.Output.GetHDR()->GetDesc();
        desc.Usage       = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::CopyDestination;
        const auto input = graph.CreateTexture("Reconstruction HDR input", desc);
        append("Reconstruction HDR input copy",
               {{hdr, GraphAccess::TransferRead}, {input, GraphAccess::TransferWrite}},
               [hdr, input](auto& c) { c.Commands.CopyTexture(c.Texture(hdr), {}, c.Texture(input)); });
        append("Radial Blackman-Harris reconstruction",
               {{input, GraphAccess::SampledRead}, {hdr, GraphAccess::ColorWrite}},
               [&frame, input, hdr, radius](auto& c) {
                   frame.Output.GetReconstructionFilter().Record(
                       c.Device, c.Commands, c.Texture(input), c.Texture(hdr), radius);
               });
        frame.DeferToneMapping = frame.PostProcessHDR = true;
    }

    void ForwardPipeline::AddFXAA(RenderGraph& graph, RenderFrame& frame)
    {
        using namespace RenderHardware;
        const auto output = graph.ImportTexture("SceneColor0", frame.Output.GetColors()[0]);
        auto       desc   = frame.Output.GetColors()[0]->GetDesc();
        desc.Usage        = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::CopyDestination;
        const auto input  = graph.CreateTexture("FXAA LDR input", desc);
        auto       copy   = graph.AddPass(
            "FXAA input copy",
            {{output, GraphAccess::TransferRead}, {input, GraphAccess::TransferWrite}},
            [output, input](auto& c) { c.Commands.CopyTexture(c.Texture(output), {}, c.Texture(input)); });
        if (copy)
            graph.OrderAfter(copy, copy - 1);
        auto pass = graph.AddPass("FXAA quality (LDR)",
                                  {{input, GraphAccess::SampledRead}, {output, GraphAccess::ColorWrite}},
                                  [&frame, input, output](auto& c) {
                                      frame.Services.GetAntiAliasing().FXAA(
                                          c.Device, c.Commands, c.Texture(input), c.Texture(output));
                                  });
        graph.OrderAfter(pass, pass - 1);
    }
    void ForwardPipeline::BuildMSAA(RenderGraph& graph, RenderFrame& frame)
    {
        using namespace RenderHardware;
        auto& view       = frame.View;
        frame.SceneGraph = &graph;
        std::vector<GraphUse> scene, resolved;
        for (size_t i = 0; i < frame.Output.GetColors().size(); ++i)
        {
            auto desc     = frame.Output.GetColors()[i]->GetDesc();
            desc.Samples  = frame.Samples;
            const auto id = graph.CreateTexture("SceneColor MSAA " + std::to_string(i), desc);
            frame.MSColors.push_back(id);
            scene.push_back({id, GraphAccess::ColorReadWrite});
            auto out = graph.ImportTexture("SceneColor" + std::to_string(i), frame.Output.GetColors()[i]);
            graph.ExportTexture(out);
            resolved.push_back({out, GraphAccess::ColorReadWrite});
        }
        auto desc    = frame.Output.GetHDR()->GetDesc();
        desc.Samples = frame.Samples;
        frame.MSHDR  = graph.CreateTexture("SceneHDR MSAA", desc);
        scene.push_back({frame.MSHDR, GraphAccess::ColorReadWrite});
        desc          = frame.Output.GetDepth()->GetDesc();
        desc.Samples  = frame.Samples;
        frame.MSDepth = graph.CreateTexture("SceneDepthStencil MSAA", desc);
        scene.push_back({frame.MSDepth, GraphAccess::DepthReadWrite});
        const auto depth = graph.ImportTexture("SceneDepthStencil (sample 0 resolved)", frame.Output.GetDepth());
        graph.ExportTexture(depth);
        resolved.push_back({depth, GraphAccess::DepthReadWrite});
        auto append = [&](std::string name, std::vector<GraphUse> uses, RenderGraph::Record record) {
            const auto pass = graph.AddPass(std::move(name), std::move(uses), std::move(record));
            if (pass)
                graph.OrderAfter(pass, pass - 1);
        };
        auto appendMaterials = [&](std::string name, const std::vector<GraphUse>& uses, RenderGraph::Record prepare) {
            const auto pass = graph.AddPass(std::move(name), uses, {});
            if (pass)
                graph.OrderAfter(pass, pass - 1);
            PreparedGraphicsCommands::PrepareInOrder(graph, pass, std::move(prepare));
        };
        auto clear = scene;
        for (auto& use : clear)
            use.Access = use.Texture == frame.MSDepth ? GraphAccess::DepthWrite : GraphAccess::ColorWrite;
        if (view.PreserveCameraDepth)
            clear.push_back({depth, GraphAccess::SampledRead});
        append("Clear MSAA", clear, [&frame](auto& c) {
            frame.DeferToneMapping = true;
            frame.PostProcessHDR   = false;
            c.Commands.BeginRendering(frame.SceneTarget(LoadOp::Clear));
            c.Commands.EndRendering();
            if (frame.View.PreserveCameraDepth)
            {
                // Seed every sample before opaque and transparent draws test the preceding view.
                auto layout = c.Device.CreateBindGroupLayout({0, {{0, BindingType::CombinedTextureSampler}}});
                SamplerDesc point;
                point.Min = point.Mag = point.Mip = Filter::Nearest;
                auto group = c.Device.CreateBindGroup(
                    {layout, {{0, {}, 0, 0, frame.Output.GetDepth(), c.Device.CreateSampler(point)}}});
                PipelineDesc pipeline;
                pipeline.Program = Shaders::CameraPicture(6).Program(frame.Services);
                pipeline.GroupLayouts = {layout};
                ConfigureCameraDepth(pipeline, frame.Samples);
                RenderingDesc seed;
                seed.Depth.Target = c.Texture(frame.MSDepth);
                seed.Depth.Load = LoadOp::Load;
                c.Commands.BeginRendering(seed);
                const auto size = frame.View.Viewport;
                c.Commands.SetViewport({0, 0, float(size.x), float(size.y)});
                c.Commands.SetScissor({0, 0, size.x, size.y});
                c.Commands.BindPipeline(frame.Services.CachedPipeline(pipeline));
                c.Commands.BindGroup(group);
                c.Commands.Draw(3);
                c.Commands.EndRendering();
            }
            RenderingDesc hdr;
            hdr.Colors.push_back({frame.HDR(), {}, LoadOp::Clear});
            c.Commands.BeginRendering(hdr);
            c.Commands.EndRendering();
            if (frame.HasBackgroundColor())
            {
                frame.ClearBackground(c.Commands);
                frame.PostProcessHDR = true;
            }
        });
        ParticleRenderFeature::Simulate(graph, frame);
        BuildShadowPasses(graph, frame);
        frame.BuildDynamicGI(graph);
        PrepareAreaLights(frame);
        BuildClusterLights(graph, frame, false);
        RenderFeatureContext features {graph, view, scene, &frame};
        for (const auto& immediate : view.ImmediateOrder)
        {
            features.Immediate = &immediate;
            Inject(RenderExtensionPoint::Immediate, features);
            auto uses = scene;
            if (immediate.Kind == ViewImmediateKind::Skybox)
            {
                const auto& sky = view.Skyboxes.at(immediate.Index);
                if (sky.Texture)
                    uses.push_back({graph.ImportTexture("Skybox", sky.Texture), GraphAccess::SampledRead});
                append("Skybox MSAA", uses, [&frame, immediate](auto& c) {
                    frame.DrawSkybox(frame.View.Skyboxes.at(immediate.Index), c.Commands);
                });
            }
            else if (immediate.Kind == ViewImmediateKind::Sprites)
            {
                const auto end = immediate.Count == SIZE_MAX ? view.Sprites.size() : immediate.Index + immediate.Count;
                for (size_t i = immediate.Index; i < end; ++i)
                    if (view.Sprites[i].Texture)
                        uses.push_back({graph.ImportTexture("SpriteTexture", view.Sprites[i].Texture->GetResource()),
                                        GraphAccess::SampledRead});
                // Deduplicate a shared image used by multiple sprites.
                std::sort(uses.begin(), uses.end(), [](auto a, auto b) { return a.Texture < b.Texture; });
                uses.erase(std::unique(uses.begin(), uses.end(), [](auto a, auto b) { return a.Texture == b.Texture; }),
                           uses.end());
                append("Renderer2D sprites MSAA", uses, [&frame, immediate, end](auto& c) {
                    if (frame.PostProcessHDR)
                    {
                        frame.Services.GetToneMapping().Record(
                            c.Device,
                            c.Commands,
                            frame.HDR(),
                            frame.Colors(),
                            frame.View.GetPostProcessSettings().Exposure,
                            false,
                            frame.View.GetPostProcessSettings().ToneMapping,
                            frame.View.GetPostProcessSettings().ColorGrading,
                            frame.View.Assets && frame.View.GetPostProcessSettings().ColorGrading.LUT.IsValid() ?
                                frame.View.Assets->GetTextureResource(
                                    frame.View.GetPostProcessSettings().ColorGrading.LUT) :
                                RenderHardware::Handle<RenderHardware::Texture> {},
                            frame.View.GPUExposure);
                        frame.PostProcessHDR = false;
                    }
                    auto& sprites = frame.Services.GetSpriteBatch();
                    sprites.ResetStats();
                    sprites.SetTarget(frame.GetDevice(), frame.SceneTarget(LoadOp::Load));
                    sprites.SetCommandList(&c.Commands);
                    ImmediatePassState spriteState;
                    spriteState.DepthCompare = CompareOp::Always;
                    sprites.BeginScene(
                        frame.View.Scene.sceneCamera.camera, frame.View.Scene.sceneCamera.viewMatrix, spriteState);
                    for (size_t i = immediate.Index; i < end; ++i)
                    {
                        const auto& s = frame.View.Sprites[i];
                        if (!frame.View.SeparatePixelSprites || !s.HardPixels())
                            sprites.DrawSprite(s);
                    }
                    sprites.EndScene();
                    frame.SpriteStats.DrawCalls += sprites.GetStats().DrawCalls;
                    frame.SpriteStats.QuadCount += sprites.GetStats().QuadCount;
                    sprites.ClearTarget();
                });
            }
            else
            {
                throw std::invalid_argument(
                    "MSAA views require sprite submissions, not pre-recorded single-sample batches");
            }
        }
        BuildFogPasses(graph, frame);
        AddFogBackground(graph, frame);
        frame.PrepareClusters(graph);
        frame.CullClusters(graph, false);
        // The single-sample prepass uses the resolve destination until MSAA Main
        // finishes. Main retains independent per-sample depth and coverage.
        if (frame.TraceShadows)
        {
            frame.BuildDepthPrepass(graph);
            if (frame.VelocityActive)
                frame.BuildVelocity(graph, RenderFrame::VelocityPass::Prepass);
            frame.BuildRayShadows(graph);
            frame.CommitVelocityHistory();
        }
        features.Immediate = nullptr;
        Inject(RenderExtensionPoint::BeforeOpaque, features);
        if (!view.MaterialOrder.empty())
        {
            auto uses    = scene;
            frame.UseClusters(uses);
            ReadClusterLights(graph, frame, uses);
            auto sampled = [&](const auto& image) {
                if (!image)
                    return;
                const auto id = graph.ImportTexture("MaterialTexture", image);
                if (std::none_of(uses.begin(), uses.end(), [&](auto u) { return !u.IsBuffer && u.Texture == id; }))
                    uses.push_back({id, GraphAccess::SampledRead});
            };
            if (frame.ShadowMask)
            {
                sampled(frame.ShadowMask);
                uses.emplace_back(graph.ImportBuffer("Shadow slices",frame.ShadowSlices), GraphAccess::StorageRead);
            }
            if (frame.Fog)
                sampled(frame.Fog->Integrated);
            for (const auto& mask : view.SpriteMasks)
                if (mask.Sprite.Texture)
                    sampled(mask.Sprite.Texture->GetResource());
            for (const auto& image : frame.Services.GetUIRenderer().Textures())
                sampled(image);
            for (const auto& image : frame.Services.GetTextRenderer().Textures())
                sampled(image);
            for (const auto& image : frame.GetMaterialEnvironment())
                sampled(image);
            if (view.AreaLighting && !view.Scene.areaLights.empty())
                for (const auto& image : AreaLightImages(*view.AreaLighting))
                    sampled(image);
            if (view.Shadows)
            {
                sampled(view.Shadows->Directional);
                sampled(view.Shadows->Spots);
                sampled(view.Shadows->Cookies);
                for (const auto& image : view.Shadows->Points)
                    sampled(image);
            }
            for (const auto& draw : view.Draws)
                if (const auto* bindings = frame.GetBindings(draw.Material, draw.ViewMode != SceneViewMode::Lit))
                    for (const auto& image : bindings->Images)
                        sampled(image);
            if (MixParticles(features) || HasSpotBeams(frame) || (frame.Fog && view.HalfResolutionEffects) ||
                (view.Features && view.Features->RunsAt(RenderExtensionPoint::AfterOpaque)))
            {
                appendMaterials("Materials MSAA (opaque/mask)", uses, [&frame](auto& c) {
                    frame.DrawShaderMaterials(c.Commands, {}, {}, nullptr, nullptr, false);
                });
                Inject(RenderExtensionPoint::AfterOpaque, features);
                AddHalfResolutionFog(graph, frame);
                BuildSpotBeamPasses(graph, frame);
                RecordTransparent(features, [&](size_t first, size_t end) {
                    appendMaterials("Materials MSAA (blend)", uses, [&frame, first, end](auto& c) {
                        frame.DrawShaderMaterials(c.Commands, {}, {}, nullptr, nullptr, true, nullptr, first, end);
                    });
                });
            }
            else
                appendMaterials("Materials MSAA (opaque/mask, blend)", uses, [&frame](auto& c) {
                    frame.DrawShaderMaterials(c.Commands);
                });
        }
        if (view.MaterialOrder.empty())
        {
            Inject(RenderExtensionPoint::AfterOpaque, features);
            AddHalfResolutionFog(graph, frame);
            BuildSpotBeamPasses(graph, frame);
        }
        Inject(RenderExtensionPoint::AfterTransparent, features);
        const auto hdr         = graph.ImportTexture("SceneHDR (Karis resolved)", frame.Output.GetHDR());
        auto       resolveUses = scene;
        for (auto& use : resolveUses)
            use.Access = use.Texture == frame.MSDepth ? GraphAccess::DepthReadWrite :
                         use.Texture == frame.MSHDR   ? GraphAccess::ColorReadWrite :
                                                        GraphAccess::SampledRead;
        for (auto use : resolved)
        {
            use.Access = use.Texture == depth ? GraphAccess::DepthWrite : GraphAccess::ColorWrite;
            resolveUses.push_back(use);
        }
        resolveUses.push_back({hdr, GraphAccess::ColorWrite});
        append("MSAA Karis HDR + sample 0 depth/stencil resolve", resolveUses, [&frame](auto& c) {
            const float exposure = frame.View.GetPostProcessSettings().Exposure;
            if (!frame.PostProcessHDR)
                frame.Services.GetToneMapping().Record(
                    c.Device,
                    c.Commands,
                    frame.Colors()[0],
                    {frame.HDR()},
                    exposure,
                    true,
                    frame.View.GetPostProcessSettings().ToneMapping,
                    frame.View.GetPostProcessSettings().ColorGrading,
                    frame.View.Assets && frame.View.GetPostProcessSettings().ColorGrading.LUT.IsValid() ?
                        frame.View.Assets->GetTextureResource(frame.View.GetPostProcessSettings().ColorGrading.LUT) :
                        RenderHardware::Handle<RenderHardware::Texture> {},
                    frame.View.GPUExposure);
            frame.Services.GetAntiAliasing().Resolve(c.Device, c.Commands, frame.HDR(), frame.Output.GetHDR());
            // Compatibility color outputs and depth/stencil use attachment resolves.
            auto render = frame.SceneTarget(LoadOp::Load);
            for (size_t i = 0; i < render.Colors.size(); ++i)
                render.Colors[i].ResolveTarget = frame.Output.GetColors()[i];
            render.Depth.ResolveTarget = frame.Output.GetDepth();
            c.Commands.BeginRendering(render);
            c.Commands.EndRendering();
            frame.MSAAResolved   = true;
            frame.PostProcessHDR = true;
        });
        RenderFeatureContext postFeatures {graph, view, resolved, &frame};
        // Bloom consumes the single-sample HDR resolve. Its build-time contract is HDR input.
        frame.PostProcessHDR = true;
        KANS_FRAME_STAT(const auto firstPostPass = graph.PassCount();)
        AddReconstructionFilter(graph, frame);
        if (!m_PostDraws.empty())
            m_CustomDepth = BuildCustomDepthPass(graph, frame);
        AddPostMaterials(graph, frame, PostProcessStage::BeforeToneMap);
        AddAutoExposure(graph, frame);
        if (!frame.View.SkipPostEffects)
            Inject(RenderExtensionPoint::BeforePostProcess, postFeatures);
        auto toneUses = resolved;
        toneUses.pop_back();
        toneUses.push_back({hdr, GraphAccess::SampledRead});
        append("Tone mapping (ACES fitted + sRGB)", toneUses, [&frame](auto& c) {
            frame.Services.GetToneMapping().Record(
                c.Device,
                c.Commands,
                frame.Output.GetHDR(),
                frame.Output.GetColors(),
                frame.View.GetPostProcessSettings().Exposure,
                false,
                frame.View.GetPostProcessSettings().ToneMapping,
                frame.View.GetPostProcessSettings().ColorGrading,
                frame.View.Assets && frame.View.GetPostProcessSettings().ColorGrading.LUT.IsValid() ?
                    frame.View.Assets->GetTextureResource(frame.View.GetPostProcessSettings().ColorGrading.LUT) :
                    RenderHardware::Handle<RenderHardware::Texture> {},
                frame.View.GPUExposure,
                frame.View.GetPostProcessSettings().Lens,
                uint32_t(frame.Output.GetFrameNumber()));
            frame.DeferToneMapping = frame.PostProcessHDR = false;
        });
        AddPostMaterials(graph, frame, PostProcessStage::AfterToneMap);
        KANS_FRAME_STAT(for (size_t pass = firstPostPass; pass < graph.PassCount(); ++pass)
                            graph.SetPassDrawCategory(GraphPass(pass), DrawCategory::Post);)
        AddScreenUI(graph, frame);
        Inject(RenderExtensionPoint::Overlay, postFeatures);
    }

#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::Fade {1, [](unsigned) -> Shaders::Source {
                                             return {"Timeline fade",
                                                     R"(#version 450
void main() {
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p * 2 - 1, 0, 1);
}
)",
                                                     R"(#version 450
layout(push_constant) uniform Fade { vec4 tint; };
layout(location = 0) out vec4 color;
void main() {
    vec3 rgb = tint.rgb;
    color = vec4(mix(pow((rgb + 0.055) / 1.055, vec3(2.4)), rgb / 12.92,
                     lessThanEqual(rgb, vec3(0.04045))), tint.a);
}
)"};
                                         }};
#endif

} // namespace Kans
