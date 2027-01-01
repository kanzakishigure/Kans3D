#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "View/RenderView.h"
#include "View/RenderWorld.h"
#include "Renderer.h"
#include "Shading/Culling/GpuMeshCulling.h"
#include "Passes/Temporal.h"
#include "View/ViewTarget.h"

namespace Kans
{
    // One synchronous pipeline invocation. No viewport configuration or persistent scene ownership.
    struct RenderFrame
    {
        ~RenderFrame()
        {
            if (UniformStorage)
                UniformStorage->End();
        }
        RenderWorld&                  World;
        RenderView&                   View;
        ViewTarget&                   Output;
        Renderer&                     Services;
        SceneRenderStats&             Stats;
        SpriteStatistics&             SpriteStats;
        bool&                         Complete;
        // Non-null only for a split render/display view. Both frames live through graph execution.
        RenderFrame* DisplayFrame    = nullptr;
        RenderFrame* RenderSource    = nullptr;
        float        MaterialMipBias = 0;
        std::optional<uint32_t> PendingPathSamples;
        std::shared_ptr<FrameUniforms> UniformStorage;
        RenderHardware::Handle<RenderHardware::Buffer> ClusterLights;
        std::array<uint32_t, 4> ClusterPointShadowIndices {uint32_t(-1), uint32_t(-1), uint32_t(-1), uint32_t(-1)};
        UniformRange                   AllocateUniforms(size_t bytes, bool gpuWritable = false)
        {
            if (!UniformStorage)
                UniformStorage = Services.AcquireFrameUniforms();
            return UniformStorage->Allocate(*GetDevice(), bytes, gpuWritable);
        }
        UniformRange AllocateUniforms(RenderHardware::CommandList& commands, size_t bytes, bool gpuWritable = false)
        {
            auto range = AllocateUniforms(bytes, gpuWritable);
            commands.Retain(UniformStorage);
            return range;
        }
        KANS_API void                    SelectRayShadows();
        FrameStatistics::ReflectionStats ReflectionStats;
        bool TraceReflections = false;
        bool HasReflections() const
        {
            return Samples == 1 && View.Environment.Reflections.Method != ReflectionMethod::None &&
                   (TraceReflections || View.Environment.ScreenSpaceReflections.Enabled);
        }
        FrameStatistics::GIStats DynamicGI;
        KANS_API void                                   BuildDynamicGI(RenderGraph&);
        KANS_API void                                   BuildRayShadows(RenderGraph&);
        KANS_API void                                   DisplayRayShadows(RenderGraph&);
        RenderHardware::Handle<RenderHardware::Texture> ShadowMask;
        RenderHardware::Handle<RenderHardware::Buffer> ShadowSlices;
        bool TraceShadows = false;
        std::vector<uint32_t> RayShadowSlots;
        uint32_t AdditionalRayShadows = 0;
        KANS_API void                                   BuildDisplayDepth(RenderGraph& graph, RenderFrame& display);

