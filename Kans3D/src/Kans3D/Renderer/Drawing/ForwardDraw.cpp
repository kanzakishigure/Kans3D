#include "kspch.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Renderer/2D/SpriteBatch.h"
#include "Kans3D/Renderer/2D/TextRenderer.h"
#include "Kans3D/Renderer/2D/UIRenderer.h"
#include "Kans3D/Renderer/Passes/ExposureBinding.h"
#include "Kans3D/Renderer/Shading/Deformation/Skinning.h"
#include "Kans3D/Renderer/Shading/Library/InternalShader.h"
#include "Kans3D/Renderer/Shading/Material/MaterialPass.h"
#include "Kans3D/Renderer/Shading/Sources/SceneShaders.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFamily.h"
#include "Kans3D/Renderer/Shading/Library/ShaderLibrary.h"
#include "Kans3D/Renderer/Shading/Pipeline/ViewPipeline.h"
#include "Kans3D/Renderer/Geometry/MeshLod.h"
#include "Kans3D/Renderer/RenderFrame.h"
#include "Kans3D/Renderer/RenderPipeline.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFault.h"
namespace Kans
{
    namespace
    {
        using namespace RenderHardware;
        // Merge only adjacent, already culled figures in this ordered colour pass.
        // Other passes still have the original mesh, bounds and pose for each owner.
        Handle<RenderHardware::Buffer> FigurePalette(RenderHardware::Device&                        device,
                                                     const RenderView&                              view,
                                                     const std::vector<MeshInstanceBatches::Batch>& groups,
                                                     size_t                                         index,
                                                     size_t                                         endOrder,
                                                     uint32_t&                                      count)
        {
            const auto& first    = view.Draws[view.MaterialOrder[groups[index].First].DrawIndex];
            const auto& sprite   = *first.Sprite;
            const auto  stride   = first.SkinPose->Palette.size() + 1;
            const auto  limits   = device.GetBufferLimits();
            const auto  capacity = (std::min)(limits.MaxBufferBytes, limits.MaxStorageBytes) / sizeof(glm::mat4);
            const auto  fits     = [&](const ViewShaderDraw& draw) {
                return draw.Sprite && draw.SkinPose && draw.SkinPose->Palette.size() + 1 == stride &&
                       draw.Mesh == first.Mesh && draw.Material == first.Material && draw.Section == first.Section &&
                       draw.Lod == first.Lod && draw.ViewMode == SceneViewMode::Lit && !draw.Parameters &&
                       draw.Stencil == ModelStencilMode::Disabled && !draw.CastShadows &&
                       draw.ReceiveShadows == first.ReceiveShadows && draw.Sprite->Unlit && !draw.Sprite->PlaneSlot &&
                       !draw.Sprite->Parameters && !draw.Sprite->CustomWord && !draw.Sprite->Glow &&
                       draw.Sprite->Facing == SpriteFacing {} && draw.Sprite->OrderedSurface == sprite.OrderedSurface &&
                       draw.Sprite->Rect == sprite.Rect && draw.Sprite->Repeat == sprite.Repeat &&
                       draw.Sprite->Color == sprite.Color && glm::mat3(draw.Transform) == glm::mat3(1) &&
                       draw.Transform[0].w == 0 && draw.Transform[1].w == 0 && draw.Transform[2].w == 0 &&
                       draw.Transform[3].w == 1;
            };
            size_t end = index;
            while (end < groups.size() && groups[end].First < endOrder && groups[end].Rest.empty() &&
                   (end - index + 1) * stride < capacity)
            {
                const auto& item = view.MaterialOrder[groups[end].First];
                if (item.Text || item.UI || !fits(view.Draws[item.DrawIndex]))
                    break;
                ++end;
            }
            if (end - index < 2)
                return {};
            std::vector<glm::mat4> packed;
            packed.reserve((end - index) * stride + 1);
            for (size_t i = index; i < end; ++i)
            {
                const auto& draw = view.Draws[view.MaterialOrder[groups[i].First].DrawIndex];
                packed.push_back(draw.Transform);
                const auto& pose = draw.SkinPose->Palette;
                packed.insert(packed.end(), pose.begin(), pose.end());
            }
            auto& header      = packed.emplace_back(0.f);
            header[0][0]      = glm::uintBitsToFloat(uint32_t(stride));
            header[3][3]      = -2719.f;
            const auto bytes  = packed.size() * sizeof(glm::mat4);
            auto       buffer = device.CreateBuffer({bytes, BufferUsage::Storage, MemoryUsage::Upload});
            buffer->Write(0, packed.data(), bytes);
            count = uint32_t(end - index);
            return buffer;
        }

        struct SceneDrawData
        {
            glm::mat4 ViewProjection {1}, Transform {1}, DeviceClip {1};
            glm::vec4 ViewPos {0}, Settings {0};
        };
        template<class T>
        void BindDrawGroup(RenderFrame&                    frame,
                           CommandList&                    commands,
                           const Handle<BindGroupLayout>&  layout,
                           const T&                        data,
                           Handle<RenderHardware::Texture> texture = {},
                           Handle<Sampler>                 sampler = {})
        {
            const auto range = frame.AllocateUniforms(commands, sizeof(T));
            range.Buffer->Write(range.Offset, &data, sizeof(T));
            BindGroupDesc group;
            group.Layout = layout;
            group.Entries.push_back({0, range.Buffer, 0, sizeof(T), {}, {}});
            if (texture)
                group.Entries.push_back({1, {}, 0, 0, std::move(texture), std::move(sampler)});
            commands.BindGroup(frame.UniformStorage->Group(*frame.GetDevice(), group), {uint32_t(range.Offset)});
        }
        template<class F>
        void ForEachSection(const ModelInstance& instance, const GpuMesh& mesh, F&& action)
        {
            const size_t first = instance.AllSections ? 0 : instance.Section;
            const size_t end   = instance.AllSections ? mesh.Sections.size() : first + 1;
            for (size_t i = first; i < end && i < mesh.Sections.size(); ++i)
            {
                auto part        = instance;
                part.Section     = static_cast<uint32_t>(i);
                part.AllSections = false;
                action(part, mesh.Sections[i]);
            }
        }
    } // namespace

    struct DrawPreparationCache
    {
        struct Box
        {
            Bounds World;
            size_t Order;
            bool   operator==(const Box& other) const
            {
                return Order == other.Order && World.Min == other.World.Min && World.Max == other.World.Max;
            }
        };
        struct BatchInput
        {
            size_t    Index = 0;
            uintptr_t Mesh = 0, Material = 0, Program = 0, Surface = 0;
            uint64_t  Entity = 0, InstanceRoot = 0;
            uint32_t  Section = 0, Flags = 0, Render = 0;
            bool      operator==(const BatchInput& other) const
            {
                return std::tie(
                           Index, Mesh, Material, Program, Surface, Entity, InstanceRoot, Section, Flags, Render) ==
                       std::tie(other.Index,
                                other.Mesh,
                                other.Material,
                                other.Program,
                                other.Surface,
                                other.Entity,
                                other.InstanceRoot,
                                other.Section,
                                other.Flags,
                                other.Render);
            }
        };
        struct BatchEntry
        {
            std::vector<BatchInput>                               Inputs;
            std::shared_ptr<const RenderFrame::MaterialOverlap>   Overlaps;
            std::shared_ptr<const RenderFrame::MaterialBatchList> Batches;
        };
        uint64_t                                            World = 0;
        std::vector<Box>                                    Boxes, PendingBoxes;
        std::shared_ptr<const RenderFrame::MaterialOverlap> Overlaps;
        std::vector<BatchInput>                             PendingInputs;
        std::array<BatchEntry, 16>                          Batches;
        struct ObjectRecord
        {
            TemporalState::Key   Identity;
            AssetID              Material;
            uint64_t             Generation = 0;
            uintptr_t            Mesh = 0, Bindings = 0, Program = 0;
            Bounds               World;
            EngineObjectUniforms Uniforms;
            bool                 Valid = false;
        };
        struct UniformTable
        {
            std::vector<ObjectRecord>                      Objects;
            RenderHardware::Handle<RenderHardware::Buffer> Buffer;
            uint64_t                                       Frame = 0;
        };
        std::array<UniformTable, 2> UniformTables;
    };

    bool RenderFrame::IncludesSection(UUID entity, UUID instanceRoot, const GpuMesh* mesh, uint32_t section) const
    {
        return View.Highlights.Isolate.empty() ||
               (mesh && section < mesh->Sections.size() &&
                World.IsIsolated(View.Highlights, entity, instanceRoot, mesh->Sections[section].MaterialSlot));
    }

