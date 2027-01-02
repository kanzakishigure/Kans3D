#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <filesystem>
#include <map>
#include <optional>
#include <shared_mutex>
#include <tuple>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Core/Window.h"
#include "Kans3D/RHI/Backend.h"
#include "Kans3D/Renderer/Lighting/Environment.h"
#include "Kans3D/Renderer/Passes/AntiAliasingPass.h"
#include "Kans3D/Renderer/Passes/ToneMappingPass.h"
#include "Graph/RenderGraph.h"
#include "View/RenderView.h"
#include "Resource/SelectionTools.h"
#include "Shading/Pipeline/FrameUniforms.h"

namespace Kans
{
    struct IrradianceGrid
    {
        glm::mat4 Basis {1};
        glm::vec3 Extents {};
        glm::ivec3 Size {};
        float Spacing = 1;
        uint32_t Count() const { return Size.x * Size.y * Size.z; }
        KANS_API glm::vec3 Position(uint32_t index) const;
        KANS_API           IrradianceGrid(const IrradianceVolumeComponent&, glm::mat4, uint32_t limit);
    };
    struct RadianceProbe
    {
        glm::vec3 SH[9] {};
        float BackFaces = 0;
    };
    struct IrradianceBake
    {
        UUID Id;
        IrradianceVolumeComponent Settings;
        IrradianceGrid Grid;
        uint64_t Signature;
        std::vector<RadianceProbe> Samples;
        Ref<const TextureAsset> Previous;
        KANS_API TextureData       Finish() const;
    };
    class ViewTarget;
    class SpriteBatch;
    class TextRenderer;
    class UIRenderer;
    struct RenderResult
    {
        glm::vec2                                   PictureShift {0};
        RenderView       View;
        std::vector<std::pair<std::string, double>> CameraMilliseconds;
        size_t                                      CameraPasses          = 0;
        double                                      CameraGpuMilliseconds = 0;
        RenderGraph      Graph;
        SceneRenderStats Stats;
        SpriteStatistics SpriteStats;
        FrameStatistics                           FrameStats;
        std::shared_ptr<const CapturedGraphFrame> Captures;
        bool             Complete = true;
        AssetLoadRequests                         MissingAssets;
    };
    template<class Result>
    class StartupTask;
    struct EnvironmentPixels
    {
        uint32_t                   Width = 0, Height = 0;
        std::vector<uint16_t>      Half;
        std::optional<std::string> Error;
    };
    struct EnvironmentPrecomputeSizes
    {
        uint32_t Cubemap = UINT32_MAX /* automatic */, Irradiance = 512, Prefilter = 128, BrdfLUT = 512;
    };
    struct EnvironmentLighting
    {
        Environment                                     Maps;
        RenderHardware::Handle<RenderHardware::Texture> Skybox, BrdfLUT, ProbeSky;
    };

