#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <array>
#include "Kans3D/Renderer/Passes/PostProcessSettings.h"
#include "Kans3D/Renderer/Features/RenderFeature.h"
namespace Kans
{
    class KANS_TYPE_API BloomFeature final : public RenderFeature
    {
    public:
        KANS_API void Prepare(RenderView& view, RenderFrame& frame) override;
        bool RunsAt(RenderExtensionPoint point) const override
        {
            return point == RenderExtensionPoint::BeforePostProcess;
        }
        KANS_API void AddPasses(RenderExtensionPoint point, const RenderFeatureContext& context) override;
        // Half-resolution level zero, capped at ten levels and an approximately eight-pixel short side.
        static std::vector<glm::uvec2> Levels(glm::uvec2 viewport, uint32_t mipLimit = 10);
        // The same graph builder is usable with an already-linear HDR input (including GPU probes).
        // Returns the filtered half-resolution bloom. Disabled calls return hdr and add nothing.
        GraphTexture AddBloomPasses(RenderGraph&                                    graph,
                                    GraphTexture                                    hdr,
                                    glm::uvec2                                      viewport,
                                    const BloomSettings&                            settings,
                                    float                                           exposure,
                                    RenderHardware::Handle<RenderHardware::Texture> dirt         = {},
                                    RenderHardware::Handle<RenderHardware::Texture> autoExposure = {},
                                    uint32_t                                        mipLimit     = 10,
                                    const LensSettings&                             lens         = {});

    private:
        struct Parameters
        {
            glm::vec4 OutputSize {0}, Curve {0}, Options {0}, Tint {1}, Lens {0};
        };
        struct Prepared
        {
            RenderHardware::Handle<RenderHardware::Pipeline>        Pipeline;
            RenderHardware::Handle<RenderHardware::BindGroupLayout> Layout;
            RenderHardware::Handle<RenderHardware::Sampler>         Sampler;
            RenderHardware::Handle<RenderHardware::Buffer>          Uniforms;
        };
        Prepared PreparePass(RenderHardware::Device& device, unsigned kind, const Parameters& parameters);
        RenderHardware::Handle<RenderHardware::Shader>                  m_Shader;
        RenderHardware::Handle<RenderHardware::BindGroupLayout>         m_Layout;
        RenderHardware::Handle<RenderHardware::Sampler>                 m_Sampler;
        std::array<RenderHardware::Handle<RenderHardware::Pipeline>, 3> m_Pipelines;
    };
} // namespace Kans