    void RenderFrame::PrepareDrawLists()
    {
        KANS_PROFILE_SCOPE("Prepare scene draw lists");
        const char* cacheSwitch = std::getenv("KANS_RENDER_DRAW_CACHE");
        auto&       storage     = Output.m_DrawPreparation;
        if (View.CacheDrawPreparation && (!cacheSwitch || std::string_view(cacheSwitch) != "0"))
        {
            if (!storage || storage->World != World.GetIdentity())
            {
                storage        = std::make_shared<DrawPreparationCache>();
                storage->World = World.GetIdentity();
            }
        }
        else
            storage.reset();
        DrawCache = storage.get();
        CameraBatches.reset();
        DrawOverlaps.reset();
        CameraGeometry.clear();
        CameraMaterials.reset();
        CameraCullSource = {};
        CameraCullTable  = {};
        if (!View.Highlights.Isolate.empty())
        {
            View.Draws.erase(std::remove_if(View.Draws.begin(),
                                            View.Draws.end(),
                                            [&](const auto& draw) {
                                                return !IncludesSection(draw.EntityID,
                                                                        draw.InstanceRoot,
                                                                        GetMesh(draw.Mesh, false),
                                                                        draw.Section);
                                            }),
                             View.Draws.end());
            // Legacy geometry submissions may cover all sections: split before filtering.
            std::vector<ViewGeometryDraw> geometry;
            for (const auto& draw : View.Geometry)
                if (const auto* mesh = GetMesh(draw.Mesh, false))
                    for (uint32_t section = 0; section < mesh->Sections.size(); ++section)
                        if ((!draw.Section || *draw.Section == section) &&
                            IncludesSection(draw.EntityID, 0, mesh, section))
                        {
                            auto part    = draw;
                            part.Section = section;
                            geometry.push_back(std::move(part));
                        }
            View.Geometry = std::move(geometry);
            View.Sprites.clear();
            View.SpriteBatches.clear();
            View.ImmediateOrder.erase(
                std::remove_if(View.ImmediateOrder.begin(),
                               View.ImmediateOrder.end(),
                               [](const auto& item) { return item.Kind != ViewImmediateKind::Skybox; }),
                View.ImmediateOrder.end());
        }
        struct MaterialState
        {
            const GpuMaterialBindings* Bindings = nullptr;
            const GpuShader*           Shader   = nullptr;
            bool                       Surface = true, Instances = false;
            uint8_t Features = 0;
        };
        struct PreparedMesh
        {
            const GpuMesh*                  Mesh = nullptr;
            std::shared_ptr<StaticGeometry> Geometry;
            bool                            GeometryResolved = false;
        };
        std::array<std::unordered_map<AssetID, MaterialState>, 2> materials;
        std::map<MeshKey, PreparedMesh>                           meshes;
        const bool gpuCamera = GpuCulling && GpuMeshCulling::Fits(*GetDevice(), View.Draws.size());
        const bool poolGeometry = gpuCamera && GetDevice()->GetIndirectCapabilities().MaxDrawCount > 1;
        if (MeshLodsEnabled && std::any_of(View.Draws.begin(), View.Draws.end(), [](const auto& draw) {
                return draw.CullScreenSize > 0.f;
            }))
            View.Draws.erase(std::remove_if(View.Draws.begin(),
                                            View.Draws.end(),
                                            [&](const auto& draw) {
                                                if (draw.CullScreenSize <= 0.f)
                                                    return false;
                                                const auto* mesh   = GetMesh(draw.Mesh, false);
                                                const auto  bounds = mesh && !draw.SkinPose ?
                                                                         mesh->LocalBounds.Transformed(draw.Transform) :
                                                                     draw.HasWorldBounds ?
                                                                         draw.WorldBounds :
                                                                         draw.LocalBounds.Transformed(draw.Transform);
                                                return DetailCulled(draw.CullScreenSize, bounds);
                                            }),
                             View.Draws.end());
        PreparedDrawAssets.clear();
        // A lone section has no external occluder. For pooled views require a
        // large section to amortize compute, then keep the smaller occluders
        // with it to avoid splitting material batches and running both culls.
        const auto threshold = poolGeometry ? (std::max)(128u, uint32_t(View.ClusterThreshold)) :
                                              uint32_t(View.ClusterThreshold);
        auto mode = View.ClusterCulling.value_or(ClusterMode::Off);
        if (mode == ClusterMode::Auto &&
            (View.Draws.size() < 2 || !View.Geometry.empty() || Samples != 1))
            mode = ClusterMode::Off;
        bool thresholdMet = false;
        const bool             streamTextures = Assets() && Assets()->IsStreamingTextures();
        glm::mat4              streamingViewProjection(1.f);
        float                  streamingProjectionScale = 0.f;
        const Frustum scatterFrustum(CameraCullProjection(false));
        std::optional<Frustum> streamingFrustum;
        if (streamTextures)
        {
            const auto& camera      = View.Scene.sceneCamera;
            const auto  projection  = camera.camera.GetProjectionMatrix();
            streamingViewProjection = projection * camera.viewMatrix;
            streamingFrustum.emplace(CameraCullProjection(false));
            streamingProjectionScale =
                std::abs(projection[1][1]) * float(View.Viewport.y) * std::exp2(-MaterialMipBias);
        }
        if (DrawCache && Assets())
        {
            DrawAssetRevision = Assets()->GetAssetManager().GetChangeRevision();
            PreparedDrawAssets.resize(View.Draws.size());
        }
        for (size_t i = 0; i < View.Draws.size(); ++i)
        {
            auto& draw                 = View.Draws[i];
            draw.InstanceMesh          = nullptr;
            draw.InstanceBindings      = nullptr;
            draw.InstanceShader        = nullptr;
            draw.InstanceProgram       = 0;
            draw.InstanceOrdered       = true;
            draw.GpuCull               = false;
            const auto [mesh, newMesh] = meshes.try_emplace(draw.Mesh);
            if (newMesh)
                mesh->second.Mesh = GetMesh(draw.Mesh, false);
            const bool debug                   = draw.ViewMode != SceneViewMode::Lit;
            const auto [material, newMaterial] = materials[debug].try_emplace(draw.Material);
            auto& state                        = material->second;
            if (newMaterial)
            {
                state.Bindings = GetBindings(draw.Material, debug);
                if (!debug && state.Bindings && IsStandardShader(state.Bindings->Shader))
                    state.Features = state.Bindings->StandardFeatures();
                if (const auto assigned = View.MaterialResources.find(draw.Material);
                    assigned != View.MaterialResources.end())
                    state.Surface =
                        !assigned->second.Shader || assigned->second.Shader->Domain == ShaderDomain::Surface;
                else if (Assets() && draw.Material.IsValid())
                {
                    // Domain checks must not upload custom surface shaders just for a debug view.
                    const auto product = Assets()->GetAssetManager().Request<MaterialDataAsset>(draw.Material);
                    if (product.IsReady() && !IsStandardShader(product.Asset->GetData().Shader))
                    {
                        const auto shader =
                            Assets()->GetAssetManager().Request<ShaderDataAsset>(product.Asset->GetData().Shader);
                        state.Surface = !shader.IsReady() || shader.Asset->GetData().Domain == ShaderDomain::Surface;
                    }
                }
                if (!state.Surface && Assets())
                    Assets()->WarnMaterialDomain(draw.Material, false);
                if (state.Surface && state.Bindings && Assets())
                    try
                    {
                        const auto* shader = state.Shader = GetShader(draw.Material, state.Bindings->Shader);
                        state.Instances =
                            shader && shader->Domain == ShaderDomain::Surface &&
                            std::none_of(shader->Passes.begin(),
                                         shader->Passes.end(),
                                         [&](const auto& pass) {
                                             return pass.Tag == "AfterMain" && state.Bindings->PassEnabled(pass.Name);
                                         }) &&
                            Assets()->GetInstancedProgram(shader->Program);
                    }
                    catch (const MissingShader&)
                    {
                        state.Surface = false;
                    }
            }
            const auto* geometry = mesh->second.Mesh;
            draw.Ready = state.Surface && geometry && draw.Section < geometry->Sections.size() && state.Bindings;
            if (!draw.Ready)
                continue;
            if (streamTextures && !state.Bindings->Textures.empty() &&
                TextureDemandDue(uint64_t(draw.EntityID) + uint64_t(draw.InstanceRoot) + draw.Section + i * 3,
                                 Output.GetFrameNumber()))
            {
                const auto bounds = draw.SkinPose && draw.HasWorldBounds ?
                                        draw.WorldBounds :
                                        geometry->LocalBounds.Transformed(draw.Transform);
                if (streamingFrustum->Intersects(bounds))
                    Assets()->WantMaterialTextures(
                        *state.Bindings,
                        ProjectedMeshScreenSize(bounds, streamingViewProjection, streamingProjectionScale),
                        geometry->UvSpan);
            }
            draw.Lod = MeshLodFor(*geometry,
                                  draw.Mesh,
                                  draw.EntityID,
                                  draw.InstanceRoot,
                                  draw.Transform,
                                  draw.SkinPose ? draw.WorldBounds : Bounds {},
                                  draw.Section);
            HasSelectedLods |= draw.Lod != 0;
            draw.LocalBounds = geometry->Sections[draw.Section].LocalBounds;
            draw.Render      = state.Bindings->Render;
            auto features = state.Features;
            if (draw.Parameters)
                for (const auto& parameter : *draw.Parameters)
                    if (parameter.Resolved && parameter.RuntimeOverride)
                    {
                        if (parameter.Parameter == "SubsurfaceWeight")
                            features = (features & ~StandardSubsurface) | (parameter.Value[0] > 0 ? StandardSubsurface : 0);
                        if (parameter.Parameter == "TransmissionEnabled")
                            features = (features & ~StandardTransmission) | (parameter.Value[0] >= .5f ? StandardTransmission : 0);
                    }
            draw.Scatter = !draw.Sprite && (features & StandardSubsurface) && !(features & StandardTransmission) &&
                           Samples == 1 && !debug && !View.CapturingProbe && !View.CapturingIrradiance &&
                           View.Pipeline == "Forward" && draw.Render.AlphaMode == MaterialAlphaMode::Opaque &&
                           IsStandardShader(state.Bindings->Shader) && draw.ViewMode == SceneViewMode::Lit;
            if (draw.Scatter && !scatterFrustum.Intersects(draw.HasWorldBounds ? draw.WorldBounds :
                                                           draw.LocalBounds.Transformed(draw.Transform)))
            {
                draw.Scatter = false;
                // Prepare the rigid Standard variants at material load. No attachments,
                // draws or history are needed until the receiver is visible.
                if (newMaterial && state.Shader && !geometry->Skin && !View.Environment.Fog.Enabled)
                {
                    using RenderHardware::Format;
                    Output.Diffusion.Prepare(*GetDevice());
                    const auto& sun = View.Scene.dirLight;
                    const bool covered = View.DepthPrepass ||
                        (View.Scene.HasDirectionalLight && sun.Shadows.Enabled &&
                         sun.Shadows.Method == ShadowMethod::RayTraced && World.Settings.RayTracedShadows.Enabled);
                    if (covered)
                    {
                        MaterialPassData depth;
                        depth.Render = draw.Render;
                        depth.DepthPrepass = true;
                        depth.ColorFormats = {Format::RGBA16Float};
                        depth.DepthProgram = state.Shader->PrepareStandardDepthNormals(false, false);
                        if (depth.DepthProgram)
                            PrepareMaterialDrawPipeline(*Assets(), *state.Shader, *geometry, depth);
                    }
                    MaterialPassData pass;
                    pass.Render = draw.Render;
                    pass.PrepassCovered = covered;
                    pass.Scatter = true;
                    pass.ColorFormats = {Format::RGBA16Float, Format::RGBA16Float,
                                         Format::RGBA16Float, Format::RGBA8Unorm};
                    for (size_t j = 1; j < Output.GetColors().size(); ++j)
                        pass.ColorFormats.push_back(Output.GetColors()[j]->GetDesc().PixelFormat);
                    PrepareMaterialDrawPipeline(*Assets(), *state.Shader, *geometry, pass);
                }
            }
            HasSubsurface |= draw.Scatter;
            if (View.CapturingIrradiance)
                draw.Render.DoubleSided = true;
            if (!PreparedDrawAssets.empty() && state.Shader && !draw.Mesh.Stream && !geometry->Skin &&
                geometry->MorphTargets.empty() && !draw.Parameters)
                PreparedDrawAssets[i] = {geometry, state.Bindings, state.Shader};
            // Published products before v11 have no meshlet stream. Keep the derived data in memory only.
            if (mode != ClusterMode::Off && !geometry->MeshletCount && geometry->DeferredSource &&
                IsStandardShader(state.Bindings->Shader) && !IsTransparentMaterial(draw.Render.AlphaMode))
                geometry->UploadMeshlets(BuildMeshlets(geometry->DeferredSource->GetGeometry()));
            const auto count = mode == ClusterMode::Off ? 0u : geometry->SectionMeshlets(draw.Section, draw.Lod);
            if (count && !draw.Sprite && !draw.Scatter && View.Pipeline == "Forward" && !debug && state.Shader &&
                IsStandardShader(state.Bindings->Shader) && draw.Stencil == ModelStencilMode::Disabled &&
                (draw.Render.AlphaMode == MaterialAlphaMode::Opaque ||
                 draw.Render.AlphaMode == MaterialAlphaMode::Mask))
            {
                if (geometry->Deformed && !geometry->EnsureBuffers())
                    continue;
                if (geometry->Meshlets)
                {
                    if (ClusterMeshes.empty())
                        ClusterMeshes.resize(View.Draws.size());
                    ClusterMeshes[i] = geometry;
                    thresholdMet |= count >= threshold;
                    if (!GpuCulling)
                    {
                        if (ClusterSource.empty())
                            ClusterSource.resize(View.Draws.size());
                        ClusterSource[i] = GpuMeshInstance::Make(draw.Transform, {}, 1, nullptr);
                    }
                    // Fold topology into the existing draw preparation traversal. Transforms for GPU
                    // instances come from the dirty-slot camera source and do not invalidate this table.
                    auto mixKey = [&](uint64_t word) { ClusterKey = (ClusterKey ^ word) * 1099511628211ull; };
                    mixKey(i);
                    mixKey(reinterpret_cast<uintptr_t>(geometry->Meshlets.get()));
                    mixKey(uint64_t(draw.EntityID));
                    mixKey(std::hash<AssetID>{}(draw.Material));
                    mixKey(gpuCamera);
                    mixKey(state.Instances);
                    mixKey(uint64_t(draw.Section) << 16 | uint64_t(draw.Lod) << 8 | uint64_t(draw.Render.DoubleSided));
                    const auto caps = GetDevice()->GetIndirectCapabilities();
                    if (!caps.FirstInstance || !caps.MultiDraw || !caps.DrawCount)
                        continue;
                }
            }
            if (state.Instances && !geometry->Skin && geometry->MorphTargets.empty() && !draw.Parameters)
            {
                draw.InstanceMesh     = geometry;
                draw.InstanceBindings = state.Bindings;
                draw.InstanceShader   = state.Shader;
                draw.InstanceProgram  = reinterpret_cast<uintptr_t>(state.Shader->Program.get());
                // Authored positions may leave the mesh bounds, and display shaders can split the scope.
                const bool standard  = IsStandardShader(state.Bindings->Shader);
                draw.InstanceOrdered = !standard || debug || IsTransparentMaterial(draw.Render.AlphaMode) ||
                                       (draw.Sprite && View.Sorting.Active());
                draw.GpuCull         = !draw.Sprite && gpuCamera && standard && !draw.InstanceOrdered &&
                               !state.Bindings->Blocks.empty() && draw.Stencil == ModelStencilMode::Disabled &&
                               (draw.Render.AlphaMode == MaterialAlphaMode::Opaque ||
                                draw.Render.AlphaMode == MaterialAlphaMode::Mask);
                if (poolGeometry && draw.GpuCull)
                {
                    auto& prepared = mesh->second;
                    if (!prepared.GeometryResolved)
                    {
                        prepared.Geometry         = Assets()->GetStaticGeometry(draw.Mesh, *geometry);
                        prepared.GeometryResolved = true;
                    }
                    if (CameraGeometry.empty())
                        CameraGeometry.resize(View.Draws.size());
                    CameraGeometry[i] = {geometry, prepared.Geometry};
                }
            }
        }
        if (mode == ClusterMode::Auto && !thresholdMet)
            ClusterMeshes.clear();
    }

    RenderFrame::DrawAssets RenderFrame::GetDrawAssets(const RenderView& view, size_t index, size_t& hits) const
    {
        // A publication can replace a draw-list fallback before recording.
        // The published asset revision sends subsequent draws through live resolution.
        if (&view == &View && index < PreparedDrawAssets.size() && PreparedDrawAssets[index].Mesh &&
            DrawAssetRevision == Assets()->GetAssetManager().GetChangeRevision())
        {
            ++hits;
            return PreparedDrawAssets[index];
        }

        const auto& draw     = view.Draws[index];
        const auto* mesh     = GetMesh(draw.Mesh, false);
        const auto* bindings = GetBindings(draw.Material, draw.ViewMode != SceneViewMode::Lit);
        return {mesh, bindings, bindings ? GetShader(draw.Material, bindings->Shader) : nullptr};
    }

