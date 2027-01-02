#include "kspch.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Renderer/Graph/PreparedGraphicsCommands.h"
#include "Kans3D/Renderer/Lighting/AreaLights.h"
#include "Kans3D/Renderer/Lighting/ShadowMaps.h"
#include "Kans3D/Renderer/Shading/Library/InternalShader.h"
#include "Kans3D/Renderer/Shading/Material/MaterialPass.h"
#include "Kans3D/Renderer/RenderFrame.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFault.h"
#include "Temporal.h"

namespace Kans
{
    void RenderFrame::BuildDepthPrepass(RenderGraph& graph, bool occlusionSeed, bool proxies)
    {
        KANS_PROFILE_SCOPE("Record camera depth prepass");
        using namespace RenderHardware;
        auto                            device = GetDevice();
        Handle<RenderHardware::Texture> color, depthImage;
        bool needProxies = false;
        if (occlusionSeed)
        {
            auto& seedDepth = GpuCulling->SeedDepth;
            auto& seedColor = GpuCulling->SeedColor;
            if (!seedDepth || seedDepth->GetDesc().Width != View.Viewport.x ||
                seedDepth->GetDesc().Height != View.Viewport.y)
            {
                TextureDesc desc;
                desc.Width       = View.Viewport.x;
                desc.Height      = View.Viewport.y;
                desc.PixelFormat = Format::Depth24Stencil8;
                desc.Usage       = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::DepthStencil;
                seedDepth        = device->CreateTexture(desc);
                desc.PixelFormat = Format::RGBA16Float;
                desc.Usage       = RenderHardware::TextureUsage::RenderTarget;
                seedColor        = device->CreateTexture(desc);
            }
            color      = seedColor;
            depthImage = seedDepth;
        }
        else
        {
            Output.EnsureNormalRoughness();
            color      = proxies ? RayNormals : Output.GetNormalRoughness();
            depthImage = proxies ? RayDepth : Output.GetDepth();
        }
        const auto normal =
            graph.ImportTexture(occlusionSeed ? "Occlusion seed scratch" : "SceneNormalRoughness", color);
        const bool reflections = Samples == 1 && !proxies && !occlusionSeed && HasReflections();
        if (reflections)
        {
            auto& surface = Output.GetTemporalState().ReflectionSurface;
            if (!surface || surface->GetDesc().Width != View.Viewport.x || surface->GetDesc().Height != View.Viewport.y)
            {
                TextureDesc d;
                d.Width       = View.Viewport.x;
                d.Height      = View.Viewport.y;
                d.PixelFormat = Format::RGBA16Float;
                d.Usage       = RenderHardware::TextureUsage::RenderTarget | RenderHardware::TextureUsage::Sampled;
                surface       = GetDevice()->CreateTexture(d);
            }
            ReflectionSurface = surface;
        }
        const auto depth =
            graph.ImportTexture(occlusionSeed ? "Occlusion seed depth" : "SceneDepthStencil", depthImage);
        if (!occlusionSeed)
            graph.ExportTexture(normal);
        const bool preserve = proxies || (Clusters && !ClusterEarly && Samples == 1);
        std::vector<GraphUse> uses {{normal, preserve ? GraphAccess::ColorReadWrite : GraphAccess::ColorWrite}, {depth, Samples > 1 ? GraphAccess::DepthWrite : GraphAccess::DepthReadWrite}};
        if (World.Cover && View.VolumeList)
            uses.push_back({graph.ImportBuffer("Irradiance volumes",View.VolumeList),GraphAccess::StorageRead});
        if (reflections)
            uses.push_back({graph.ImportTexture("SSR receiver surface", ReflectionSurface), Clusters && !ClusterEarly ? GraphAccess::ColorReadWrite : GraphAccess::ColorWrite});
        const auto            sampled = [&](const auto& image) {
            if (!image)
                return;
            const auto id = graph.ImportTexture("Prepass material input", image);
            if (std::none_of(uses.begin(), uses.end(), [&](const auto& use) { return use.Texture == id; }))
                uses.push_back({id, GraphAccess::SampledRead});
        };
        const auto    start    = RenderClockMilliseconds();
        PreparedGraphicsCommands preparedCommands;
        auto*                    commands = &preparedCommands;
        auto          cull = CameraCullSource.Index != uint32_t(-1) ? GpuCulling->Prepare(*device, View.Draws.size()) :
                                                                      GpuMeshCullPass();
        RenderingDesc target;
        target.Colors.push_back(
            {color, {}, preserve ? LoadOp::Load : LoadOp::Clear, occlusionSeed ? StoreOp::Discard : StoreOp::Store, {0, 0, 0, 0}});
        if (reflections)
            target.Colors.push_back({ReflectionSurface, {}, Clusters && !ClusterEarly ? LoadOp::Load : LoadOp::Clear});
        target.Depth.Target = depthImage;
        target.Depth.Load   = occlusionSeed || Samples > 1 ? LoadOp::Clear : LoadOp::Load;
        commands->BeginRendering(target);
        commands->SetViewport({0, 0, float(View.Viewport.x), float(View.Viewport.y), 0, 1});
        commands->SetScissor({0, 0, View.Viewport.x, View.Viewport.y});
        if (Assets() && !View.MaterialOrder.empty())
        {
            auto frame            = View.LightingUniforms ? *View.LightingUniforms : MakeLightingUniforms(View.Scene);
            frame.View            = View.Scene.sceneCamera.viewMatrix;
            const auto projection = View.Scene.sceneCamera.camera.GetProjectionMatrix();
            // Keep the multiplication order identical to DrawShaderMaterials.
            frame.ViewProjection    = DeviceProjection(projection * frame.View, device->GetCoordinateConventions());
            frame.Projection        = DeviceProjection(projection, device->GetCoordinateConventions());
            ApplyTemporalUniforms(frame);
            frame.InverseView       = glm::inverse(frame.View);
            frame.InverseProjection = glm::inverse(frame.Projection);
            frame.CameraPosition    = glm::vec4(View.Scene.sceneCamera.Position, 1);
            frame.DirectionalAmbient.w = View.Environment.SurfaceWetness;
            frame.Time              = View.Time;
            frame.ShadowPass        = glm::vec4(0);
            frame.LightingInfo.y    = View.GetPostProcessSettings().Exposure;
            const float rotation    = glm::radians(View.Environment.Rotation);
            frame.EnvironmentInfo   = {View.Environment.DiffuseIntensity,
                                       View.Environment.SpecularIntensity,
                                       std::cos(rotation),
                                       std::sin(rotation)};
            const size_t alignment  = device->GetBufferBindingAlignment(BindingType::UniformBuffer);
            const auto   align      = [alignment](size_t n) { return (n + alignment - 1) / alignment * alignment; };
            const size_t frameBytes = align(sizeof(frame)), stride = align(sizeof(EngineObjectUniforms));
            // One upload allocation for this pass; every draw owns immutable aligned ranges.
            const auto&                                                 batches = GetCameraBatches();
            std::vector<InstanceMatrices> matrices;
            std::unordered_map<const GpuMaterialBindings*, PrepassDraw> gpuMaterials;
            std::unordered_set<const BindlessMaterial*>                 bindlessTextures;
            const auto&          selectedBatches = occlusionSeed ? batches.Seed : batches.Depth;
            const auto           upload   = AllocateUniforms(*commands, frameBytes + stride * selectedBatches.size());
            auto                 uniforms = upload.Buffer;
            std::vector<uint8_t> packed(frameBytes + stride * selectedBatches.size());
            std::memcpy(packed.data(), &frame, sizeof(frame));
            size_t               range       = 0;
            bool                 recordedAny        = false;
            const auto           environment        = GetMaterialEnvironment();
            const auto           environmentSampler = Services.GetMaterialEnvironmentSampler();
            const auto           areaFallback       = Assets()->GetAreaLightFallback();
            const auto           shadowFallback     = Assets()->GetShadowFallback();
            CameraCullSubmission submissions(*this, *commands, &cull);
            for (const auto index : selectedBatches)
            {
                KANS_PROFILE_SCOPE("Prepare depth batch resources and draw");
                const auto& batch    = batches.Ordered.Groups[index];
                const auto& item = View.MaterialOrder[batch.First];
                if (ClusterEarly && !ClusterMeshes[item.DrawIndex])
                    continue;
                const auto& draw = View.Draws[item.DrawIndex];
                if (draw.Sprite && View.Sorting.Get({draw.EntityID, draw.Sprite->Part}).Interaction)
                    continue; // Main writes depth only where stencil allows the sprite.
                auto [mesh, bindings, shader] = [&] {
                    KANS_PROFILE_SCOPE("Resolve depth draw assets");
                    return GetDrawAssets(View, item.DrawIndex, DrawPreparation.DepthAssetHits);
                }();
                if (!mesh || draw.Section >= mesh->Sections.size() || !shader ||
                    shader->Domain != ShaderDomain::Surface)
                    continue;
                // A pending custom shader can replace its Standard fallback during
                // graph preparation. Leave these unavailable materials to Main;
                // a retained Standard material group cannot bind a custom layout.
                if (draw.ViewMode == SceneViewMode::Lit && !View.MaterialResources.count(draw.Material) &&
                    IsStandardShader(bindings->Shader) && draw.Material.IsValid())
                {
                    auto material = Assets()->GetAssetManager().Request<MaterialDataAsset>(draw.Material);
                    if ((occlusionSeed && !material.IsReady()) ||
                        (material.IsReady() && !IsStandardShader(material.Asset->GetData().Shader)))
                        continue;
                    // Keep the fallback ABI through Main and velocity if publication races depth.
                    if (!material.IsReady() && !PendingDepthMaterials.count(draw.Material))
                        PendingDepthMaterials.emplace(draw.Material, std::make_shared<GpuMaterialBindings>(bindings->Snapshot()));
                }
                size_t selected = SIZE_MAX;
                for (size_t i = 0; i < shader->Passes.size(); ++i)
                    if (shader->Passes[i].Tag == "DepthNormals" && bindings->PassEnabled(shader->Passes[i].Name))
                    {
                        selected = i;
                        break;
                    }
                bool proxySurface = false;
                bool standard = selected == SIZE_MAX && IsStandardShader(bindings->Shader);
                if (selected == SIZE_MAX && !standard)
                {
                    // The material ABI has independent shader mains, not a reusable surface
                    // function. Authored depth passes must match Main's position and clip.
                    // ShadowCaster is a light-view contract and may extrude or bias
                    // vertices. Only DepthOnly is safe as the camera-depth fallback.
                    for (size_t i = 0; i < shader->Passes.size(); ++i)
                        if (shader->Passes[i].Tag == "DepthOnly" && bindings->PassEnabled(shader->Passes[i].Name))
                        {
                            selected = i;
                            break;
                        }
                    if (selected == SIZE_MAX)
                    {
                        // Opaque plugins without a depth pass can still supply the mesh
                        // geometry to ray shadows. Never reuse this material for Main.
                        if (!TraceShadows || occlusionSeed || item.Render.AlphaMode != MaterialAlphaMode::Opaque)
                            continue;
                        if (!proxies && Samples == 1)
                        {
                            needProxies = true;
                            continue;
                        }
                        bindings = Assets()->GetMaterialBindings({}, true);
                        shader = Assets()->GetShader(StandardShaderID());
                        if (!bindings || !shader)
                            continue;
                        standard = proxySurface = true;
                    }
                }
                if (proxies && !proxySurface)
                    continue;
                MaterialPassData data;
                if (World.Cover)
                {
                    data.VolumeList = View.VolumeList;
                    data.VolumeTextures = View.VolumeTextures;
                }
                data.MaterialParameters = View.MaterialParameters;
                data.MaterialMipBias = MaterialMipBias;
                data.DepthPrepass = true;
                if (!proxies)
                    BindClusters(item.DrawIndex, data);
                // Preserve Main's stencil history even if a later unmarked opaque
                // surface hides this draw before Main runs (selection outlines use it).
                data.WriteStencil       = draw.Stencil == ModelStencilMode::WriteReference;
                data.ColorFormats       = {Format::RGBA16Float};
                if (reflections)
                    data.ColorFormats.push_back(Format::RGBA16Float);
                data.ReflectionSurface  = reflections && standard;
                data.Render             = item.Render;
                data.Section            = draw.Section;
                data.Lod                = draw.Lod;
                data.Parameters         = draw.Parameters;
                data.Environment        = environment;
                data.EnvironmentSampler = environmentSampler;
                data.AreaLighting       = areaFallback;
                data.Shadows            = shadowFallback;
                data.Palette =
                    mesh->Skin ? Assets()->GetSkinningPalette(draw.SkinPose, mesh) : Handle<RenderHardware::Buffer>();
                const bool smooth = selected != SIZE_MAX && shader->Passes[selected].UsesSmoothNormals;
                if (data.Palette && !shader->PrepareSkinning(smooth && !mesh->HasSmoothNormals()))
                {
                    Complete = false;
                    continue;
                }
                if (standard)
                {
                    // Share Main's exact vertex product, including its patched skin/morph module.
                    data.DepthProgram = shader->PrepareStandardDepthNormals(bool(data.Palette), reflections);
                    if (!data.DepthProgram)
                    {
                        Complete = false;
                        continue;
                    }
                }
                else if (shader->Passes[selected].Tag != "DepthNormals")
                {
                    data.DepthProgram = shader->PrepareDepthOnlyPrepass(
                        selected, bool(data.Palette), smooth && !mesh->HasSmoothNormals());
                    if (!data.DepthProgram)
                    {
                        Complete = false;
                        continue;
                    }
                }
                bool gpu;
                try
                {
                    gpu = GpuCulling && draw.GpuCull && standard && bindings == draw.InstanceBindings &&
                          shader == draw.InstanceShader && Assets()->GetInstancedProgram(data.DepthProgram);
                }
                catch (const MissingShader&)
                {
                    Complete = false;
                    continue;
                }
                const auto*          bindless = gpu ? CameraMaterial(item.DrawIndex) : nullptr;
                EngineObjectUniforms object;
                object.Transform      = draw.Transform;
                object.MaterialRender = {float(item.Render.AlphaMode),
                                         item.Render.AlphaCutoff,
                                         item.Render.DoubleSided ? 1.0f : 0.0f,
                                         item.Render.ReceiveShadows && draw.ReceiveShadows ? 0.0f : 1.0f};
                const auto cached =
                    mesh == draw.InstanceMesh && bindings == draw.InstanceBindings && shader == draw.InstanceShader ?
                        CachedObjectUniforms(item.DrawIndex, gpu, stride, object.MaterialRender) :
                        UniformRange {};
                data.Frame               = uniforms;
                data.Object              = cached.Buffer ? cached.Buffer : uniforms;
                data.UniformStorage      = UniformStorage;
                if (!gpu && !batch.Rest.empty())
                {
                    data.Instances = UploadInstanceMatrices(*UniformStorage, *device, batch, matrices, [&](size_t i) {
                        const auto& part = View.Draws[View.MaterialOrder[i].DrawIndex];
                        return InstanceMatrices {part.Transform, part.NormalMatrix()};
                    });
                    data.InstanceData   = &matrices;
                    data.InstanceRender = object.MaterialRender;
                }
                data.FrameOffset         = upload.Offset;
                data.ObjectOffset        = cached.Buffer ? cached.Offset : upload.Offset + range * stride + frameBytes;
                if (!cached.Buffer)
                {
                    object.NormalMatrix = gpu ? glm::mat4(1) : draw.NormalMatrix();
                    std::memcpy(packed.data() + range * stride + frameBytes, &object, sizeof(object));
                }
                const auto* instance =
                    gpu ? bindings : Assets()->GetInstanceMaterialBindings(*bindings, draw.Parameters);
                const auto* images = &instance->Images;
                if (bindless)
                {
                    data.BindlessGroup = Assets()->GetBindlessMaterialGroup();
                    data.MaterialGroup = bindless->ClassicGroup;
                    commands->Retain(CameraMaterials);
                    VisitCameraBatch(batch, [&](size_t index) {
                        const auto* material = CameraMaterial(index);
                        if (!bindlessTextures.insert(material).second)
                            return;
                        size_t slot = 0;
                        for (const auto& image : material->Images)
                        {
                            if (++slot >= 12 || (slot > 8 && !material->UsesSurfaceMaps && View.Environment.SurfaceWetness == 0))
                                break;
                            commands->UseBindlessTexture(image);
                            sampled(image);
                        }
                    });
                }
                else if (gpu)
                {
                    const auto [snapshot, inserted] = gpuMaterials.try_emplace(bindings);
                    if (inserted)
                    {
                        bool complete = true;
                        snapshot->second.Material = Assets()->GetMaterialGroup(
                            *shader, *instance, &complete, MaterialMipBias, nullptr, DrawCache);
                        snapshot->second.Images = *images;
                        Complete &= complete;
                    }
                    data.MaterialGroup = snapshot->second.Material;
                    images             = &snapshot->second.Images;
                }
                else
                {
                    bool complete      = true;
                    data.MaterialGroup = Assets()->GetMaterialGroup(
                        *shader, *instance, &complete, MaterialMipBias, nullptr, DrawCache && !draw.Parameters);
                    Complete &= complete;
                }
                if (!data.MaterialGroup)
                    continue;
                bool recorded = false;
                uint32_t calls    = 0;
                if (gpu)
                {
                    submissions.Append(batch, *mesh, *shader, data, object.MaterialRender);
                    recorded = true;
                }
                else
                {
                    submissions.Flush();
                    Complete &= RecordMaterialDraw(*Assets(),
                                                   *commands,
                                                   *shader,
                                                   *instance,
                                                   *mesh,
                                                   data,
                                                   selected == SIZE_MAX ? nullptr : &shader->Passes[selected],
                                                   &recorded,
                                                   &calls);
                }
                if (recorded)
                {
                    recordedAny = true;
                    if (!ClusterEarly && !occlusionSeed && !proxySurface)
                    {
                        if (bindless)
                            VisitCameraBatch(batch, [&](size_t index) {
                                PrepassDraws.SaveBindless(View.Draws.size(), index, *CameraMaterial(index));
                            });
                        else
                            PrepassDraws.Save(View.Draws.size(), View, batch, {data.MaterialGroup, *images});
                    }
                    if (!gpu)
                    {
                        Stats.PrepassDrawCalls += calls;
                        Stats.PrepassTriangles +=
                            uint64_t(mesh->IndexRange(draw.Section, draw.Lod).IndexCount / 3) * batch.Count();
                    }
                    range += !cached.Buffer;
                }
                if (!bindless)
                {
                    const bool limited = images->size() == 13 && View.Environment.SurfaceWetness == 0 &&
                                         !instance->UsesSurfaceMaps();
                    for (size_t i = 0; i < (limited ? 8 : images->size() == 13 && IsStandardShader(instance->Shader) ? 11 : images->size()); ++i)
                        sampled((*images)[i]);
                }
                for (const auto& image : data.Environment)
                    sampled(image);
                sampled(data.Shadows->Directional);
                sampled(data.Shadows->Spots);
                sampled(data.Shadows->Cookies);
                if (!View.Scene.areaLights.empty())
                    for (const auto& image : AreaLightImages(*data.AreaLighting))
                        sampled(image);
                for (const auto& image : data.Shadows->Points)
                    sampled(image);
            }
            submissions.Flush();
            if (recordedAny)
                uniforms->Write(upload.Offset, packed.data(), frameBytes + range * stride);
        }
        commands->EndRendering();
        const double recordMilliseconds = RenderClockMilliseconds() - start;
        UseClusters(uses);
        const char*  name               = ClusterEarly ? "Cluster history depth" : occlusionSeed ? "Occlusion seed" : "Depth prepass";
        if (GpuCulling && !cull.Empty())
            GpuCulling->Schedule(graph,
                                 *device,
                                 std::move(cull),
                                 CameraCullSource,
                                 CameraCullProjection(false),
                                 uses,
                                 name,
                                 DrawCategory::Auxiliary,
                                 GraphTexture(-1),
                                 glm::mat4(1),
                                 nullptr,
                                 &CameraCullTable,
                                 UniformStorage);
        const auto pass = std::move(preparedCommands).AddPass(graph, name, std::move(uses), recordMilliseconds);
        if (pass)
            graph.OrderAfter(pass, pass - 1);
        if (ClusterEarly && !GpuCulling)
        {
            auto& storage = Output.GetGpuMeshCulling();
            if (!storage)
                storage = std::make_shared<GpuMeshCulling>();
            CameraCullDepth = BuildHiZ(graph, *device, depthImage, storage->OcclusionHiZ, true);
        }
        // Later depth writes can only add occluders. The first pyramid remains
        // conservative for any remaining instance draws in the materials pass.
        else if (!proxies && GpuCulling && (ClusterEarly || (!Clusters && CameraCullSource.Index != uint32_t(-1))))
            CameraCullDepth = BuildHiZ(graph, *device, depthImage, GpuCulling->OcclusionHiZ, true);

        // A custom vertex stage can move the Main surface away from its proxy.
        // Overlay proxies only on private copies, preserving even immediate depth.
        if (needProxies)
        {
            auto& history = Output.GetTemporalState();
            auto copy = [&](auto& texture, auto image, auto source, const char* label) {
                auto desc = image->GetDesc();
                desc.Usage = desc.Usage | RenderHardware::TextureUsage::CopyDestination;
                if (!texture || texture->GetDesc().Width != desc.Width || texture->GetDesc().Height != desc.Height ||
                    texture->GetDesc().PixelFormat != desc.PixelFormat || texture->GetDesc().Samples != desc.Samples)
                    texture = device->CreateTexture(desc);
                auto destination = graph.ImportTexture(label, texture);
                graph.AddPass(label, {{source, GraphAccess::TransferRead}, {destination, GraphAccess::TransferWrite}},
                              [source, destination](auto& c) {
                                  c.Commands.CopyTexture(c.Texture(source), {}, c.Texture(destination));
                              });
                return texture;
            };
            RayDepth = copy(history.ProxyDepth, depthImage, depth, "Ray proxy depth");
            RayNormals = copy(history.ProxyNormals, color, normal, "Ray proxy normals");
            BuildDepthPrepass(graph, false, true);
        }
    }
} // namespace Kans
