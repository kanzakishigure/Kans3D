#include "kspch.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Renderer/Shading/Material/MaterialPass.h"
#include "Kans3D/Renderer/Shading/RenderTextureShader.h"
#include "RenderAssetCache.h"
namespace Kans
{
    void RenderAssetCache::ReleaseRuntimeTexture(AssetID id)
    {
        m_PendingRenderTextures.erase(id);
        m_CameraDemand.erase(id);
        m_RenderTextures.erase(id);
        if (m_Textures.erase(id))
            InvalidateTextureBindings();
    }

    bool RenderAssetCache::CameraDue(AssetID id, uint64_t frame, double time, glm::uvec2& size, uint64_t& requests)
    {
        const bool visible = m_CameraDemand.erase(id) != 0;
        const auto source  = m_Assets.Request<TextureAsset>(id);
        if (!source.IsReady())
            return false;
        const auto& spec = source.Asset->Resident().RenderTexture;
        if (!spec || !spec->Camera)
            return false;
        requests = source.Asset->UpdateRequests();
        if (!visible && spec->OnlyWhenVisible && !requests)
            return false;
        if (!GetTexture(id))
            return false;
        m_PendingRenderTextures.erase(id);
        size                 = {spec->Width, spec->Height};
        const auto& schedule = m_RenderTextures[id].Schedule;
        if (!visible && spec->OnlyWhenVisible && requests == schedule.LastRequest)
            return false;
        return schedule.Due(*spec, frame, time, requests);
    }

    void RenderAssetCache::CameraComplete(AssetID id, uint64_t frame, double time, uint64_t requests)
    {
        m_PendingRenderTextures.erase(id);
        m_RenderTextures[id].Schedule.Complete(frame, time, requests);
    }