    UniformRange
    RenderFrame::CachedObjectUniforms(size_t index, bool gpu, size_t stride, const glm::vec4& materialRender)
    {
        const auto eligible = [](const ViewShaderDraw& draw) {
            return !draw.Sprite && draw.EntityID != UUID(0) && draw.InstanceMesh && !draw.Mesh.Stream &&
                   !draw.SkinPose && !draw.Parameters;
        };
        if (!DrawCache || !eligible(View.Draws[index]))
            return {};
        using namespace RenderHardware;
        auto& table = DrawCache->UniformTables[gpu ? 1 : 0];
        if (table.Frame != Output.GetFrameNumber())
        {
            KANS_PROFILE_SCOPE("Validate cached object uniforms");
            const auto device = GetDevice();
            const auto limit  = (std::min)(size_t(UINT32_MAX), size_t(device->GetBufferLimits().MaxBufferBytes));
            if (View.Draws.size() > limit / stride)
                return {};
            bool changed = !table.Buffer || table.Objects.size() != View.Draws.size();
            table.Objects.resize(View.Draws.size());
            for (size_t i = 0; i < View.Draws.size(); ++i)
            {
                const auto& draw   = View.Draws[i];
                auto&       record = table.Objects[i];
                if (!eligible(draw) || (gpu && !draw.GpuCull))
                {
                    changed |= record.Valid;
                    record = {};
                    continue;
                }
                const auto&              render = draw.Render;
                const glm::vec4          state {float(render.AlphaMode),
                                                render.AlphaCutoff,
                                                float(render.DoubleSided),
                                                render.ReceiveShadows && draw.ReceiveShadows ? 0.f : 1.f};
                const auto identity = TemporalState::ObjectKey(draw);
                const auto mesh     = reinterpret_cast<uintptr_t>(draw.InstanceMesh);
                const auto bindings = reinterpret_cast<uintptr_t>(draw.InstanceBindings);
                if (record.Valid && record.Identity == identity && record.Material == draw.Material &&
                    record.Generation == draw.HistoryIdentity && record.Mesh == mesh && record.Bindings == bindings &&
                    record.Program == draw.InstanceProgram && record.World.Min == draw.WorldBounds.Min &&
                    record.World.Max == draw.WorldBounds.Max && record.Uniforms.Transform == draw.Transform &&
                    record.Uniforms.MaterialRender == state)
                {
                    ++DrawPreparation.ObjectHits;
                    continue;
                }
                ++DrawPreparation.ObjectBuilds;
                changed = true;
                record  = {identity,
                           draw.Material,
                           draw.HistoryIdentity,
                           mesh,
                           bindings,
                           draw.InstanceProgram,
                           draw.WorldBounds,
                           {draw.Transform, gpu ? glm::mat4(1) : draw.NormalMatrix(), state},
                           true};
            }
            if (changed)
            {
                // Submitted bind groups own the previous uniform buffer until retirement.
                table.Buffer.reset();
                std::vector<uint8_t> bytes(table.Objects.size() * stride);
                for (size_t i = 0; i < table.Objects.size(); ++i)
                    if (table.Objects[i].Valid)
                        std::memcpy(
                            bytes.data() + i * stride, &table.Objects[i].Uniforms, sizeof(EngineObjectUniforms));
                auto buffer = device->CreateBuffer({bytes.size(), BufferUsage::Uniform, MemoryUsage::Upload});
                buffer->Write(0, bytes.data(), bytes.size());
                table.Buffer = std::move(buffer);
            }
            table.Frame = Output.GetFrameNumber();
        }
        const auto& record = table.Objects[index];
        return record.Valid && record.Uniforms.MaterialRender == materialRender ?
                   UniformRange {table.Buffer, index * stride} :
                   UniformRange {};
    }

    glm::mat4 RenderFrame::CameraCullProjection(bool jitter) const
    {
        using namespace RenderHardware;
        EngineFrameUniforms frame {};
        const auto&         camera = View.Scene.sceneCamera;
        frame.ViewProjection       = DeviceProjection(camera.camera.GetProjectionMatrix() * camera.viewMatrix,
                                                      GetDevice()->GetCoordinateConventions());
        if (jitter)
            ApplyTemporalUniforms(frame);
        return frame.ViewProjection;
    }

    void RenderFrame::PrepareCameraCulling(RenderGraph& graph)
    {
        KANS_PROFILE_SCOPE("Prepare camera culling");
        if (!GpuCulling || (ClusterMeshes.empty() &&
            std::none_of(View.Draws.begin(), View.Draws.end(), [](const auto& draw) { return draw.GpuCull; })))
            return;
        auto&                        source = GpuCulling->Camera;
        if (Assets() && GetDevice()->GetBindlessTextureLimit())
        {
            CameraBatches.reset();
            CameraMaterials = std::make_shared<CameraMaterialSlots>(View.Draws.size());
            std::unordered_map<AssetID, std::shared_ptr<BindlessMaterial>> slots;
            for (size_t i = 0; i < View.Draws.size(); ++i)
            {
                const auto& draw = View.Draws[i];
                if (!draw.GpuCull)
                    continue;
                const auto [it, inserted] = slots.try_emplace(draw.Material);
                if (inserted)
                {
                    if (draw.Material.IsValid() && !View.MaterialResources.count(draw.Material))
                    {
                        const auto product = Assets()->GetAssetManager().Request<MaterialDataAsset>(draw.Material);
                        // A pending project shader can replace Standard between preparation and recording.
                        if (!product.IsReady() || !IsStandardShader(product.Asset->GetData().Shader))
                            continue;
                    }
                    it->second =
                        Assets()->GetBindlessMaterial(*draw.InstanceShader, *draw.InstanceBindings, MaterialMipBias);
                }
                (*CameraMaterials)[i] = it->second;
            }
        }
        std::vector<GpuMeshInstance> instances(View.Draws.size());
        for (size_t i = 0; i < View.Draws.size(); ++i)
        {
            const auto& draw = View.Draws[i];
            if (draw.GpuCull || (!ClusterMeshes.empty() && ClusterMeshes[i]))
                instances[i] = GpuMeshInstance::Make(draw.Transform,
                                                     draw.HasWorldBounds ? draw.WorldBounds :
                                                                           draw.LocalBounds.Transformed(draw.Transform),
                                                     draw.SectionCount,
                                                     source.Previous(i));
            // The affine inverse-transpose's final lane is unused by Standard's mat3 normal transform.
            if (draw.Scatter && draw.GpuCull)
                instances[i].Matrices.NormalMatrix[3][0] = float(i + 1);
            if (const auto* material = CameraMaterial(i))
                instances[i].Matrices.NormalMatrix[3][3] = float(material->Index);
            else if (draw.GpuCull)
                instances[i].Matrices.NormalMatrix[3][3] = 1.0f;
        }
        CameraCullSource = source.Update(graph, *GetDevice(), std::move(instances));
    }

    const RenderFrame::MaterialBatchList& RenderFrame::GetCameraBatches()
    {
        if (!CameraBatches)
            CameraBatches = MaterialBatches(View, nullptr, false, false, bool(CameraMaterials));
        return *CameraBatches;
    }

    const std::shared_ptr<StaticGeometry>& RenderFrame::GetCameraGeometry(size_t index, const GpuMesh& mesh) const
    {
        static const std::shared_ptr<StaticGeometry> empty;
        return index < CameraGeometry.size() && CameraGeometry[index].Mesh == &mesh ? CameraGeometry[index].Geometry :
                                                                                      empty;
    }

    void CameraCullSubmission::Flush()
    {
        if (!m_Shader)
            return;
        // Pool chunks contain the canonical static layout. The commands already
        // carry each mesh's section range, so no cached mesh pointer is needed.
        static const GpuMesh canonicalMesh;
        if (!m_Data.ClusterIndices)
            m_Data.SetCullDraw(m_Cull->EndDraw(m_Draw));
        m_Frame.Complete &= RecordBoundMaterialDraw(*m_Frame.Assets(), m_Commands, *m_Shader, canonicalMesh, m_Data);
        // Cluster draws bypass the camera cull readback that accounts for other GPU batches.
        if (m_Data.ClusterIndices)
            ++(m_Data.DepthPrepass ? m_Frame.Stats.PrepassDrawCalls : m_Frame.Stats.DrawCalls);
        m_Shader = nullptr;
    }

    void CameraCullSubmission::Append(const MeshInstanceBatches::Batch& batch,
                                      const GpuMesh&                    mesh,
                                      const GpuShader&                  shader,
                                      MaterialPassData&                 data,
                                      const glm::vec4&                  objectRender)
    {
        const auto& view    = m_Frame.View;
        const auto& item    = view.MaterialOrder[batch.First];
        const auto& shared   = m_Frame.GetCameraGeometry(item.DrawIndex, mesh);
        const auto* geometry = m_Cull->MaxDrawCount() > 1 ? shared.get() : nullptr;
        const auto  section  = mesh.IndexRange(data.Section, data.Lod);
        if (!geometry)
        {
            Flush();
            if (!data.ClusterIndices)
                data.SetCullDraw(m_Cull->Add(
                batch,
                [&](size_t i) { return view.MaterialOrder[i].DrawIndex; },
                section.FirstIndex,
                section.IndexCount,
                bool(data.BindlessGroup),
                data.Lod, mesh.SectionMeshlets(data.Section, data.Lod)));
            m_Frame.Complete &= RecordBoundMaterialDraw(*m_Frame.Assets(), m_Commands, shader, mesh, data);
            if (data.ClusterIndices)
                ++(data.DepthPrepass ? m_Frame.Stats.PrepassDrawCalls : m_Frame.Stats.DrawCalls);
            return;
        }
        const bool bindless = bool(data.BindlessGroup);
        auto       render   = objectRender;
        if (bindless)
            render.y = 0; // The shader reads the cutoff from each instance's material row.
        // Shader, chunk, descriptor and all varying pipeline/engine state must agree.
        // The remaining engine resources and attachment formats are fixed in a rendering scope.
        if (!m_Shader || m_Data.Geometry->Indices != geometry->Indices || m_Shader != &shader ||
            bool(m_Data.ClusterIndices) != bool(data.ClusterIndices) ||
            (data.ClusterIndices && (m_Data.IndirectOffset + m_Data.IndirectCommands * m_Data.IndirectStride != data.IndirectOffset ||
             uint64_t(m_Data.IndirectCommands) + data.IndirectCommands > m_Cull->MaxDrawCount())) ||
            m_Draw.Commands == m_Cull->MaxDrawCount() || m_Data.BindlessGroup != data.BindlessGroup ||
            m_Data.StandardMask != data.StandardMask ||
            (!bindless && m_Data.MaterialGroup != data.MaterialGroup) || m_ObjectRender != render ||
            m_Data.Render.TemporalResponse != data.Render.TemporalResponse || m_Data.FrameOffset != data.FrameOffset ||
            m_Data.DepthProgram != data.DepthProgram || m_Data.PrepassCovered != data.PrepassCovered ||
            m_Data.AmbientOcclusion != data.AmbientOcclusion || m_Data.Reflections != data.Reflections ||
            m_Data.WriteStencil != data.WriteStencil)
        {
            Flush();
            m_Shader        = &shader;
            m_Data          = data;
            m_Data.Geometry = shared;
            m_ObjectRender  = render;
            m_Draw          = m_Cull->BeginDraw();
            if (data.ClusterIndices) m_Data.IndirectCommands = 0;
        }
        if (m_Retained.insert(geometry).second)
            m_Commands.Retain(shared);
        if (data.ClusterIndices)
        {
            m_Data.IndirectCommands += data.IndirectCommands;
            return;
        }
        m_Cull->Append(
            m_Draw,
            batch,
            [&](size_t i) { return view.MaterialOrder[i].DrawIndex; },
            section.FirstIndex + geometry->FirstIndex,
            section.IndexCount,
            geometry->VertexOffset,
            bindless,
            data.Lod, mesh.SectionMeshlets(data.Section, data.Lod));
    }

