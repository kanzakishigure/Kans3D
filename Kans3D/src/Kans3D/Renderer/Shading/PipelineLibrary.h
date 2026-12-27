#pragma once
#include "Kans3D/RHI/RHI.h"
#include "ShaderLibrary.h"

namespace Kans
{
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
        std::string            Add(PipelineRecipe recipe, const ShaderLibrary& shaders);
        std::vector<std::byte> Encode() const;
        static PipelineLibrary Decode(const std::vector<std::byte>& bytes, const ShaderLibrary& shaders);
        const auto&            Records() const { return m_Records; }

    private:
        std::map<std::string, PipelineRecipe> m_Records;
    };
} // namespace Kans
