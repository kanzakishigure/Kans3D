#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <array>
#include "Kans3D/Renderer/Features/RenderFeature.h"
namespace Kans
{
    class KANS_TYPE_API DepthOfFieldFeature final : public RenderFeature
    {
    public:
        KANS_API void Prepare(RenderView& view, RenderFrame& frame) override;
        bool RunsAt(RenderExtensionPoint point) const override
        {
            return point == RenderExtensionPoint::BeforePostProcess;
        }
        KANS_API void AddPasses(RenderExtensionPoint, const RenderFeatureContext& context) override;
        // Depth is device depth. Jitter is in depth-texture pixels; zero for the unjittered display depth.
        GraphTexture AddDepthOfFieldPasses(RenderGraph&               graph,
                                           GraphTexture               hdr,
                                           GraphTexture               depth,
                                           glm::uvec2                 display,
                                           const PostProcessSettings& settings,
                                           const glm::mat4&           deviceProjection,
                                           glm::vec2                  jitter = {});

    private:
        struct Parameters
        {
            glm::vec4 Size, Lens, Ranges, Options, Projection, Jitter;
        };
        void
        Record(RenderGraphContext& c, GraphTexture target, std::array<GraphTexture, 4> inputs, const Parameters& p);
        RenderHardware::Handle<RenderHardware::Shader>          m_Shader;
        RenderHardware::Handle<RenderHardware::BindGroupLayout> m_Layout;
        RenderHardware::Handle<RenderHardware::Sampler>         m_Sampler, m_PointSampler;
        RenderHardware::Handle<RenderHardware::Pipeline>        m_Pipeline;
    };
} // namespace Kans