    std::shared_ptr<const RenderFrame::MaterialBatchList> RenderFrame::MaterialBatches(const RenderView&       view,
                                                                                       const MaterialSurfaces* surfaces,
                                                                                       bool requireSurface,
                                                                                       bool uncoveredOnly,
                                                                                       bool bindless)
    {
#ifdef TRACY_ENABLE
        ZoneNamedN(grouping, "Group scene instances", TracyIsStarted);
#endif
        const bool specialize = bindless && Assets() && !Assets()->ForceStandardUber;
        // Moving a draw across different bindings can change the winner at equal depth.
        // Find overlapping bounds once and preserve their original submission order.
        using Box                = DrawPreparationCache::Box;
        const auto collectBounds = [&](std::vector<Box>& boxes) {
            boxes.clear();
            boxes.reserve(view.MaterialOrder.size());
            for (size_t i = 0; i < view.MaterialOrder.size(); ++i)
            {
                const auto& item = view.MaterialOrder[i];
                if (item.Text || item.UI || item.AlwaysOnTop)
                    continue;
                const auto& draw = view.Draws[item.DrawIndex];
                if (!draw.InstanceMesh || draw.InstanceOrdered)
                    continue;
                const auto bounds =
                    draw.HasWorldBounds ? draw.WorldBounds : draw.LocalBounds.Transformed(draw.Transform);
                boxes.push_back({bounds, i});
            }
        };
        const auto findOverlaps = [&](std::vector<Box> boxes) {
            KANS_PROFILE_SCOPE("Find overlapping draw bounds");
            MaterialOverlap result;
            if (std::any_of(boxes.begin(), boxes.end(), [](const Box& box) {
                    return !box.World.IsValid() || !std::isfinite(box.World.Min.x) || !std::isfinite(box.World.Max.x);
                }))
            {
                result.KeepOrder = true;
                return result;
            }
            std::sort(
                boxes.begin(), boxes.end(), [](const Box& a, const Box& b) { return a.World.Min.x < b.World.Min.x; });
            // A highly overlapping scene can make a sweep quadratic. In that case
            // keep submission order and still combine consecutive matches.
            const auto budget = boxes.size() * 192;
            // Count X-axis candidates without walking a dense pair set.
            if (boxes.size() > 192)
            {
                size_t candidates = 0;
                for (size_t i = 0; i < boxes.size(); ++i)
                {
                    const auto begin = boxes.begin() + i + 1;
                    const auto end =
                        std::upper_bound(begin, boxes.end(), boxes[i].World.Max.x, [](float x, const Box& box) {
                            return x < box.World.Min.x;
                        });
                    candidates += size_t(end - begin);
                    if (candidates > budget)
                    {
                        result.KeepOrder = true;
                        return result;
                    }
                }
            }
            for (size_t i = 0; i < boxes.size(); ++i)
            {
                const auto& a = boxes[i];
                for (size_t j = i + 1; j < boxes.size() && a.World.Max.x >= boxes[j].World.Min.x; ++j)
                {
                    const auto& b = boxes[j];
                    if (a.World.Max.y >= b.World.Min.y && b.World.Max.y >= a.World.Min.y &&
                        a.World.Max.z >= b.World.Min.z && b.World.Max.z >= a.World.Min.z)
                        result.Pairs.push_back({(std::max)(a.Order, b.Order), (std::min)(a.Order, b.Order)});
                }
            }
            std::sort(result.Pairs.begin(), result.Pairs.end());
            return result;
        };
        auto* cache   = &view == &View ? DrawCache : nullptr;
        auto  overlap = &view == &View ? DrawOverlaps : nullptr;
        if (!overlap)
        {
            if (cache)
            {
                collectBounds(cache->PendingBoxes);
                if (cache->Overlaps && cache->Boxes == cache->PendingBoxes)
                    ++DrawPreparation.OverlapHits;
                else
                {
                    auto rebuilt = findOverlaps(cache->PendingBoxes);
                    if (!cache->Overlaps || cache->Overlaps->KeepOrder != rebuilt.KeepOrder ||
                        cache->Overlaps->Pairs != rebuilt.Pairs)
                        cache->Overlaps = std::make_shared<MaterialOverlap>(std::move(rebuilt));
                    cache->Boxes.swap(cache->PendingBoxes);
                    ++DrawPreparation.OverlapBuilds;
                }
                overlap = cache->Overlaps;
            }
            else
            {
                std::vector<Box> boxes;
                collectBounds(boxes);
                overlap = std::make_shared<MaterialOverlap>(findOverlaps(std::move(boxes)));
                ++DrawPreparation.OverlapBuilds;
            }
            if (&view == &View)
                DrawOverlaps = overlap;
        }
        const auto&            overlaps = *overlap;
        std::optional<Frustum> velocityFrustum;
        if (requireSurface && GpuCulling)
            velocityFrustum.emplace(CameraCullProjection(false));
        const auto velocityVisible = [&](const ViewShaderDraw& draw) {
            return !velocityFrustum || !draw.GpuCull ||
                   velocityFrustum->Intersects(draw.HasWorldBounds ? draw.WorldBounds :
                                                                     draw.LocalBounds.Transformed(draw.Transform));
        };
        DrawPreparationCache::BatchEntry* entry = nullptr;
        if (!view.LayerLights && !view.LayerColours && !view.Sorting.Masked && cache &&
            (!surfaces || surfaces == &PrepassDraws || surfaces == &VelocitySurfaceDraws))
        {
            KANS_PROFILE_SCOPE("Validate cached material batches");
            // Each variant has its own material coverage and visibility requirements.
            const size_t kind = size_t(surfaces != nullptr) | size_t(requireSurface) << 1 | size_t(uncoveredOnly) << 2 |
                                size_t(bindless) << 3;
            entry             = &cache->Batches[kind];
            auto& inputs      = cache->PendingInputs;
            inputs.clear();
            inputs.reserve(view.MaterialOrder.size());
            const auto renderFlags = [](const MaterialRenderState& render) {
                return uint32_t(render.AlphaMode) | uint32_t(render.DoubleSided) << 8 |
                       uint32_t(render.ReceiveShadows) << 9 | uint32_t(render.TemporalResponse) << 10;
            };
            for (const auto& item : view.MaterialOrder)
            {
                DrawPreparationCache::BatchInput input;
                input.Index  = item.DrawIndex;
                input.Flags  = uint32_t(item.Text) | uint32_t(item.UI) << 1 | uint32_t(item.AlwaysOnTop) << 2;
                input.Render = renderFlags(item.Render);
                if (!item.Text && !item.UI && !item.AlwaysOnTop)
                {
                    const auto& draw    = view.Draws[item.DrawIndex];
                    const auto* surface = surfaces ? surfaces->Get(item.DrawIndex) : nullptr;
                    input.Mesh          = reinterpret_cast<uintptr_t>(draw.InstanceMesh);
                    input.Material      = reinterpret_cast<uintptr_t>(draw.InstanceBindings);
                    input.Program       = draw.InstanceProgram;
                    input.Surface       = surface ? reinterpret_cast<uintptr_t>(surface->Material.get()) : 0;
                    input.Entity        = uint64_t(draw.EntityID);
                    input.InstanceRoot  = uint64_t(draw.InstanceRoot);
                    input.Section       = draw.Section;
                    input.Flags |= uint32_t(draw.Scatter) << 29 | uint32_t(draw.InstanceOrdered) << 3 | uint32_t(draw.GpuCull) << 4 |
                                   uint32_t(surface != nullptr) << 5 |
                                   uint32_t(uncoveredOnly && PrepassDraws.Get(item.DrawIndex)) << 6 |
                                   uint32_t(bindless && CameraMaterial(item.DrawIndex)) << 7 |
                                   uint32_t(draw.ViewMode) << 8 | uint32_t(draw.Stencil) << 16 |
                                   uint32_t(draw.ReceiveShadows) << 20 | uint32_t(velocityVisible(draw)) << 21 |
                                   uint32_t(draw.Ready) << 22 |
                                   (specialize && CameraMaterial(item.DrawIndex) ?
                                        uint32_t(CameraMaterial(item.DrawIndex)->Features) << 23 : 0u);
                    input.Render |= renderFlags(draw.Render) << 16;
                }
                inputs.push_back(input);
            }
            if (entry->Overlaps == overlap && entry->Inputs == inputs)
            {
                ++DrawPreparation.BatchHits;
                return SelectMaterialBatchLods(view, entry->Batches);
            }
        }
        KANS_PROFILE_SCOPE("Group and sort draw batches");
        auto                pair = overlaps.Pairs.begin();
        std::vector<size_t> groupByOrder(view.MaterialOrder.size(), SIZE_MAX);
        auto                result  = std::make_shared<MaterialBatchList>();
        auto&               batches = result->Ordered;
        ++DrawPreparation.BatchBuilds;
        const auto finish = [&] {
            if (!surfaces && &view == &View)
                for (size_t i = 0; i < batches.Groups.size(); ++i)
                {
                    const auto& item = view.MaterialOrder[batches.Groups[i].First];
                    if (item.Text || item.UI || item.AlwaysOnTop || IsTransparentMaterial(item.Render.AlphaMode))
                        continue;
                    const auto& draw = view.Draws[item.DrawIndex];
                    if (!draw.Ready || draw.ViewMode != SceneViewMode::Lit)
                        continue;
                    result->Depth.push_back(i);
                    if (draw.GpuCull && item.Render.AlphaMode == MaterialAlphaMode::Opaque)
                        result->Seed.push_back(i);
                }
            if (entry)
            {
                entry->Inputs.swap(cache->PendingInputs);
                entry->Overlaps = overlap;
                entry->Batches  = result;
            }
            return SelectMaterialBatchLods(view, result);
        };
        for (size_t i = 0; i < view.MaterialOrder.size(); ++i)
        {
            const auto& item    = view.MaterialOrder[i];
            const auto* surface = surfaces ? surfaces->Get(item.DrawIndex) : nullptr;
            const auto  begin   = pair;
            while (pair != overlaps.Pairs.end() && pair->first == i)
                ++pair;
            if (requireSurface &&
                (!surface || item.Text || item.UI || item.AlwaysOnTop || IsTransparentMaterial(item.Render.AlphaMode) ||
                 (uncoveredOnly && PrepassDraws.Get(item.DrawIndex))))
                continue;
            if (item.Text || item.UI || item.AlwaysOnTop)
            {
                batches.Add(i);
                continue;
            }

            const auto& draw = view.Draws[item.DrawIndex];
            // Velocity preserves GD1's visibility-dependent CPU transform history.
            if (!velocityVisible(draw))
                continue;
            const auto*    material = bindless ? CameraMaterial(item.DrawIndex) : nullptr;
            const uint32_t state =
                uint32_t(draw.ViewMode) | uint32_t(draw.Stencil) << 8 | uint32_t(draw.Scatter) << 15 | uint32_t(draw.ReceiveShadows) << 16 |
                uint32_t(surface != nullptr) << 17 | uint32_t(draw.GpuCull) << 18 | uint32_t(bool(material)) << 19 |
                (material ?
                     uint32_t(draw.Render.AlphaMode) << 20 | uint32_t(draw.Render.DoubleSided) << 24 |
                         uint32_t(draw.Render.ReceiveShadows) << 25 | uint32_t(draw.Render.TemporalResponse) << 26 |
                         (specialize ? uint32_t(material->Features) << 28 : 0u) :
                     0);
            if (view.LayerLights || view.LayerColours ||
                (draw.Sprite && view.Sorting.Get({draw.EntityID, draw.Sprite->Part}).Interaction))
            {
                batches.Add(i);
                continue;
            }
            groupByOrder[i] = batches.Add(i,
                                          {draw.InstanceMesh,
                                           material ? nullptr : draw.InstanceBindings,
                                           draw.Section,
                                           state,
                                           surface ? surface->Material.get() : nullptr},
                                          draw.InstanceOrdered || overlaps.KeepOrder,
                                          [&](size_t candidate) {
                                              return std::none_of(begin, pair, [&](const auto& overlap) {
                                                  return groupByOrder[overlap.second] != SIZE_MAX &&
                                                         groupByOrder[overlap.second] > candidate;
                                              });
                                          });
        }
        if (overlaps.KeepOrder || batches.Groups.size() < 2)
            return finish();
        // A pair of intersecting bounds may contain equal-depth primitives. Keep
        // both groups at their prior positions so their winner is unchanged.
        std::vector<bool> fixed(batches.Groups.size(), false);
        for (const auto& [later, earlier] : overlaps.Pairs)
        {
            const auto a = groupByOrder[later], b = groupByOrder[earlier];
            if (a != SIZE_MAX && b != SIZE_MAX && a != b)
                fixed[a] = fixed[b] = true;
        }
        std::map<std::pair<uintptr_t, uint32_t>, uint32_t> pipelines;
        std::unordered_map<const void*, uint32_t>          materials, meshes;
        std::vector<uint64_t>                              keys(view.MaterialOrder.size());
        size_t                                             start   = 0;
        const auto                                         sortRun = [&](size_t end) {
            if (end > start + 1)
                std::stable_sort(batches.Groups.begin() + start,
                                 batches.Groups.begin() + end,
                                 [&](const auto& a, const auto& b) { return keys[a.First] < keys[b.First]; });
        };
        for (size_t i = 0; i < batches.Groups.size(); ++i)
        {
            const auto  index = batches.Groups[i].First;
            const auto& item  = view.MaterialOrder[index];
            const auto* draw  = item.Text || item.UI || item.AlwaysOnTop ? nullptr : &view.Draws[item.DrawIndex];
            if (fixed[i] || !draw || draw->InstanceOrdered || !draw->InstanceProgram)
            {
                sortRun(i);
                start = i + 1;
                continue;
            }
            const auto*    material      = bindless ? CameraMaterial(item.DrawIndex) : nullptr;
            const uint32_t variant       = MaterialVariant(draw->GpuCull, bool(material),
                                                           surfaces && surfaces->Get(item.DrawIndex),
                                                           specialize && material ? material->Features : 0);
            const uint32_t pipelineState = uint32_t(item.Render.DoubleSided) | uint32_t(item.Render.AlphaMode) << 1 |
                                           uint32_t(item.Render.TemporalResponse) << 5 | uint32_t(draw->Stencil) << 8;
            const auto pipeline =
                pipelines.try_emplace(std::make_pair(draw->InstanceProgram, pipelineState), uint32_t(pipelines.size()))
                    .first->second;
            const auto materialID =
                material ? 0 : materials.try_emplace(draw->InstanceBindings, uint32_t(materials.size())).first->second;
            const auto mesh = meshes.try_emplace(draw->InstanceMesh, uint32_t(meshes.size())).first->second;
            keys[index]     = MaterialSortKey(variant, pipeline, materialID, mesh);
        }
        sortRun(batches.Groups.size());
        return finish();
    }