        std::optional<double>         FinalPostRecordMilliseconds;
        bool                          DeferToneMapping = false, PostProcessHDR = false;
        uint32_t                                        Samples    = 1;
        RenderGraph*                                    SceneGraph = nullptr;
        std::vector<GraphTexture>                       MSColors;
        GraphTexture                                    MSHDR = 0, MSDepth = 0;
        bool                                            MSAAResolved = false;
        bool HasSubsurface = false;
        std::array<RenderHardware::Handle<RenderHardware::Texture>, 3> Scattering;
        GraphTexture                                    TemporalMasks = uint32_t(-1);
        struct PrepassDraw
        {
            RenderHardware::Handle<RenderHardware::BindGroup>            Material;
            std::vector<RenderHardware::Handle<RenderHardware::Texture>> Images;
            const BindlessMaterial*                                      Bindless = nullptr;
        };
        struct MaterialSurfaces
        {
            const PrepassDraw* Get(size_t draw) const
            {
                return draw < ByDraw.size() && ByDraw[draw] ? &Snapshots[ByDraw[draw] - 1] : nullptr;
            }
            void
            Save(size_t draws, const RenderView& view, const MeshInstanceBatches::Batch& batch, PrepassDraw surface)
            {
                if (ByDraw.empty())
                    ByDraw.resize(draws);
                Snapshots.push_back(std::move(surface));
                ByDraw[view.MaterialOrder[batch.First].DrawIndex] = Snapshots.size();
                for (const auto index : batch.Rest)
                    ByDraw[view.MaterialOrder[index].DrawIndex] = Snapshots.size();
            }
            std::vector<size_t>      ByDraw;
            std::vector<PrepassDraw> Snapshots;
            std::unordered_map<const BindlessMaterial*, size_t> BindlessSnapshots;
            void SaveBindless(size_t draws, size_t index, const BindlessMaterial& material)
            {
                if (ByDraw.empty())
                    ByDraw.resize(draws);
                const auto [it, inserted] = BindlessSnapshots.try_emplace(&material, Snapshots.size() + 1);
                if (inserted)
                    Snapshots.push_back(
                        {material.ClassicGroup, {material.Images.begin(), material.Images.end()}, &material});
                ByDraw[index] = it->second;
            }
        };
        MaterialSurfaces PrepassDraws, VelocitySurfaceDraws;
        struct MaterialOverlap
        {
            std::vector<std::pair<size_t, size_t>> Pairs;
            bool                                   KeepOrder = false;
        };
        DrawPreparationCache*     DrawCache = nullptr;
        DrawPreparationStatistics DrawPreparation;
        struct DrawAssets
        {
            const GpuMesh*             Mesh     = nullptr;
            const GpuMaterialBindings* Bindings = nullptr;
            const GpuShader*           Shader   = nullptr;
        };
        std::map<AssetID, std::shared_ptr<const GpuMaterialBindings>> PendingDepthMaterials;
        std::vector<DrawAssets> PreparedDrawAssets;
        uint64_t                DrawAssetRevision = 0;
        KANS_API DrawAssets                    GetDrawAssets(const RenderView&, size_t index, size_t& hits) const;
        KANS_API UniformRange                  CachedObjectUniforms(size_t           index,
                                                                    bool             gpu,
                                                                    size_t           stride,
                                                                    const glm::vec4& materialRender);
        std::shared_ptr<const MaterialOverlap> DrawOverlaps;
        struct MaterialBatchList
        {
            MeshInstanceBatches Ordered;
            std::vector<size_t> Depth, Seed;
        };
        KANS_API std::shared_ptr<const MaterialBatchList> MaterialBatches(const RenderView&       view,
                                                                          const MaterialSurfaces* surfaces = nullptr,
                                                                          bool requireSurface              = false,
                                                                          bool uncoveredOnly               = false,
                                                                          bool bindless                    = false);
        GpuMeshCulling*                                 GpuCulling = nullptr;
        KANS_API bool                                     IsStaticShadowCaster(const RenderWorld::DrawProxy&);
        std::optional<std::unordered_set<UUID>>         DynamicShadowEntities;
        GraphBuffer                                     CameraCullSource;
        GpuMeshCullPass::BatchTable                     CameraCullTable;
        KANS_API const MaterialBatchList&                 GetCameraBatches();
        std::shared_ptr<const MaterialBatchList>        CameraBatches;
        struct CameraDrawGeometry
        {
            const GpuMesh*                  Mesh = nullptr;
            std::shared_ptr<StaticGeometry> Geometry;
        };
        std::vector<CameraDrawGeometry>        CameraGeometry;
        KANS_API const std::shared_ptr<StaticGeometry>& GetCameraGeometry(size_t index, const GpuMesh& mesh) const;
        using CameraMaterialSlots = std::vector<std::shared_ptr<BindlessMaterial>>;
        std::shared_ptr<CameraMaterialSlots> CameraMaterials;
        const BindlessMaterial*              CameraMaterial(size_t index) const
        {
            return CameraMaterials ? (*CameraMaterials)[index].get() : nullptr;
        }
        template<class Visit>
        void VisitCameraBatch(const MeshInstanceBatches::Batch& batch, Visit visit) const
        {
            visit(View.MaterialOrder[batch.First].DrawIndex);
            for (const auto index : batch.Rest)
                visit(View.MaterialOrder[index].DrawIndex);
        }
        std::vector<const GpuMesh*> ClusterMeshes;
        std::shared_ptr<struct ClusterFrame> Clusters;
        std::vector<GpuMeshInstance> ClusterSource;
        bool ClusterEarly = false;
        uint64_t ClusterKey = 0;
        KANS_API void                        PrepareClusters(RenderGraph&);
        KANS_API void                        CullClusters(RenderGraph&, bool early);
        KANS_API void                        UseClusters(std::vector<GraphUse>&);
        KANS_API void                        BindClusters(size_t, struct MaterialPassData&, bool velocity = false);
        GraphTexture                                    CameraCullDepth = GraphTexture(-1);
        KANS_API void                                   PrepareCameraCulling(RenderGraph&);
        KANS_API void BuildDepthPrepass(RenderGraph& graph, bool occlusionSeed = false, bool proxies = false);
        KANS_API glm::mat4                              CameraCullProjection(bool jitter) const;
        RenderHardware::Handle<RenderHardware::Texture> AmbientOcclusion;
        KANS_API void                                   BuildGtao(RenderGraph& graph);
        GraphTexture                                    HiZ = uint32_t(-1), ReflectionTrace = uint32_t(-1);
        RenderHardware::Handle<RenderHardware::Texture> ReflectionSurface, Reflections;
        KANS_API void TraceReflectionRays(RenderGraph&, GraphTexture normal, GraphTexture surface, glm::uvec2 size);
        KANS_API void BuildReflections(RenderGraph& graph);
        KANS_API void CaptureReflectionHistory(RenderGraph& graph);
        RenderHardware::Handle<RenderHardware::Texture> ContactDepth, RayDepth, RayNormals;
        std::shared_ptr<FogState>                       Fog;
        FogFrameResources                               FogGrid;
        bool                                            TemporalActive = false, VelocityActive = false;
        std::vector<TemporalState::ObjectHistory*>      VelocityObjects;
        std::vector<TemporalState::ObjectHistory*>      StationaryVelocityObjects;
        enum class VelocityPass
        {
            Full,
            Prepass,
            Uncovered
        };
        KANS_API void PrepareTemporal();
        KANS_API void ApplyTemporalUniforms(EngineFrameUniforms& frame) const;
        KANS_API glm::mat4 SceneProjection() const;
        KANS_API Camera    SceneCamera() const;
        KANS_API void      BuildVelocity(RenderGraph& graph, VelocityPass pass = VelocityPass::Full);
        KANS_API void      CommitVelocityHistory();
        KANS_API void      BuildDebugBuffer(RenderGraph& graph);
        bool                                            ReconstructsHDR() const
        {
            return View.GetPostProcessSettings().Lens.Active() || View.GetPostProcessSettings().DepthOfField.Active() ||
                   View.GetPostProcessSettings().Exposure.Mode == ExposureMode::Automatic ||
                   View.GetPostProcessSettings().ColorGrading.Active() ||
                   View.GetPostProcessSettings().FilterSize >= 1 || View.EffectiveAA == AntiAliasing::TAA ||
                   View.GetPostProcessSettings().ToneMapping == ToneMappingMode::AgX ||
                   View.GetPostProcessSettings().ToneMapping == ToneMappingMode::PBRNeutral ||
                   View.GetPostProcessSettings().ToneMapping == ToneMappingMode::AgXPunchy ||
                   View.GetPostProcessSettings().ToneMapping == ToneMappingMode::AgXGolden;
        }
        bool                                            HasBackgroundColor() const
        {
            return View.DrawEnvironment && View.Environment.BackgroundColor != glm::vec3(0);
        }
        void ClearBackground(RenderHardware::CommandList& commands)
        {
            using namespace RenderHardware;
            const auto    c = View.Environment.BackgroundColor;
            RenderingDesc background;
            background.Colors.push_back({HDR(), {}, LoadOp::Clear, StoreOp::Store, {c.r, c.g, c.b, 1}});
            commands.BeginRendering(background);
            commands.EndRendering();
            // Immediate display-space submissions need the same background. Keep the raw
            // HDR image for materials/bloom until an immediate submission replaces it.
            Services.GetToneMapping().Record(
                *GetDevice(),
                commands,
                HDR(),
                Colors(),
                View.GetPostProcessSettings().Exposure,
                false,
                View.GetPostProcessSettings().ToneMapping,
                View.GetPostProcessSettings().ColorGrading,
                View.Assets && View.GetPostProcessSettings().ColorGrading.LUT.IsValid() ?
                    View.Assets->GetTextureResource(View.GetPostProcessSettings().ColorGrading.LUT) :
                    RenderHardware::Handle<RenderHardware::Texture> {},
                View.GPUExposure);
        }
        RenderHardware::Handle<RenderHardware::Texture> HDR() const
        {
            return Samples > 1 && !MSAAResolved ? SceneGraph->Texture(MSHDR) : Output.GetHDR();
        }
        std::vector<RenderHardware::Handle<RenderHardware::Texture>> Colors() const
        {
            if (Samples == 1 || MSAAResolved)
                return Output.GetColors();
            std::vector<RenderHardware::Handle<RenderHardware::Texture>> colors;
            for (auto id : MSColors)
                colors.push_back(SceneGraph->Texture(id));
            return colors;
        }
        KANS_API const GpuMesh*             GetMesh(const MeshKey& id, bool requireBuffers = true) const;
        KANS_API const GpuMaterialBindings* GetBindings(AssetID id, bool debug) const;
        KANS_API const GpuShader*           GetShader(AssetID material, AssetID shader) const;
        RenderAssetCache*             Assets() const { return View.Assets.get(); }
        RenderHardware::RenderingDesc SceneTarget(RenderHardware::LoadOp load, bool hdr = false) const
        {
            auto target = Output.Target(load, hdr);
            if (load == RenderHardware::LoadOp::Clear && View.ClearColour)
            {
                const auto c                     = *View.ClearColour;
                target.Colors.front().ClearColor = {c.r, c.g, c.b, c.a};
            }
            if (Samples > 1 && !MSAAResolved)
            {
                const auto colors = Colors();
                for (size_t i = 0; i < colors.size(); ++i)
                    target.Colors[i].Target = i == 0 && hdr ? HDR() : colors[i];
                target.Depth.Target = SceneGraph->Texture(MSDepth);
            }
            return target;
        }
        RenderHardware::RenderingDesc
        MaterialTarget(RenderHardware::LoadOp load, bool hdr, bool invalidate = false) const
        {
            auto target = SceneTarget(load, hdr);
            if (invalidate)
                target.Colors.push_back({Output.GetNormalRoughness(), {}, load});
            if (TemporalMasks != uint32_t(-1))
                target.Colors.push_back({SceneGraph->Texture(TemporalMasks), {}, load});
            return target;
        }
        KANS_API std::array<RenderHardware::Handle<RenderHardware::Texture>, 3> GetMaterialEnvironment();
        std::shared_ptr<RenderHardware::Device> GetDevice() const { return Services.GetDevice(); }
        KANS_API bool IncludesSection(UUID entity, UUID instanceRoot, const GpuMesh* mesh, uint32_t section) const;
        KANS_API StaticBatchStatistics PrepareStaticBatches(size_t worldDrawCount);
        KANS_API void                  RegroupStaticBatches(StaticBatchCache& cache, StaticBatchStatistics& stats);
        std::optional<std::vector<RenderWorld::DrawProxy>> BatchedShadowDraws;
        KANS_API void                                      PrepareDrawLists();
        KANS_API void                                      PrepareMeshLods();
        KANS_API bool DetailCulled(float threshold, const Bounds& worldBounds) const;
        KANS_API uint8_t
        MeshLodFor(const GpuMesh&, const MeshKey&, UUID, UUID, const glm::mat4&, const Bounds&, uint32_t section);
        KANS_API uint8_t ShadowLodFor(const GpuMesh&, const RenderWorld::DrawProxy&);
        KANS_API         std::shared_ptr<const MaterialBatchList>
                         SelectMaterialBatchLods(const RenderView&, std::shared_ptr<const MaterialBatchList>) const;
        bool      MeshLodsEnabled = true;
        bool      HasSelectedLods = false;
        glm::mat4 LodViewProjection {1};
        float     LodProjectionScale = 0, LodScreenBias = 1;
        KANS_API bool    HasMaterialPass(const RenderView& view, const std::string& tag);
        KANS_API void    DrawShaderMaterials(
            RenderHardware::CommandList&                                                       commands,
            const std::function<void(const RenderHardware::Handle<RenderHardware::Texture>&)>& sampled   = {},
            const std::string&                                                                 tag       = {},
            const RenderView*                                                                  view      = nullptr,
            RenderHardware::Handle<RenderHardware::CommandList>*                               finalPost = nullptr,
            std::optional<bool>                                                                transparentOnly = {},
            GpuMeshCullPass*                                                                   cull       = nullptr,
            size_t                                                                             firstOrder = 0,
            size_t                                                                             endOrder   = SIZE_MAX);
        KANS_API void SubmitPrefabPreview(const PrefabPreview& preview);
        KANS_API void AppendPrefabPreviewDraws(const PrefabPreview& preview, std::vector<MeshDraw>& draws);
        KANS_API void AppendEntityDraws(UUID entity, uint32_t id, std::vector<MeshDraw>& draws);
        KANS_API void DrawModelGeometry(const ViewGeometryDraw& draw, RenderHardware::CommandList& commands);
        KANS_API void DrawSkybox(const ViewSkybox& sky, RenderHardware::CommandList& commands);
    };
} // namespace Kans