    uint64_t RenderAssetCache::GetRenderTextureUpdateCount(AssetID id) const
    {
        const auto found = m_RenderTextures.find(id);
        return found == m_RenderTextures.end() ? 0 : found->second.Schedule.Updates;
    }
    bool RenderAssetCache::UpdateRenderTextures(Renderer&                                               renderer,
                                                uint64_t                                                frame,
                                                double                                                  time,
                                                const std::shared_ptr<const MaterialParameterUniforms>& parameters)
    {
        using namespace RenderHardware;
        bool                        complete = true;
        std::unordered_set<AssetID> visited, visiting;
        const auto                  update = [&](const auto& self, AssetID id) -> bool {
            if (visited.count(id))
                return true;
            if (!visiting.insert(id).second)
                return false; // Feedback needs explicit double buffering; never sample the attachment.
            const auto texture = GetTexture(id);
            const auto found   = m_Textures.find(id);
            if (!texture || found == m_Textures.end() || !found->second.Source ||
                !found->second.Source->Resident().RenderTexture)
            {
                visiting.erase(id);
                return bool(texture);
            }
            const auto source   = found->second.Source;
            const auto spec     = *source->GetData().RenderTexture;
            if (spec.Camera)
            {
                m_CameraDemand.insert(id);
                visiting.erase(id);
                visited.insert(id);
                return true;
            }
            auto&      state    = m_RenderTextures[id];
            const auto requests = source->UpdateRequests();
            // Uncapped realtime textures can be shared by views of different scenes, or scrubbed at a fixed view
            // time. A changed collection snapshot invalidates the once-per-frame result for that consumer.
            const bool parameterChange =
                spec.Update == RenderTextureUpdate::Realtime && spec.Rate == 0 && std::isfinite(time) && state.Shader &&
                std::any_of(state.Shader->EngineResources.begin(),
                            state.Shader->EngineResources.end(),
                            [](const auto& binding) {
                                return binding.Binding == uint32_t(EngineBinding::MaterialParameters);
                            }) &&
                (state.LastMaterialParameters.owner_before(parameters) ||
                 parameters.owner_before(state.LastMaterialParameters));
            const bool upgrade = state.DetailChanged && state.Schedule.LastFrame != frame && std::isfinite(time);
            if (!upgrade && !parameterChange && !state.Schedule.Due(spec, frame, time, requests))
            {
                visiting.erase(id);
                visited.insert(id);
                return true;
            }
            const GpuMaterialBindings*  bindings = nullptr;
            const GpuShader*            base     = nullptr;
            Handle<BindGroup>           material;
            std::map<AssetID, uint32_t> extents;
            if (spec.Material.IsValid())
            {
                const auto status = m_Assets.Request<MaterialDataAsset>(spec.Material);
                bindings          = GetMaterialBindings(spec.Material);
                base              = bindings ? GetShader(bindings->Shader) : nullptr;
                if (!status.IsReady() || !bindings || !base || bindings->Shader != status.Asset->GetData().Shader)
                    return false; // Never consume an OnLoad/request while a fallback shader is in use.
                if (base->Domain == ShaderDomain::UI)
                {
                    if (state.Source != base->Source() && Log::GetCoreLogger())
                        CORE_WARN("Material {} ignored: UI shader cannot render into a render texture",
                                  spec.Material.ToString());
                    state.Source = base->Source();
                    state.FailedSource.reset();
                    state.Shader.reset();
                    state.Pipeline.reset();
                    return false;
                }
                for (const auto& [slot, dependency] : bindings->Textures)
                {
                    GetTexture(dependency);
                    const auto dep = m_Textures.find(dependency);
                    if (dep != m_Textures.end() && dep->second.Source && dep->second.Source->Resident().RenderTexture &&
                        !self(self, dependency))
                        return false;
                    if (spec.Update == RenderTextureUpdate::OnLoad || spec.Update == RenderTextureUpdate::OnDemand)
                    {
                        if (auto image = GetStreamedTextureResource(dependency);
                            image && dep != m_Textures.end() && dep->second.Source)
                        {
                            const auto& desc = image->GetDesc();
                            const auto& data = dep->second.Source->Ranges() ?
                                                   dep->second.Source->Ranges()->Layout.Metadata :
                                                   dep->second.Source->Resident();
                            if (desc.Width < data.Width || desc.Height < data.Height)
                                extents[dependency] = std::max(desc.Width, desc.Height);
                        }
                        if (auto child = m_RenderTextures.find(dependency); child != m_RenderTextures.end())
                            extents.insert(child->second.StreamedExtents.begin(), child->second.StreamedExtents.end());
                    }
                }
                bool ready = false;
                material   = GetMaterialGroup(*base, *bindings, &ready);
                if (!material || !ready)
                    return false;
                if (state.Source != base->Source())
                {
                    if (state.FailedSource == base->Source())
                        return false;
                    auto built = MakeRenderTextureShader(*base->Source(), GetDevice());
                    if (const auto* e = std::get_if<AssetError>(&built))
                    {
                        if (e->Code != AssetErrorCode::ResourceUnavailable)
                            state.FailedSource = base->Source();
                        if (Log::GetCoreLogger())
                            CORE_ERROR("RenderTexture {}: {}", id.ToString(), e->Message);
                        return false;
                    }
                    state.Shader = CreateScope<GpuShader>(std::get<GpuShader>(std::move(built)));
                    state.Source = base->Source();
                    state.FailedSource.reset();
                    state.Pipeline.reset();
                }
            }
            auto          device   = GetDevice();
            auto          commands = device->CreateCommandList();
            RenderingDesc render;
            render.Colors.push_back({texture->GetResource(), {}, LoadOp::Clear, StoreOp::Store, spec.ClearColor});
            Handle<BindGroup> engine;
            if (base)
            {
                auto& shader = *state.Shader;
                if (!state.Pipeline)
                {
                    PipelineDesc pipeline;
                    pipeline.Program      = shader.Program;
                    pipeline.GroupLayouts = {shader.EngineLayout, base->MaterialLayout};
                    pipeline.ColorFormats = {texture->GetResource()->GetDesc().PixelFormat};
                    pipeline.Blends.resize(1);
                    pipeline.DepthStencil.DepthTest = pipeline.DepthStencil.DepthWrite = false;
                    pipeline.Rasterizer.Cull                                           = CullMode::None;
                    pipeline.DebugName                                                 = "Material render texture";
                    state.Pipeline = device->CreatePipeline(pipeline);
                }
                EngineFrameUniforms uniforms;
                uniforms.Time            = float(time);
                uniforms.Padding[0]      = 1.f / spec.Width;
                uniforms.Padding[1]      = 1.f / spec.Height;
                uniforms.EnvironmentInfo = {0, 0, 1, 0};
                uniforms.LightingInfo    = {0, 1, 0, 0};
                EngineObjectUniforms object;
                GpuUniformBuffer     frameBuffer(sizeof(uniforms), &uniforms, device),
                    objectBuffer(sizeof(object), &object, device);
                MaterialPassData pass;
                pass.MaterialParameters = parameters;
                pass.Frame              = frameBuffer.Resource();
                pass.Object             = objectBuffer.Resource();
                pass.Environment        = renderer.GetMaterialEnvironment(EnvironmentLighting {});
                pass.EnvironmentSampler = renderer.GetMaterialEnvironmentSampler();
                engine                  = CreateMaterialEngineGroup(*this, shader, pass);
            }
            commands->BeginRendering(render);
            commands->SetViewport({0, 0, float(spec.Width), float(spec.Height)});
            commands->SetScissor({0, 0, spec.Width, spec.Height});
            if (base)
            {
                commands->BindPipeline(state.Pipeline);
                commands->BindGroup(engine);
                commands->BindGroup(material);
                commands->Draw(3);
            }
            commands->EndRendering();
            if (texture->GetResource()->GetDesc().MipLevels > 1)
                commands->GenerateMips(texture->GetResource());
            device->Submit(commands);
            state.Schedule.Complete(frame, time, requests);
            state.StreamedExtents        = std::move(extents);
            state.DetailChanged          = false;
            state.LastMaterialParameters = parameters;
            visiting.erase(id);
            visited.insert(id);
            return true;
        };
        // Resolving the producer material may discover further texture dependencies.
        auto pending = std::move(m_PendingRenderTextures);
        m_PendingRenderTextures.clear();
        for (auto id : pending)
            if (!update(update, id))
            {
                m_Assets.RecordLoadIssue(id, AssetType::Texture, std::nullopt);
                complete = false;
            }
        m_PendingRenderTextures.clear();
        return complete;
    }
} // namespace Kans
