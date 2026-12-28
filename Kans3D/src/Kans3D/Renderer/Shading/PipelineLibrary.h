#pragma once
#include <atomic>
#include <optional>
#include "Kans3D/RHI/RHI.h"
#include "ShaderLibrary.h"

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
        bool                                             Fsr = false, ExtendedStorage = false;
        bool                                             Bindless = false, RayQuery = false, InvocationReorder = false;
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

    class PipelineLibrary
    {
    public:
        uint32_t                       RequestedSamples = 15;
        std::string            Add(PipelineRecipe recipe, const ShaderLibrary& shaders);
        std::vector<std::byte> Encode() const;
        static PipelineLibrary         Decode(const std::vector<std::byte>& bytes, const ShaderLibrary& shaders);
        std::vector<std::future<void>> Prepare(RenderHardware::Device&                  device,
                                               std::shared_ptr<const ShaderLibrary>     shaders,
                                               std::shared_ptr<const std::atomic<bool>> cancelled = {}) const;
        const auto&            Records() const { return m_Records; }

    private:
        std::map<std::string, PipelineRecipe> m_Records;
    };
} // namespace Kans