    bool RenderFrame::HasMaterialPass(const RenderView& view, const std::string& tag)
    {
        if (!Assets())
            return false;
        const ViewShaderDraw* previous = nullptr;
        for (const auto& item : view.MaterialOrder)
        {
            if (item.Text || item.UI)
                continue;
            const auto& draw = view.Draws[item.DrawIndex];
            if (!draw.Ready)
                continue;
            // All sprites on a page share the same enabled passes.
            if (previous && previous->Material == draw.Material && previous->ViewMode == draw.ViewMode)
                continue;
            previous             = draw.Sprite ? &draw : nullptr;
            const auto* bindings = GetBindings(draw.Material, draw.ViewMode != SceneViewMode::Lit);
            const auto* shader   = bindings ? GetShader(draw.Material, bindings->Shader) : nullptr;
            if (shader && std::any_of(shader->Passes.begin(), shader->Passes.end(), [&](const auto& pass) {
                    return pass.Tag == tag && bindings->PassEnabled(pass.Name);
                }))
                return true;
        }
        return false;
    }

    void RenderFrame::DrawShaderMaterials(
        RenderHardware::CommandList&                                                       commandList,
        const std::function<void(const RenderHardware::Handle<RenderHardware::Texture>&)>& sampled,
        const std::string&                                                                 tag,
        const RenderView*                                                                  suppliedView,
        RenderHardware::Handle<RenderHardware::CommandList>*                               finalPost,
        std::optional<bool>                                                                transparentOnly,
        GpuMeshCullPass*                                                                   cull,
        size_t                                                                             firstOrder,
        size_t                                                                             endOrder)
    {
        KANS_PROFILE_SCOPE("Record materials, skinning uploads, uniforms and descriptors");
        const auto& view = suppliedView ? *suppliedView : View;
        if (view.MaterialOrder.empty())
            return;
        const auto& ready   = view.MaterialOrder;
        const bool  primary = !suppliedView && tag.empty();
        bool        shared  = primary && (cull || transparentOnly == true || PrepassDraws.ByDraw.empty());
        if (primary && !shared && !CameraMaterials)
        {
            // Mixed prepass coverage changes the pipeline sort key for opaque draws.
            // Uniform coverage gives the same groups and relative order as the prepass.
            bool covered = false, uncovered = false;
            for (const auto& item : ready)
            {
                if (item.Text || item.UI || item.AlwaysOnTop || view.Draws[item.DrawIndex].InstanceOrdered)
                    continue;
                if (PrepassDraws.Get(item.DrawIndex))
                    covered = true;
                else
                    uncovered = true;
            }
            shared = !covered || !uncovered;
        }
        const auto localBatches =
            shared ? nullptr : MaterialBatches(view, tag.empty() && !suppliedView ? &PrepassDraws : nullptr);
        const auto&                   batches = (shared ? GetCameraBatches() : *localBatches).Ordered;
        std::vector<InstanceMatrices> matrices;
        auto*               commands = &commandList;
        EngineFrameUniforms frame = View.LightingUniforms ? *View.LightingUniforms : MakeLightingUniforms(View.Scene);
        // Contact depth is available only for the opaque single-sample scene pass.
        if (!ContactDepth)
        {
            frame.DirectionalRadiance.w = 0;
            for (auto& light : frame.PointRadiance)
                light.w = 0;
            for (auto& light : frame.SpotScales)
                light.z = 0;
        }
        const auto coordinates = Services.GetDevice()->GetCoordinateConventions();
        frame.View                      = View.Scene.sceneCamera.viewMatrix;
        frame.Projection                = View.Scene.sceneCamera.camera.GetProjectionMatrix();
        frame.ViewProjection            = DeviceProjection(frame.Projection * frame.View, coordinates);
        frame.Projection                = DeviceProjection(frame.Projection, coordinates);
        if (!suppliedView && tag.empty())
            ApplyTemporalUniforms(frame);
        frame.InverseView               = glm::inverse(frame.View);
        frame.InverseProjection         = glm::inverse(frame.Projection);
        frame.CameraPosition   = glm::vec4(View.Scene.sceneCamera.Position, 1.0f);
        frame.Time             = View.Time;
        const float rotation   = glm::radians(View.Environment.Rotation);
        if (AmbientOcclusion && View.Environment.AmbientOcclusion.BentNormals && !suppliedView && tag.empty())
        {
            frame.Padding[0] = 1.f / View.Viewport.x;
            frame.Padding[1] = 1.f / View.Viewport.y;
        }
        frame.EnvironmentInfo  = {View.Environment.DiffuseIntensity,
                                  View.Environment.SpecularIntensity,
                                  std::cos(rotation),
                                  std::sin(rotation)};
        frame.LightingInfo.y   = View.GetPostProcessSettings().Exposure;
        using namespace RenderHardware;
        const size_t alignment   = Services.GetDevice()->GetBufferBindingAlignment(BindingType::UniformBuffer);
        const auto   align       = [alignment](size_t n) { return (n + alignment - 1) / alignment * alignment; };
        const size_t frameStride = align(sizeof(frame)), objectStride = align(sizeof(EngineObjectUniforms));
        const auto   inPhase = [&](const ViewReadyDraw& item) {
            return !transparentOnly || *transparentOnly == view.InSortedPass(item);
        };
        // Ordered instances are consecutive. Split only the runs crossed by a particle.
        const auto overlapsRange = [&](const MeshInstanceBatches::Batch& batch) {
            return batch.First < endOrder &&
                   (batch.First >= firstOrder || (!batch.Rest.empty() && batch.Rest.back() >= firstOrder));
        };
        size_t                       frameSlots = 0, objectSlots = 0;
        std::optional<SceneViewMode> previousMode;
        for (const auto& batch : batches.Groups)
        {
            const auto& item = ready[batch.First];
            if (!overlapsRange(batch) || item.Text || item.UI || !inPhase(item))
                continue;
            ++objectSlots;
            const auto mode = view.Draws[item.DrawIndex].ViewMode;
            if (view.LayerLights || view.LayerColours || !previousMode || *previousMode != mode)
                ++frameSlots;
            previousMode = mode;
        }
        // Each draw owns disjoint immutable ranges until command/frame retirement.
        const auto frameUpload = frameSlots ?
                                     AllocateUniforms(commandList, frameStride * frameSlots, bool(View.GPUExposure)) :
                                     UniformRange {};
        const auto objectUpload =
            objectSlots ? AllocateUniforms(commandList, objectStride * objectSlots) : UniformRange {};
        auto       frames = frameUpload.Buffer, objects = objectUpload.Buffer;
        const bool writeTemporalMasks = TemporalMasks != uint32_t(-1) && tag.empty() && !suppliedView;
        bool scattering = false;
        const auto materialTarget     = [&](LoadOp load, bool hdr, bool invalidate = false) {
            auto target = SceneTarget(load, hdr);
            if (scattering)
                for (size_t i = 0; i < Scattering.size(); ++i)
                    target.Colors.insert(target.Colors.begin() + 1 + i, {Scattering[i], {}, load});
            if (invalidate)
                target.Colors.push_back({Output.GetNormalRoughness(), {}, load});
            if (writeTemporalMasks)
                target.Colors.push_back({SceneGraph->Texture(TemporalMasks), {}, load});
            return target;
        };
        const bool deferToneMapping = DeferToneMapping || writeTemporalMasks;
        // Keep one colour space through a mixed transparent stack. Resolving and then
        // undoing the tone map at each sprite both clips highlights and breaks runs.
        const bool displaySprites = !deferToneMapping && view.Sorting.Active() && !view.LayerColours && !Fog &&
                                    std::all_of(ready.begin(), ready.end(), [&](const auto& item) {
                                        if (item.UI || item.Text)
                                            return true;
                                        const auto& draw = view.Draws[item.DrawIndex];
                                        return draw.Sprite && draw.Sprite->Unlit && !draw.Sprite->PlaneSlot &&
                                               IsTransparentMaterial(item.Render.AlphaMode) &&
                                               !view.Sorting.Get({draw.EntityID, draw.Sprite->Part}).Interaction;
                                    });
        bool rendering = false,
             hdr       = writeTemporalMasks || ((deferToneMapping || HasBackgroundColor()) && PostProcessHDR);
        bool invalidatingNormals = false;
        std::unordered_set<const BindlessMaterial*> bindlessTextures;
        auto resolve                = [&](RenderHardware::CommandList& output) {
            KANS_FRAME_STAT(output.SetDrawCategory(RenderHardware::DrawCategory::Post);)
            Services.GetToneMapping().Record(
                *Services.GetDevice(),
                output,
                HDR(),
                Colors(),
                frame.LightingInfo.y,
                false,
                View.GetPostProcessSettings().ToneMapping,
                View.GetPostProcessSettings().ColorGrading,
                View.Assets && View.GetPostProcessSettings().ColorGrading.LUT.IsValid() ?
                    View.Assets->GetTextureResource(View.GetPostProcessSettings().ColorGrading.LUT) :
                    RenderHardware::Handle<RenderHardware::Texture> {},
                View.GPUExposure);
        };
        CameraCullSubmission submissions(*this, *commands, cull);
        auto beginTarget = [&](bool nextHDR, bool invalidate = false, bool scatter = false) {
            if (rendering && nextHDR == hdr && invalidatingNormals == invalidate && scattering == scatter)
                return;
            submissions.Flush();
            if (rendering)
                commands->EndRendering();
            if (hdr && !nextHDR)
                resolve(*commands);
            if (nextHDR && !hdr)
            {
                KANS_FRAME_STAT(commands->SetDrawCategory(RenderHardware::DrawCategory::Post);)
                Services.GetToneMapping().Record(
                    *Services.GetDevice(),
                    *commands,
                    Colors()[0],
                    {HDR()},
                    frame.LightingInfo.y,
                    true,
                    View.GetPostProcessSettings().ToneMapping,
                    View.GetPostProcessSettings().ColorGrading,
                    View.Assets && View.GetPostProcessSettings().ColorGrading.LUT.IsValid() ?
                        View.Assets->GetTextureResource(View.GetPostProcessSettings().ColorGrading.LUT) :
                        RenderHardware::Handle<RenderHardware::Texture> {},
                    View.GPUExposure);
            }
            hdr = nextHDR;
            invalidatingNormals = invalidate;
            scattering = scatter;
            auto target         = materialTarget(LoadOp::Load, hdr, invalidate);
            commands->BeginRendering(target);
            bindlessTextures.clear();
            commands->SetViewport({0, 0, float(View.Viewport.x), float(View.Viewport.y), 0, 1});
            commands->SetScissor({0, 0, View.Viewport.x, View.Viewport.y});
            rendering = true;
        };
        const auto           environment = GetMaterialEnvironment();
        size_t               range = 0, frameRange = 0;
        std::optional<float> uploadedDebugView;
        const auto           litFrame = frame;
        MeshInstanceBatches::Batch partial {};
        for (size_t groupIndex = 0; groupIndex < batches.Groups.size(); ++groupIndex)
        {
            const auto& group = batches.Groups[groupIndex];
            if (!overlapsRange(group) || !inPhase(ready[group.First]))
                continue;
            const auto* selected = &group;
            if (group.First < firstOrder || (!group.Rest.empty() && group.Rest.back() >= endOrder))
            {
                partial.First = std::max(firstOrder, group.First);
                partial.Rest.assign(std::upper_bound(group.Rest.begin(), group.Rest.end(), partial.First),
                                    std::lower_bound(group.Rest.begin(), group.Rest.end(), endOrder));
                selected = &partial;
            }
            const auto& batch = *selected;
            const auto& item = ready[batch.First];
            if (View.EffectiveAA == AntiAliasing::TAA && item.AlwaysOnTop && (item.Text || item.UI))
                continue; // Overlay text/UI uses the unjittered display-size continuation.
            if (item.UI)
            {
                if (!tag.empty())
                    continue;
                submissions.Flush();
                beginTarget(true);
                KANS_FRAME_STAT(commands->SetDrawCategory(RenderHardware::DrawCategory::UI);)
                Services.GetUIRenderer().Draw(*commands,
                                              view.UIs[item.DrawIndex],
                                              frame.ViewProjection,
                                              materialTarget(LoadOp::Load, true),
                                              View.Viewport);
                continue;
            }
            if (item.Text)
            {
                if (!tag.empty())
                    continue;
                submissions.Flush();
                beginTarget(true);
                KANS_FRAME_STAT(commands->SetDrawCategory(RenderHardware::DrawCategory::Transparent);)
                auto text      = view.Texts[item.DrawIndex];
                text.MaskInteraction = view.Sorting.Get({text.EntityID, SortPart::Text}).Interaction;
                if (text.MaskInteraction)
                    Services.GetSpriteBatch().WriteMask(*commands,
                                                        materialTarget(LoadOp::Load, true),
                                                        view,
                                                        {text.EntityID, SortPart::Text},
                                                        frame.ViewProjection);
                text.Transform = TextWorldTransform(
                    text.Style, text.Transform, View.Scene.sceneCamera.Position, View.Scene.sceneCamera.viewMatrix);
                Services.GetTextRenderer().Draw(*commands,
                                                text,
                                                frame.ViewProjection,
                                                materialTarget(LoadOp::Load, true),
                                                false,
                                                {},
                                                0,
                                                0,
                                                false,
                                                UniformStorage,
                                                0,
                                                false,
                                                ClusterLights);
                ++Stats.DrawCalls;
                Stats.Triangles += text.Layout->Get().Glyphs.size() * 2;
                continue;
            }
            const auto& draw = view.Draws[item.DrawIndex];
            const auto [mesh, bindings, shader] = [&] {
                KANS_PROFILE_SCOPE("Resolve forward draw assets");
                return GetDrawAssets(view, item.DrawIndex, DrawPreparation.ForwardAssetHits);
            }();
            if (!mesh || draw.Section >= mesh->Sections.size() || !bindings || !shader ||
                shader->Domain != ShaderDomain::Surface)
                continue;
            if (!tag.empty() &&
                (!draw.Ready ||
                 std::none_of(shader->Passes.begin(), shader->Passes.end(), [&, bindings = bindings](const auto& pass) {
                    return pass.Tag == tag && bindings->PassEnabled(pass.Name);
                })))
                continue;
            const auto* prepass = Samples == 1 && tag.empty() && !suppliedView ? PrepassDraws.Get(item.DrawIndex) : nullptr;
            auto        render    = item.Render;
            const float debugView = draw.ViewMode == SceneViewMode::BaseColor      ? 1.0f :
                                    draw.ViewMode == SceneViewMode::Normals        ? 2.0f :
                                    draw.ViewMode == SceneViewMode::Wireframe      ? 3.0f :
                                    draw.ViewMode == SceneViewMode::ShadowCascades ? 4.0f :
                                    View.CapturingIrradiance ? 7.0f :
                                    draw.ViewMode == SceneViewMode::IndirectDiffuse ? 6.0f :
                                    draw.ViewMode == SceneViewMode::ReflectionProbeWeights ? 5.0f :
                                                                                     0.0f;
            if (view.LayerLights || view.LayerColours || !uploadedDebugView || *uploadedDebugView != debugView)
            {
                frame           = litFrame;
                frame.DebugView = debugView;
                if (view.LayerLights || view.LayerColours)
                {
                    const auto  mask  = World.LayersOf(draw.EntityID);
                    const auto& scene = view.Scene;
                    // The unused scale lanes carry two exact 16-bit halves for clustered receivers.
                    frame.DirectionalScales.y = -1.f;
                    frame.DirectionalScales.z = float(mask & 65535u);
                    frame.DirectionalScales.w = float(mask >> 16);
                    if (!(scene.dirLight.RenderLayers & mask))
                    {
                        frame.DirectionalRadiance = frame.DirectionalSpecular = glm::vec4(0);
                        frame.DirectionalDirection                            = glm::vec4(0);
                    }
                    for (size_t i = 0; i < scene.pointLights.size() && i < EnginePointUniformLimit; ++i)
                        if (!(scene.pointLights[i].RenderLayers & mask))
                        {
                            frame.PointRadiance[i] = frame.PointSpecular[i] = glm::vec4(0);
                            if (i < EngineLightCount)
                                frame.LightDiffuse[i] = frame.LightColors[i] = glm::vec4(0);
                        }
                    for (size_t i = 0; i < scene.spotLights.size() && i < EngineSpotLightLimit; ++i)
                        if (!(scene.spotLights[i].RenderLayers & mask))
                            frame.SpotRadianceInner[i] = glm::vec4(0, 0, 0, frame.SpotRadianceInner[i].w);
                    for (size_t i = 0; i < scene.areaLights.size() && i < EngineAreaLightLimit; ++i)
                        if (!(scene.areaLights[i].RenderLayers & mask))
                            frame.AreaRadiance[i] = glm::vec4(0);
                    if (view.LayerColours)
                    {
                        auto hash =
                            (view.SortingColours ?
                                 uint32_t(view.Sorting.Get({draw.EntityID, draw.Sprite ? draw.Sprite->Part : draw.Part})
                                              .Layer +
                                          1) :
                                 mask) *
                            2654435761u;
                        hash ^= hash >> 16;
                        frame.DebugView = 8;
                        frame.DirectionalRadiance =
                            glm::vec4(
                                float(hash & 255u), float((hash >> 8) & 255u), float((hash >> 16) & 255u), 255.f) /
                            255.f;
                    }
                }
                if (draw.ViewMode == SceneViewMode::Wireframe)
                {
                    // The wireframe diagnostic intentionally retains its phase-one appearance.
                    frame.LightingInfo.x = EngineLightCount;
                    frame.LightingInfo.z = 0;
                    for (uint32_t i = 0; i < EngineLightCount; ++i)
                    {
                        frame.PointPositions[i] = glm::vec4(View.Scene.pointLight.Position, 1);
                        frame.PointRadiance[i]  = glm::vec4(
                            LightRadiance(View.Scene.pointLight,
                                          ToCandela(View.Scene.pointLight.Intensity, View.Scene.pointLight.Unit)),
                            0);
                        frame.PointRanges[i / 4][i % 4]        = 0;
                        frame.PointDiffuseScales[i / 4][i % 4] = 1;
                        frame.PointSpecular[i]                 = glm::vec4(1);
                    }
                    frame.DirectionalDirection = frame.DirectionalAmbient = glm::vec4(0);
                }
                if (uploadedDebugView)
                    ++frameRange;
                frame.DirectionalAmbient.w = View.Environment.SurfaceWetness;
                frames->Write(frameUpload.Offset + frameRange * frameStride, &frame, sizeof(frame));
                uploadedDebugView = frame.DebugView;
            }
            const bool gpu = cull && draw.GpuCull && bindings == draw.InstanceBindings && shader == draw.InstanceShader;
            const auto*          bindless = gpu ? CameraMaterial(item.DrawIndex) : nullptr;
            const auto           firstGroup = groupIndex;
            MaterialPassData     pass;
            if (primary && draw.Sprite && mesh->Skin && draw.SkinPose && !draw.SkinPose->Palette.empty() &&
                mesh->MorphTargets.empty() && !view.LayerLights && !view.LayerColours && !view.Sorting.Masked &&
                IsTransparentMaterial(render.AlphaMode) && IsStandardShader(bindings->Shader))
            {
                pass.Palette =
                    FigurePalette(*GetDevice(), view, batches.Groups, groupIndex, endOrder, pass.FigureCount);
                groupIndex += pass.FigureCount - 1;
            }
            EngineObjectUniforms object;
            object.Transform      = pass.FigureCount > 1 ? glm::mat4(1) : draw.Transform;
            object.MaterialRender = {float(render.AlphaMode),
                                     render.AlphaCutoff,
                                     render.DoubleSided ? 1.0f : 0.0f,
                                     render.ReceiveShadows && draw.ReceiveShadows ? 0.0f : 1.0f};
            if (Samples > 1 && !MSAAResolved && render.AlphaMode == MaterialAlphaMode::Mask)
                object.MaterialRender.x = 4.0f;
            if (Samples > 1 && !MSAAResolved && render.AlphaMode == MaterialAlphaMode::Dithered)
                object.MaterialRender.x = 5.0f;
            const bool scatter = primary && draw.Scatter && Scattering[0] && draw.ViewMode == SceneViewMode::Lit;
            if (scatter)
                object.MaterialRender.y = float(item.DrawIndex + 1);
            auto objectUniform = !scatter && primary && mesh == draw.InstanceMesh && bindings == draw.InstanceBindings &&
                                         shader == draw.InstanceShader ?
                                     CachedObjectUniforms(item.DrawIndex, gpu, objectStride, object.MaterialRender) :
                                     UniformRange {};
            if (!objectUniform.Buffer)
            {
                object.NormalMatrix = gpu ? glm::mat4(1) : draw.NormalMatrix();
                // Sprite quads use negative mode values and replace vertex colour.
                // Ribbons keep their own UVs, normals and gradient.
                if (draw.RibbonOrder && !draw.RibbonLit)
                    object.NormalMatrix[3][3] = .5f;
                objectUniform       = {objects, objectUpload.Offset + range * objectStride};
                objects->Write(objectUniform.Offset, &object, sizeof(object));
            }
            if (primary && !Assets()->ForceStandardUber && IsStandardShader(bindings->Shader))
                pass.StandardMask = bindless ? bindless->Features : bindings->StandardFeatures(draw.Parameters.get());
            if (!gpu && !batch.Rest.empty())
            {
                pass.Instances = UploadInstanceMatrices(*UniformStorage, *GetDevice(), batch, matrices, [&](size_t i) {
                    const auto&      part = view.Draws[ready[i].DrawIndex];
                    InstanceMatrices value {part.Transform, part.NormalMatrix()};
                    if (scatter)
                        value.NormalMatrix[3][0] = float(ready[i].DrawIndex + 1);
                    return value;
                });
                pass.InstanceData   = &matrices;
                pass.InstanceRender = object.MaterialRender;
            }
            pass.MaterialParameters = View.MaterialParameters;
            pass.MaterialMipBias    = MaterialMipBias;
            pass.ReuseMaterialPreparation = DrawCache && !draw.Parameters;
            if (mesh->Skin && !pass.Palette)
                pass.Palette = Assets()->GetSkinningPalette(draw.SkinPose, mesh);
            pass.Frame              = frames;
            if (draw.ViewMode == SceneViewMode::Lit)
                pass.ClusterLights = ClusterLights;
            pass.ProbeList = View.ProbeList;
            pass.VolumeList = View.VolumeList;
            pass.VolumeTextures = View.VolumeTextures;
            pass.ProbeAtlas = View.ProbeAtlas;
            pass.Object             = objectUniform.Buffer;
            pass.UniformStorage     = UniformStorage;
            pass.FrameOffset        = frameUpload.Offset + frameRange * frameStride;
            pass.ObjectOffset       = objectUniform.Offset;
            pass.Shadows            = View.Shadows;
            pass.Environment        = environment;
            if (prepass && !IsTransparentMaterial(item.Render.AlphaMode) &&
                (IsStandardShader(bindings->Shader) ||
                 std::any_of(shader->Passes.begin(), shader->Passes.end(), [bindings = bindings](const auto& p) {
                     return p.Tag == "DepthNormals" && bindings->PassEnabled(p.Name);
                 })))
                pass.AmbientOcclusion = AmbientOcclusion;
            else if (primary && View.Environment.AmbientOcclusion.BentNormals && IsTransparentMaterial(item.Render.AlphaMode))
                pass.AmbientOcclusion = AmbientOcclusion;
            if (draw.ViewMode == SceneViewMode::Lit && prepass && !IsTransparentMaterial(item.Render.AlphaMode))
                pass.Reflections = Reflections;
            if (!suppliedView && tag.empty() && !IsTransparentMaterial(item.Render.AlphaMode))
            {
                pass.ContactDepth = ContactDepth;
                pass.ShadowMask = ShadowMask;
                pass.Thickness = scatter && ShadowMask ? RayThickness(Output.RayShadows) : nullptr;
                pass.ShadowSlices = ShadowSlices;
            }
            pass.EnvironmentSampler = Services.GetMaterialEnvironmentSampler();
            pass.AreaLighting       = View.AreaLighting;
            pass.Fog                = draw.ViewMode == SceneViewMode::Lit ? Fog : nullptr;
            pass.DeferFog           = pass.Fog && View.HalfResolutionEffects && transparentOnly == false;
            // Debug views, including wireframe's lit shading, retain display output.
            const bool nextHDR = !displaySprites && (shader->OutputSpace == ShaderOutputSpace::LinearHDR || pass.Fog) &&
                                 draw.ViewMode == SceneViewMode::Lit;
            // An uncovered custom surface may replace a covered surface's depth.
            // Invalidate that older normal in the same draw, after its original
            // fragment/discard logic, without changing its color or depth state.
            const bool invalidate = Samples == 1 && Output.GetNormalRoughness() && tag.empty() && !suppliedView &&
                                    !IsTransparentMaterial(render.AlphaMode) && !prepass;
            pass.Scatter = scatter;
            beginTarget(nextHDR, invalidate, scatter);
            if ((draw.Sprite || draw.RibbonOrder) && primary)
            {
                const SortingSubject owner {draw.EntityID, draw.Sprite ? draw.Sprite->Part : draw.Part};
                pass.OrderedSprite =
                    view.Sorting.Active() && (!IsTransparentMaterial(render.AlphaMode) ||
                                              (draw.Sprite && (draw.Sprite->Glow || draw.Sprite->OrderedSurface)));
                pass.MaskInteraction = view.Sorting.Get(owner).Interaction;
                if (pass.MaskInteraction)
                {
                    submissions.Flush();
                    Services.GetSpriteBatch().WriteMask(*commands,
                                                        materialTarget(LoadOp::Load, nextHDR, invalidate),
                                                        view,
                                                        owner,
                                                        frame.ViewProjection);
                    render.TemporalResponse = MaterialTemporalResponse::Composition;
                }
            }
            pass.ColorFormats.clear();
            for (const auto& color : materialTarget(LoadOp::Load, nextHDR, invalidate).Colors)
                pass.ColorFormats.push_back(color.Target->GetDesc().PixelFormat);
            pass.InvalidatePrepassNormals = invalidate;
            pass.WriteTemporalMasks       = writeTemporalMasks;
            pass.Wireframe    = draw.ViewMode == SceneViewMode::Wireframe;
            pass.WriteStencil = draw.Stencil == ModelStencilMode::WriteReference;
            pass.Render       = render;
            if (draw.Material.IsValid() && GetShaderLibrary())
                pass.DebugName = draw.Material.ToString();
            // Normal opaque passes mask alpha. Capture needs the back-face flag there.
            pass.WriteCoverage =
                View.ClearColour.has_value() || (View.CapturingIrradiance && !IsTransparentMaterial(render.AlphaMode));
            pass.Parameters   = draw.Parameters;
            pass.Samples      = SceneTarget(LoadOp::Load, nextHDR).Colors[0].Target->GetDesc().Samples;
            pass.Section      = draw.Section;
            pass.Lod                      = draw.Lod;
            // Keep Mask/Dithered clipping in the main fragment program: LessEqual
            // admits matching depth. Surface position outputs are Invariant, and authored
            // camera passes must preserve Main's position/clip expressions. Keeping the
            // clip also preserves Mask/Dithered coverage at LessEqual.
            pass.PrepassCovered = prepass != nullptr;
            // Texture requests can finish while shadows are being built. Retain the
            // prepass's exact material descriptor (including instance overrides) so
            // Mask/Dithered coverage cannot change between the two camera draws.
            if (bindless)
            {
                pass.BindlessGroup = Assets()->GetBindlessMaterialGroup();
                pass.MaterialGroup = bindless->ClassicGroup;
                commands->Retain(CameraMaterials);
                VisitCameraBatch(batch, [&](size_t index) {
                    const auto* material = CameraMaterial(index);
                    if (!bindlessTextures.insert(material).second)
                        return;
                    size_t slot = 0;
                    for (const auto& image : material->Images)
                    {
                        ++slot;
                        if (slot == 13 ? !scatter : (slot == 12 ? !material->Transmission :
                            slot > 8 && !material->UsesSurfaceMaps && View.Environment.SurfaceWetness == 0))
                            continue;
                        commands->UseBindlessTexture(image);
                        if (sampled)
                            sampled(image);
                    }
                });
            }
            else if (pass.PrepassCovered)
                pass.MaterialGroup = prepass->Material;
            // Velocity must use the exact alpha descriptor consumed by Main, including
            // the prepass snapshot and instance overrides; asynchronous loads may replace caches.
            const GpuMaterialBindings* instance = nullptr;
            if (!pass.MaterialGroup && tag.empty() && !suppliedView && (draw.RibbonOrder || VelocityActive || sampled))
            {
                bool complete = true;
                instance      = PrepareSurfaceBindings(*Assets(), *shader, *bindings, pass, &complete);
                Complete &= complete;
            }
            if (gpu)
            {
                if (!pass.MaterialGroup)
                {
                    Complete = false;
                    continue;
                }
            }
            const auto& images = pass.PrepassCovered ? prepass->Images : instance ? instance->Images : bindings->Images;
            if (!gpu)
                submissions.Flush();
            KANS_FRAME_STAT(commands->SetDrawCategory(IsTransparentMaterial(render.AlphaMode) ?
                                                          RenderHardware::DrawCategory::Transparent :
                                                          RenderHardware::DrawCategory::Opaque);)
            bool       recorded  = false;
            uint32_t   calls     = 0;
            const auto triangles =
                uint64_t(mesh->IndexRange(draw.Section, draw.Lod).IndexCount / 3) * batch.Count() * pass.FigureCount;
            if (primary && tag.empty())
                BindClusters(item.DrawIndex, pass);
            if (gpu)
            {
                submissions.Append(batch, *mesh, *shader, pass, object.MaterialRender);
                recorded = true;
            }
            else if (tag.empty())
                Complete &= RecordMaterialDraw(
                    *Assets(), *commands, *shader, *bindings, *mesh, pass, nullptr, &recorded, &calls);
            else
                for (const auto& extra : shader->Passes)
                    if (extra.Tag == tag && bindings->PassEnabled(extra.Name))
                    {
                        uint32_t extraCalls = 0;
                        Complete &= RecordMaterialDraw(
                            *Assets(), *commands, *shader, *bindings, *mesh, pass, &extra, nullptr, &extraCalls);
                        Stats.DrawCalls += extraCalls;
                        if (extraCalls)
                            Stats.Triangles += triangles;
                    }
            if (tag.empty() && recorded)
            {
                if (draw.Sprite && primary)
                {
                    SpriteStats.QuadCount += batch.Count() * pass.FigureCount;
                    SpriteStats.DrawCalls += calls;
                }
                if (VelocityActive && !suppliedView && !IsTransparentMaterial(render.AlphaMode))
                {
                    if (bindless)
                        VisitCameraBatch(batch, [&](size_t index) {
                            VelocitySurfaceDraws.SaveBindless(view.Draws.size(), index, *CameraMaterial(index));
                        });
                    else
                        VelocitySurfaceDraws.Save(view.Draws.size(), view, batch, {pass.MaterialGroup, images});
                }
                if (!draw.GpuCull)
                {
                    View.Culling.Drawn += draw.SectionCount;
                    for (size_t i = firstGroup + 1; i <= groupIndex; ++i)
                        View.Culling.Drawn += view.Draws[ready[batches.Groups[i].First].DrawIndex].SectionCount;
                    for (auto i : batch.Rest)
                        View.Culling.Drawn += view.Draws[ready[i].DrawIndex].SectionCount;
                }
                for (const auto& extra : shader->Passes)
                    if (extra.Tag == "AfterMain" && bindings->PassEnabled(extra.Name))
                    {
                        uint32_t extraCalls = 0;
                        Complete &= RecordMaterialDraw(
                            *Assets(), *commands, *shader, *bindings, *mesh, pass, &extra, nullptr, &extraCalls);
                        Stats.DrawCalls += extraCalls;
                        if (extraCalls)
                            Stats.Triangles += triangles;
                    }
            }
            if (sampled && !bindless)
            {
                const bool limited = images.size() == 13 && View.Environment.SurfaceWetness == 0 &&
                                     (instance || !draw.Parameters) && !(instance ? instance : bindings)->UsesSurfaceMaps();
                const auto* resolved = instance ? instance : bindings;
                const bool standard = images.size() == 13 && IsStandardShader(resolved->Shader);
                for (size_t i = 0; i < (limited ? 8 : standard ? 11 : images.size()); ++i)
                    sampled(images[i]);
                if (standard && ((!instance && draw.Parameters) || resolved->UsesTransmission()))
                    sampled(images[11]);
            }
            if (calls && !gpu)
            {
                Stats.DrawCalls += calls;
                Stats.Triangles += triangles;
                Stats.TrianglesByLod[draw.Lod] += triangles;
                if (!suppliedView)
                    Stats.VisibleMeshlets +=
                        uint64_t(mesh->SectionMeshlets(draw.Section, draw.Lod)) * batch.Count() * pass.FigureCount;
            }
            ++range;
        }
        submissions.Flush();
        if (rendering)
            commands->EndRendering();
        if (View.GPUExposure && uploadedDebugView)
        {
            // All host snapshots are complete before recording their GPU writes.
            // Submit the small patch ahead of the still-unsubmitted material list.
            auto exposureCommands = Services.GetDevice()->CreateCommandList();
            exposureCommands->Retain(UniformStorage);
            PatchFrameExposure(*this,
                               *exposureCommands,
                               frames,
                               uint32_t(frameRange + 1),
                               uint32_t(frameStride),
                               uint32_t(frameUpload.Offset) + FrameExposureOffset);
            Services.GetDevice()->Submit(exposureCommands);
        }
        if (View.EffectiveAA == AntiAliasing::TAA && !hdr)
        {
            KANS_FRAME_STAT(commands->SetDrawCategory(RenderHardware::DrawCategory::Post);)
            Services.GetToneMapping().Record(
                *GetDevice(),
                *commands,
                Colors()[0],
                {HDR()},
                View.GetPostProcessSettings().Exposure,
                true,
                View.GetPostProcessSettings().ToneMapping,
                View.GetPostProcessSettings().ColorGrading,
                View.Assets && View.GetPostProcessSettings().ColorGrading.LUT.IsValid() ?
                    View.Assets->GetTextureResource(View.GetPostProcessSettings().ColorGrading.LUT) :
                    RenderHardware::Handle<RenderHardware::Texture> {},
                View.GPUExposure);
            hdr = true;
        }
        if (deferToneMapping)
            PostProcessHDR = hdr;
        if (hdr && !deferToneMapping)
        {
            if (finalPost)
            {
                const auto start = RenderClockMilliseconds();
                *finalPost = Services.GetDevice()->CreateCommandList();
                resolve(**finalPost);
                FinalPostRecordMilliseconds = RenderClockMilliseconds() - start;
            }
            else
                resolve(*commands);
        }
    }

