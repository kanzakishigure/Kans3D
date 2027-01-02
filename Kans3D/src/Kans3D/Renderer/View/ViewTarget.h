#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <glm/glm.hpp>
#include "Kans3D/Core/Debug/ErrorBoundary.h"
#include "Kans3D/Renderer/Passes/AntiAliasingPass.h"
#include "Kans3D/Renderer/Passes/Upscaling.h"
#include "Kans3D/Renderer/Graph/RenderGraph.h"
#include "Kans3D/Renderer/Features/RenderFeature.h"
namespace Kans
{
    // Per-viewport allocations. Resources and pool release before the device lease.
    struct ShadowResources;
    struct StaticBatchCache;
    struct MeshLodHistory;
    struct DrawPreparationCache;
    struct RenderFrame;
    class GpuMeshCulling;
    struct FogState;
    struct ClusterLightStorage;
    struct TemporalState;
    struct RayShadowState;
    class Fsr3Upscaler;
    class AutoExposurePass;
    class ViewTarget
    {
        std::shared_ptr<RenderHardware::Device> m_Device;

    public:
        // Covers view construction as well as graph compilation/recording. Retry on every call.
        template<class F>
        bool TryRender(const std::string& name, F&& render)
        {
            if (m_Error.Try(name, std::forward<F>(render)))
                return true;
            RecoverFailedFrame();
            return false;
        }
        const ErrorBoundary& GetError() const { return m_Error; }
        explicit KANS_API
        ViewTarget(std::shared_ptr<RenderHardware::Device> device, uint32_t outputs = 2, bool sampledDepth = true);
        ViewTarget(const ViewTarget&)                                                                    = delete;
        ViewTarget&                                                         operator=(const ViewTarget&) = delete;
        void                                                                Resize(glm::uvec2 size);
        ViewTarget&                        ConfigureRenderTarget(glm::uvec2 size, float ratio);
        const std::shared_ptr<ViewTarget>& GetRenderTarget() const { return m_RenderTarget; }
        KANS_API void                      EnsureSampledDepth();
        void                                                                EnsureNormalRoughness();
        RenderHardware::Handle<RenderHardware::Texture>                     EnsureContactDepth();
        void                                                                EnsureVelocity();
        RenderHardware::Handle<RenderHardware::Texture>                     EnsureTemporalMasks();
        // previousUV - currentUV, unjittered [0,1] UV units, origin top-left; FSR scale (1,1).
        RenderHardware::Handle<RenderHardware::Texture> GetVelocity() const
        {
            return m_VelocityValid ? m_SceneVelocity : nullptr;
        }
        glm::vec2      GetJitter() const { return m_Jitter; }
        void           SetJitter(glm::vec2 jitter) { m_Jitter = jitter; }
        std::shared_ptr<FogState>&           GetFogStorage() { return m_Fog; }
        std::shared_ptr<ClusterLightStorage>& GetClusterLightStorage() { return m_ClusterLights; }
        std::shared_ptr<struct PathHistory> Path;
        uint32_t PathSamples = 0;
        double PathSeconds = 0;
        void ResetPathHistory()
        {
            Path.reset();
            PathSamples = 0;
            PathSeconds = 0;
        }
        TemporalState& GetTemporalState();
        std::shared_ptr<RayShadowState> RayShadows;
        std::shared_ptr<AutoExposurePass>&   GetAutoExposure() { return m_AutoExposure; }
        void           InvalidateTemporalHistory();
        Fsr3Upscaler&                        EnsureFsr3Upscaler();
        const std::shared_ptr<Fsr3Upscaler>& GetFsr3Upscaler() const { return m_Fsr3Upscaler; }
        void                                 ReleaseFsr3Upscaler() { m_Fsr3Upscaler.reset(); }
        uint64_t       GetFrameNumber() const { return m_FrameNumber; }
        // RG: world normal octahedron in [0,1]; B: perceptual roughness;
        // A: 0 background, 1 valid normal, 2 reconstruct normal from depth.
        // Null for frames without a prepass; the allocation is retained until Resize.
        RenderHardware::Handle<RenderHardware::Texture> GetNormalRoughness() const
        {
            return m_NormalRoughnessValid ? m_NormalRoughness : nullptr;
        }
        bool     IsNormalRoughnessValid() const { return m_NormalRoughnessValid; }
        uint64_t NextFrameNumber()
        {
            m_NormalRoughnessValid = false;
            m_VelocityValid        = false;
            m_Jitter               = {};
            return ++m_FrameNumber;
        }
        DynamicResolutionController&  GetDynamicResolution() { return m_DynamicResolution; }
        ViewTarget*                   PictureTarget() const { return m_Picture.get(); }
        FrameProfiler& GetFrameProfiler() { return m_PresentationProfiler ? *m_PresentationProfiler : m_Profiler; }
        KANS_API std::shared_ptr<GraphCapture> GetGraphCapture(); // Lazy; only allocated on request.
        const std::shared_ptr<RenderHardware::Device>&                      GetDevice() const { return m_Device; }
        glm::uvec2                                                          GetSize() const { return m_Size; }
        const std::vector<RenderHardware::Handle<RenderHardware::Texture>>& GetColors() const { return m_Colors; }
        const RenderHardware::Handle<RenderHardware::Texture>&              GetHDR() const { return m_HDR; }
        const RenderHardware::Handle<RenderHardware::Texture>&              GetDepth() const { return m_Depth; }
        std::shared_ptr<ShadowResources>&                                   GetShadowStorage() { return m_Shadows; }
        RenderFeatureSet& GetDefaultFeatures() { return m_DefaultFeatures; }
        ScatteringFilter Diffusion;
        std::array<ScatteringFilter::Image, 3> DiffusionTargets;
        ReconstructionFilter& GetReconstructionFilter() { return m_ReconstructionFilter; }
        TransientTexturePool&                                               GetTransientPool() { return m_Pool; }
        const TransientTexturePool&                                         GetTransientPool() const { return m_Pool; }
        RenderGraph::CompileCache&    GetGraphCompileCache() { return m_GraphCompileCache; }
        KANS_API RenderHardware::RenderingDesc Target(RenderHardware::LoadOp load, bool hdr = false) const;
        // Compatibility: output indices 2 and 3 select depth with two colors.
        KANS_API uintptr_t GetOutput(uint32_t index) const;