    // Render-thread module. Acquire returns the one live module for a device.
    // Consumers hold leases; the implementation keeps a weak registry (no ownership cycle).
    class Renderer : public std::enable_shared_from_this<Renderer>
    {
    public:
        static KANS_API std::shared_ptr<Renderer> Acquire(std::shared_ptr<RenderHardware::Device> device = {});
        static KANS_API void                      Init();
        static KANS_API void                      Init(const Scope<Window>& window);
        static KANS_API void                      Shutdown();
        static KANS_API Ref<Texture2D> GetWhiteTexture();
        KANS_API ~Renderer();
        KANS_API IrradianceBake BeginIrradianceBake(RenderWorld&, UUID);
        KANS_API bool          AdvanceIrradianceBake(RenderWorld&, IrradianceBake&, const RenderView* parent = nullptr);
        KANS_API RadianceProbe ProjectIrradiance(const RenderHardware::Handle<RenderHardware::Texture>&);
        KANS_API TextureData   BakeReflectionProbe(RenderWorld&, UUID);
        KANS_API void          FilterReflectionProbe(const RenderHardware::Handle<RenderHardware::Texture>& source,
                                                     const RenderHardware::Handle<RenderHardware::Texture>& atlas,
                                                     uint32_t                                               slice,
                                                     bool                                                   prefiltered = false);
        KANS_API RenderResult  Render(RenderWorld& world, const RenderView& view, ViewTarget& target);
        KANS_API bool          CaptureCamera(RenderWorld&,
                                             const CameraPass&,
                                             const std::shared_ptr<RenderAssetCache>&,
                                             std::optional<uint32_t>                 layers,
                                             std::optional<std::unordered_set<UUID>> objects,
                                             float                                   time);
        KANS_API Ref<Texture2D> PreviewCamera(RenderWorld&,
                                              const CameraPass&,
                                              const std::shared_ptr<RenderAssetCache>&,
                                              uint64_t frame,
                                              float    time);
        enum class PickMode
        {
            Surface,
            EditorSelection,
            MaterialDrop
        };
        KANS_API ScenePickHit  PickSceneSurface(RenderWorld&               world,
                                                const RenderView&          view,
                                                glm::uvec2                 pixel,
                                                PickMode                   mode  = PickMode::Surface,
                                                std::vector<ScenePickHit>* stack = nullptr);
        KANS_API void          AppendEntityDraws(RenderWorld&           world,
                                                 const RenderView&      view,
                                                 UUID                   entity,
                                                 uint32_t               id,
                                                 std::vector<MeshDraw>& draws);
        KANS_API void          AppendEntityDraws(RenderWorld&             world,
                                                 const RenderView&        view,
                                                 const std::vector<UUID>& entities,
                                                 uint32_t                 id,
                                                 std::vector<MeshDraw>&   draws);
        KANS_API SpriteBatch&  GetSpriteBatch();
        KANS_API TextRenderer& GetTextRenderer();
        KANS_API UIRenderer&   GetUIRenderer();
        SelectionOutline& GetOutlineService() { return m_Outline; }
        Renderer(const Renderer&)            = delete;
        Renderer& operator=(const Renderer&) = delete;

        std::shared_ptr<RenderHardware::Device> GetDevice() const { return m_Device; }
        // Manager must outlive all its cache leases. Last lease releases the cache,
        // allowing a manager to be destroyed without a dangling module-owned cache.
        KANS_API std::shared_ptr<RenderAssetCache> AcquireAssetCache(AssetManager& assets);
        KANS_API std::shared_ptr<EnvironmentLighting> PrepareEnvironment(const std::filesystem::path& path,
                                                                         EnvironmentPrecomputeSizes   sizes   = {},
                                                                         bool                         refresh = false,
                                                                         Window* startup = nullptr);
        // Keep polling with the same path while pending. Only CPU decoding runs off-thread.
        KANS_API std::shared_ptr<EnvironmentLighting> PrepareEnvironment(const std::filesystem::path&    path,
                                                                         EnvironmentPrecomputeSizes      sizes,
                                                                         bool                            refresh,
                                                                         Window*                         startup,
                                                                         StartupTask<EnvironmentPixels>* pending);
        KANS_API std::shared_ptr<EnvironmentLighting> UpdateEnvironment(const std::filesystem::path& path,
                                                                        EnvironmentPrecomputeSizes   sizes = {});
        uint64_t GetEnvironmentPrecomputeCount() const { return m_EnvironmentPrecomputeCount; }
        KANS_API std::array<RenderHardware::Handle<RenderHardware::Texture>, 3>
                 GetMaterialEnvironment(const EnvironmentLighting& lighting, bool asynchronous = false);
        const RenderHardware::Handle<RenderHardware::Sampler>& GetMaterialEnvironmentSampler() const
        {
            return m_IBLSampler;
        }
        EntityPicker&    GetPickingService() { return m_Picker; }
        std::shared_ptr<FrameUniforms> AcquireFrameUniforms() { return FrameUniforms::Acquire(m_Uniforms); }
        KANS_API RenderHardware::Handle<RenderHardware::ComputePipeline> GetParticleLightingPipeline();
        ToneMappingPass& GetToneMapping() { return m_ToneMapping; }
        AntiAliasingPass& GetAntiAliasing() { return m_AntiAliasing; }
        KANS_API const GpuMesh&                                          GetCube();
        KANS_API                                                         RenderHardware::Handle<RenderHardware::Shader>
                 GetInternalProgram(const char* name, const char* vertex, const char* fragment);
        KANS_API RenderHardware::Handle<RenderHardware::Pipeline>
                 CachedPipeline(const RenderHardware::PipelineDesc& desc);
        KANS_API RenderHardware::PipelineDesc
                 ScenePipeline(const char* name, const char* vertex, const char* fragment, bool sampled);