    void RenderFrame::DrawModelGeometry(const ViewGeometryDraw& draw, RenderHardware::CommandList& commandList)
    {
        using namespace RenderHardware;
        if (!Assets())
            return;
        ModelInstance instance;
        instance.Section     = draw.Section.value_or(0);
        instance.AllSections = !draw.Section;
        const bool  normals  = draw.ShaderName == "DebugNormalShader";
        if (!normals && draw.ShaderName != "OutLineShader" && draw.ShaderName != "StencilShader")
            return;
        const bool  reconstruct    = HasSubsurface || ReconstructsHDR();
        const bool  hdrGeometry    = (Samples > 1 && !MSAAResolved && PostProcessHDR) || (Samples == 1 && reconstruct);
        const auto   geometry       = Shaders::Geometry((normals                            ? 0 :
                                                         draw.ShaderName == "OutLineShader" ? 1 :
                                                                                              2) +
                                                        3 * hdrGeometry);
        const auto*  vertex         = geometry.Vertex.c_str();
        const auto&  fragmentSource = geometry.Fragment;
        PipelineDesc desc = Services.ScenePipeline(draw.ShaderName.c_str(), vertex, fragmentSource.c_str(), false);
        if (Samples > 1 || hdrGeometry)
        {
            desc.ColorFormats.clear();
            for (const auto& color : SceneTarget(LoadOp::Load, hdrGeometry).Colors)
                desc.ColorFormats.push_back(color.Target->GetDesc().PixelFormat);
            desc.Blends.resize(desc.ColorFormats.size(), desc.Blends[0]);
        }
        if (!desc.Program)
            return;
        desc.Samples = Samples > 1 && !MSAAResolved ? Samples : 1;
        desc.DepthStencil.DepthCompare =
            draw.Mode == ModelGeometryMode::StencilOutline ? CompareOp::LessEqual : CompareOp::Less;
        desc.DepthStencil.StencilTest   = draw.Mode == ModelGeometryMode::StencilOutline;
        desc.DepthStencil.Front.Compare = desc.DepthStencil.Back.Compare = CompareOp::NotEqual;
        desc.DepthStencil.Front.Reference = desc.DepthStencil.Back.Reference = 1;
        desc.DepthStencil.Front.WriteMask = desc.DepthStencil.Back.WriteMask = 0;
        desc.Rasterizer.Cull = draw.Mode == ModelGeometryMode::BackFaces ? CullMode::Front : CullMode::None;
        if (normals)
        {
            desc.Primitive      = Topology::LineList;
            desc.VertexBindings = {{0, 28, false}};
            desc.Attributes     = {
                {0, 0, 0, VertexFormat::Float3}, {1, 0, 12, VertexFormat::Float3}, {2, 0, 24, VertexFormat::Float}};
        }
        else
        {
            desc.VertexBindings = {{0, 64, false}};
            desc.Attributes     = {{0, 0, 0, VertexFormat::Float3},
                                   {1, 0, 12, VertexFormat::Float3},
                                   {2, 0, 24, VertexFormat::Float2},
                                   {3, 0, 32, VertexFormat::Float4},
                                   {4, 0, 48, VertexFormat::Float4}};
        }
        const auto* geometryMesh = GetMesh(draw.Mesh, false);
        if (geometryMesh && geometryMesh->Skin && draw.SkinPose)
        {
            desc.Program = GetSkinnedInternalProgram(*Services.GetDevice(), draw.ShaderName, vertex, fragmentSource);
            desc.GroupLayouts.push_back(Services.GetDevice()->CreateBindGroupLayout({1, {}}));
            desc.GroupLayouts.push_back(SkinningLayout(*Services.GetDevice()));
            desc.VertexBindings.push_back({1, 32, false});
            desc.Attributes.push_back({5, 1, 0, VertexFormat::Uint4});
            desc.Attributes.push_back({6, 1, 16, VertexFormat::Float4});
        }
        auto  pipeline = Services.CachedPipeline(desc);
        auto* commands = &commandList;
        commands->BeginRendering(SceneTarget(LoadOp::Load, hdrGeometry));
        commands->SetViewport({0, 0, float(View.Viewport.x), float(View.Viewport.y)});
        commands->BindPipeline(pipeline);
        SceneDrawData data;
        data.DeviceClip     = DeviceProjection(glm::mat4(1), Services.GetDevice()->GetCoordinateConventions());
        data.ViewProjection = View.Scene.sceneCamera.camera.GetProjectionMatrix() * View.Scene.sceneCamera.viewMatrix;
        data.ViewPos        = glm::vec4(View.Scene.sceneCamera.Position, 1);
        if (hdrGeometry)
        {
            data.Settings.w = ToneMappingPass::EffectiveExposure(View.GetPostProcessSettings().Exposure);
            data.Settings.z = reconstruct ? float(View.GetPostProcessSettings().ToneMapping) : 0;
        }
        if (const GpuMesh* mesh = geometryMesh)
            ForEachSection(instance, *mesh, [&](const auto& part, const auto& section) {
                if (!mesh->EnsureBuffers(normals))
                    return;
                data.Transform = draw.Transform;
                BindDrawGroup(*this, *commands, desc.GroupLayouts[0], data);
                if (mesh->Skin && draw.SkinPose)
                {
                    commands->BindGroup(UniformStorage->Group(*GetDevice(), {desc.GroupLayouts[1], {}}));
                    auto palette = Assets()->GetSkinningPalette(draw.SkinPose, mesh);
                    BindSkinning(*Services.GetDevice(),
                                 *commands,
                                 desc.GroupLayouts[2],
                                 palette ? palette : mesh->BindPalette,
                                 mesh->MorphDeltas);
                    commands->BindVertexBuffers({{0, normals ? mesh->NormalLines : mesh->Vertices, 0},
                                                 {1, normals ? mesh->NormalSkin : mesh->Skin, 0}});
                }
                else
                    commands->BindVertexBuffers(
                        {{0,
                          normals ? (mesh->BindNormalLines ? mesh->BindNormalLines : mesh->NormalLines) :
                                    (mesh->BindVertices ? mesh->BindVertices : mesh->Vertices),
                          0}});
                if (normals)
                    commands->Draw(section.IndexCount * 2, 1, section.FirstIndex * 2);
                else
                {
                    commands->BindIndexBuffer(mesh->Indices, IndexType::Uint32);
                    commands->DrawIndexed(section.IndexCount, 1, section.FirstIndex);
                }
                ++Stats.DrawCalls;
                Stats.Triangles += section.IndexCount / 3;
            });
        commands->EndRendering();
    }

