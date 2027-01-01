#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <atomic>
#include <optional>
#include <set>
#include "Kans3D/RHI/RHI.h"
#include "Kans3D/Renderer/Shading/Library/ShaderLibrary.h"

namespace Kans
{
    std::optional<uint32_t> PreparedHitIndex(const RenderHardware::RayTracingPipelineDesc& pipeline,
                                             const RenderHardware::RayTracingHitGroup&     hit);
    enum class PipelineKind : uint32_t
    {
        Graphics,
        Compute,
        Ray,
        HitLibrary
    };
    struct PipelineRecipe
    {
        PipelineKind Kind = PipelineKind::Graphics;
        // Graphics and compute use one program. Ray pipelines use individual stages.
        std::string Program;
        // Optional replacement stages keep independent geometry and surface variants shareable.
        std::string                                      Vertex, Fragment;
        ShaderProgramCode                                GraphicsProgram(const ShaderLibrary& shaders) const;
        std::vector<RenderHardware::BindGroupLayoutDesc> Layouts;
        uint32_t                                         PushBytes = 0;
        bool                                             SingleSampleView = false;
        bool                                             Fsr = false, ExtendedStorage = false;
        bool                                             Bindless = false, RayQuery = false, InvocationReorder = false;
        // Scheduling metadata is separate from the native pipeline key.
        bool                                             StageSurface = false;
        // Only value fields are encoded. Do not attach live resources.
        RenderHardware::PipelineDesc Graphics;
        struct Hit
        {
            std::string Closest, Any, Intersection;
        };
        std::vector<std::string> Miss, Callable, Libraries;
        std::vector<Hit>         Hits;
        uint32_t                 Recursion = 1, PayloadBytes = 0, AttributeBytes = 8;
    };

    class ScenePipelineJobs
    {
    public:
        std::map<std::string, std::vector<std::shared_future<void>>> Scenes;
        std::vector<std::string>                                     Selected;
        std::vector<std::shared_future<void>>                        All;
        std::function<void(const std::string&)>                      Prioritize;
        std::function<void()>                                        Drain;
        KANS_API bool                                                Ready(const std::string& path) const;
    };

    class PipelineLibrary
    {
    public:
        uint32_t                       RequestedSamples = 15;
        std::string            Add(PipelineRecipe recipe, const ShaderLibrary& shaders);
        KANS_API std::vector<std::byte> Encode() const;
        static KANS_API PipelineLibrary Decode(const std::vector<std::byte>& bytes, const ShaderLibrary& shaders);
        KANS_API std::vector<std::future<void>> Prepare(RenderHardware::Device&                  device,
                                                        std::shared_ptr<const ShaderLibrary>     shaders,
                                                        std::shared_ptr<const std::atomic<bool>> cancelled = {},
                                                        std::vector<std::string>*                keys      = nullptr,
                                                        bool                                     stageGraphics = false,
                                                        std::vector<std::function<void()>>* deferred = nullptr) const;
        void                           Prioritize(const PipelineLibrary& startup);
        void                           RecordScene(const std::string& path, const PipelineLibrary& scene);
        KANS_API ScenePipelineJobs              PrepareScenes(RenderHardware::Device&                  device,
                                                              std::shared_ptr<const ShaderLibrary>     shaders,
                                                              std::shared_ptr<const std::atomic<bool>> cancelled) const;
        KANS_API PipelineLibrary                TakeLater();
        const auto&            Records() const { return m_Records; }

    private:
        uint32_t m_StartupSamples = 0;
        std::map<std::string, PipelineRecipe> m_Records;
        // Recipes outside every scene's requirements can still be requested by a script.
        std::map<std::string, PipelineRecipe> m_OnDemand;
        std::set<std::string>                        m_Later;
        std::map<std::string, std::set<std::string>> m_Scenes;
    };
} // namespace Kans