        std::shared_ptr<struct ClusterHistory> Clusters;
        std::shared_ptr<GpuMeshCulling>& GetGpuMeshCulling() { return m_GpuMeshCulling; }

    private:
        KANS_API void                                                RecoverFailedFrame();
        ErrorBoundary                                                m_Error;
        uint32_t                                                     m_OutputCount;
        bool                                                         m_SampledDepth;
        glm::uvec2                                                   m_Size {};
        std::shared_ptr<ViewTarget>                                  m_RenderTarget;
        float                                                        m_RenderRatio = 1.f;
        std::vector<RenderHardware::Handle<RenderHardware::Texture>> m_Colors;
        RenderHardware::Handle<RenderHardware::Texture>              m_HDR, m_Depth;
        RenderHardware::Handle<RenderHardware::Texture>              m_NormalRoughness;
        RenderHardware::Handle<RenderHardware::Texture>              m_ContactDepth;
        bool                                                         m_NormalRoughnessValid = false;
        RenderHardware::Handle<RenderHardware::Texture>              m_SceneVelocity;
        RenderHardware::Handle<RenderHardware::Texture>              m_TemporalMasks;
        bool                                                         m_VelocityValid = false;
        glm::vec2                                                    m_Jitter {0};
        std::shared_ptr<AutoExposurePass>                            m_AutoExposure;
        std::shared_ptr<Fsr3Upscaler>                                m_Fsr3Upscaler;
        std::shared_ptr<TemporalState>                               m_Temporal;
        std::shared_ptr<FogState>                                    m_Fog;
        std::shared_ptr<ClusterLightStorage>                         m_ClusterLights;
        std::shared_ptr<struct PlaneLightingCache>                   m_PlaneLighting;
        std::shared_ptr<ShadowResources>                             m_Shadows;
        std::shared_ptr<GpuMeshCulling>                              m_GpuMeshCulling;
        std::shared_ptr<StaticBatchCache>                            m_StaticBatches;
        std::shared_ptr<MeshLodHistory>                              m_MeshLodHistory;
        std::shared_ptr<DrawPreparationCache>                        m_DrawPreparation;
        friend struct RenderFrame;
        friend class Renderer;
        std::map<uint64_t, std::shared_ptr<ViewTarget>>              m_CameraTargets;
        TransientTexturePool                                         m_Pool;
        RenderGraph::CompileCache                                    m_GraphCompileCache;
        uint64_t                                                     m_FrameNumber = 0;
        std::shared_ptr<ViewTarget>                                  m_Picture, m_PixelSprites, m_MaterialPixels;
        FrameProfiler                                                m_Profiler;
        // Camera and picture targets are owned by the presentation target.
        FrameProfiler*                                               m_PresentationProfiler = nullptr;
        DynamicResolutionController                                  m_DynamicResolution;
        std::shared_ptr<GraphCapture>                                m_Capture;
        RenderFeatureSet                                             m_DefaultFeatures;
        ReconstructionFilter                                         m_ReconstructionFilter;
    };
} // namespace Kans