    void RenderFrame::SubmitPrefabPreview(const PrefabPreview& preview)
    {
        if (!Assets())
            return;
        if (const auto* instances = Assets()->GetModel(preview.Prefab))
            for (const auto& instance : instances->Instances)
                if (const auto* mesh = GetMesh(instance.Mesh, false))
                    ForEachSection(instance, *mesh, [&](const auto& part, const auto&) {
                        ExtractMeshDraws(View,
                                         {{part.Mesh, {}, part.Section}, preview.Transform * part.Transform},
                                         SceneViewMode::Lit,
                                         mesh);
                    });
    }

    void RenderFrame::AppendPrefabPreviewDraws(const PrefabPreview& preview, std::vector<MeshDraw>& draws)
    {
        if (!Assets())
            return;
        if (const auto* instances = Assets()->GetModel(preview.Prefab))
            for (const auto& instance : instances->Instances)
                if (const auto* mesh = GetMesh(instance.Mesh, false))
                    ForEachSection(instance, *mesh, [&](const auto& part, const auto&) {
                        draws.push_back({mesh, preview.Transform * part.Transform, 0, part.Section});
                    });
    }

    void RenderFrame::DrawSkybox(const ViewSkybox& sky, RenderHardware::CommandList& commandList)
    {
        const auto& skybox = sky.Texture;
        const auto& state  = sky.State;
        using namespace RenderHardware;
        if (!skybox || !View.Environment.ShowSkybox)
            return;
        const bool environmentSky = View.DrawEnvironment && !View.EnvironmentMaps.Source.empty() &&
                                    skybox == View.EnvironmentMaps.Skybox;
        const bool hdrSkybox = environmentSky || HasSubsurface || View.CapturingProbe ||
                               (Samples > 1 && !MSAAResolved) || ReconstructsHDR();
        if (hdrSkybox && !PostProcessHDR)
        {
            Services.GetToneMapping().Record(
                *GetDevice(),
                commandList,
                Colors()[0],
                {HDR()},
                View.GetPostProcessSettings().Exposure,
                true,
                View.GetPostProcessSettings().ToneMapping,
                View.GetPostProcessSettings().ColorGrading,
                View.Assets && View.GetPostProcessSettings().ColorGrading.LUT.IsValid() ?
                    View.Assets->GetTextureResource(View.GetPostProcessSettings().ColorGrading.LUT) :
                    RenderHardware::Handle<RenderHardware::Texture> {},
                View.GPUExposure);
            PostProcessHDR = true;
        }
        const auto skyProgram = Shaders::Sky();
        auto desc = Services.ScenePipeline("skybox", skyProgram.Vertex.c_str(), skyProgram.Fragment.c_str(), true);
        if (hdrSkybox)
        {
            desc.ColorFormats.clear();
            for (const auto& color : SceneTarget(LoadOp::Load, true).Colors)
                desc.ColorFormats.push_back(color.Target->GetDesc().PixelFormat);
            desc.Blends.resize(desc.ColorFormats.size(), desc.Blends[0]);
        }
        if (!desc.Program)
            return;
        desc.Samples                   = Samples > 1 && !MSAAResolved ? Samples : 1;
        const auto& cube               = Services.GetCube();
        ConfigureSky(desc, state);
        SceneDrawData data;
        data.DeviceClip     = DeviceProjection(glm::mat4(1), Services.GetDevice()->GetCoordinateConventions());
        data.ViewProjection  = SceneCamera().GetProjectionMatrix();
        data.Transform      = View.Scene.sceneCamera.viewMatrix;
        const float rotation = glm::radians(View.Environment.Rotation);
        data.Settings        = {
            View.Environment.SkyboxIntensity, std::cos(rotation), std::sin(rotation), hdrSkybox ? 1.0f : 0.0f};
        GetMaterialEnvironment();
        auto* commands = &commandList;
        commands->BeginRendering(SceneTarget(LoadOp::Load, hdrSkybox));
        commands->SetViewport({0, 0, float(View.Viewport.x), float(View.Viewport.y)});
        commands->BindPipeline(Services.CachedPipeline(desc));
        BindDrawGroup(*this, *commands, desc.GroupLayouts[0], data, skybox, Services.GetMaterialEnvironmentSampler());
        commands->BindVertexBuffers({{0, cube.Vertices, 0}});
        commands->BindIndexBuffer(cube.Indices, IndexType::Uint32);
        commands->DrawIndexed(cube.IndexCount);
        commands->EndRendering();
    }