    private:
        RenderResult RenderCameras(RenderWorld&, const RenderView&, ViewTarget&);
        RenderResult RenderSingle(RenderWorld&, const RenderView&, ViewTarget&);
        void         ComposeCamera(ViewTarget&                                            source,
                                   const RenderHardware::Handle<RenderHardware::Texture>& colour,
                                   const RenderHardware::Handle<RenderHardware::Texture>& depth,
                                   glm::uvec4                                             rect,
                                   CameraClear                                            clear,
                                   bool                                                   seed      = false,
                                   bool                                                   linear    = false,
                                   bool                                                   erase     = false,
                                   FrameProfiler*                                         timing    = nullptr,
                                   uint64_t                                               frame     = 0,
                                   const PictureSettings*                                 picture   = nullptr,
                                   glm::vec2                                              shift     = {},
                                   bool                                                   clearBars = true);
        RenderHardware::Handle<RenderHardware::BindGroupLayout> m_CameraLayout;
        RenderHardware::Handle<RenderHardware::Sampler>         m_CameraSampler, m_SmoothSampler;
        std::map<std::tuple<RenderHardware::Format, bool, CameraClear, bool, bool, bool>,
                 RenderHardware::Handle<RenderHardware::Pipeline>>
             m_CameraPipelines;
        bool CaptureProbeFace(RenderWorld&, UUID, glm::vec3, float, RenderHardware::Handle<RenderHardware::Texture>,
                              uint32_t, const RenderView*, bool irradiance = false, Ref<const TextureAsset> previous = {});
        void PrepareIrradianceVolumes(struct RenderFrame&, ViewTarget&, FrameStatistics::VolumeStats&);
        RenderHardware::Handle<RenderHardware::ComputePipeline> m_ProjectSH;
        uint32_t m_CapturedIrradiance = 0;
        void PrepareReflectionProbes(RenderWorld&, RenderView&, FrameStatistics::ProbeStats&);
        RenderHardware::Handle<RenderHardware::ComputePipeline> m_ProbeFilter;
        RenderHardware::Handle<RenderHardware::ComputePipeline> m_ProbeCopy;
        explicit KANS_API                           Renderer(std::shared_ptr<RenderHardware::Device> device);
        std::shared_ptr<RenderHardware::Device> m_Device;
        std::vector<std::shared_ptr<FrameUniforms>> m_Uniforms;
        Ref<Texture2D>                          m_White;
        struct AssetCacheEntry
        {
            Scope<RenderAssetCache>         Cache;
            std::weak_ptr<RenderAssetCache> Lease;
        };
        std::unordered_map<AssetManager*, AssetCacheEntry> m_AssetCaches;
        std::map<std::tuple<std::string, uint32_t, uint32_t, uint32_t, uint32_t>, std::shared_ptr<EnvironmentLighting>>
                 m_Environments;
        uint64_t m_EnvironmentPrecomputeCount = 0;
        std::map<std::tuple<std::string, std::string, std::string>, RenderHardware::Handle<RenderHardware::Shader>>
                                                                                          m_InternalPrograms;
        struct PipelineShard
        {
            std::shared_mutex                                                                 Mutex;
            std::unordered_map<std::string, RenderHardware::Handle<RenderHardware::Pipeline>> Entries;
        };
        std::array<PipelineShard, 16>                                                     m_InternalPipelines;
        RenderHardware::Handle<RenderHardware::ComputePipeline>                           m_ParticleLightingPipeline;
        RenderHardware::Handle<RenderHardware::Sampler>                                   m_IBLSampler;
        std::shared_future<RenderHardware::Handle<RenderHardware::Pipeline>>              m_BrdfPipeline;
        std::array<RenderHardware::Handle<RenderHardware::Texture>, 3>                    m_BlackEnvironment;
        std::optional<GpuMesh>                                                            m_Cube;
        EntityPicker                                                                      m_Picker;
        SelectionOutline                                                                  m_Outline;
        std::unique_ptr<UIRenderer>                                                       m_UI;
        std::unique_ptr<TextRenderer>                                                     m_Text;
        std::unique_ptr<SpriteBatch>                                                      m_Sprites;
        ToneMappingPass                                                                   m_ToneMapping;
        AntiAliasingPass                                                                  m_AntiAliasing;
    };
} // namespace Kans