    std::array<RenderHardware::Handle<RenderHardware::Texture>, 3> RenderFrame::GetMaterialEnvironment()
    {
        EnvironmentLighting lighting;
        lighting.Maps.IrradianceMap = View.EnvironmentMaps.IrradianceMap;
        lighting.Maps.RadianceMap   = View.EnvironmentMaps.RadianceMap;
        lighting.BrdfLUT            = View.BrdfLUT;
        return Services.GetMaterialEnvironment(lighting);
    }
    void RenderFrame::AppendEntityDraws(UUID entity, uint32_t id, std::vector<MeshDraw>& draws)
    {
        Services.AppendEntityDraws(World, View, entity, id, draws);
    }
    const GpuMesh* RenderFrame::GetMesh(const MeshKey& id, bool requireBuffers) const
    {
        auto it = View.MeshResources.find(id);
        return it != View.MeshResources.end() ? it->second.get() :
               Assets()                       ? Assets()->GetMesh(id, requireBuffers) :
                                                nullptr;
    }
    const GpuMaterialBindings* RenderFrame::GetBindings(AssetID id, bool debug) const
    {
        if (!PendingDepthMaterials.empty())
            if (const auto saved = PendingDepthMaterials.find(id); saved != PendingDepthMaterials.end())
                return saved->second.get();
        auto it = View.MaterialResources.find(id);
        return it != View.MaterialResources.end() ? it->second.Bindings.get() :
               Assets()                           ? Assets()->GetMaterialBindings(id, debug) :
                                                    nullptr;
    }
    const GpuShader* RenderFrame::GetShader(AssetID material, AssetID shader) const
    {
        auto it = View.MaterialResources.find(material);
        return it != View.MaterialResources.end() && it->second.Shader ? it->second.Shader.get() :
               Assets()                                                ? Assets()->GetShader(shader) :
                                                                         nullptr;
    }

#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::Geometry {
        6,
        [](unsigned i) -> Shaders::Source {
            const bool        normals = i % 3 == 0, hdrGeometry = i >= 3;
            const std::string label    = normals ? "DebugNormalShader" : i % 3 == 1 ? "OutLineShader" : "StencilShader";
            const char*       vertex   = normals                  ? SceneShaders::NormalVertex :
                                         i % 3 == 1 ? SceneShaders::OutlineVertex :
                                         SceneShaders::StencilVertex;
            const char*       fragment = normals                  ? SceneShaders::NormalFragment :
                                         i % 3 == 1 ? SceneShaders::OutlineFragment :
                                                                    SceneShaders::StencilFragment;
            std::string       fragmentSource = fragment;
            if (hdrGeometry)
            {
                const auto at = fragmentSource.find("void main");
                fragmentSource.replace(at, 9, "void displayMain");
                const std::string output = i % 3 == 1 ? "O_Color" : "color";
                fragmentSource += R"(
layout(set=0,binding=0,std140) uniform SceneDraw { mat4 VP; mat4 Transform; mat4 Clip; vec4 Position; vec4 Settings; } p;
void main() {
    displayMain();
    vec3 c = OUTPUT.rgb;
    vec3 y = mix(c/12.92,pow((c+0.055)/1.055,vec3(2.4)),greaterThan(c,vec3(0.04045)));
    vec3 b=0.59*y-0.03, a=2.43*y-2.51;
    OUTPUT.rgb=(p.Settings.z==1 ? y : 2*0.14*y/max(sqrt(b*b-4*a*0.14*y)-b,vec3(1e-8)))/p.Settings.w;
})";
                size_t atOutput;
                while ((atOutput = fragmentSource.find("OUTPUT")) != std::string::npos)
                    fragmentSource.replace(atOutput, 6, output);
            }

            return {label, vertex, fragmentSource, {}, nullptr, true};
        }};

    const Shaders::Family Shaders::Sky {1, [](unsigned i) -> Shaders::Source {
                                            return {"skybox", SceneShaders::SkyboxVertex, SceneShaders::SkyboxFragment};
                                        }};
#endif

} // namespace Kans
