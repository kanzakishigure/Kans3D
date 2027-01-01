#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <array>
#include <map>
#include <glm/glm.hpp>
#include "Kans3D/RHI/RHI.h"
#include "Kans3D/Renderer/Passes/ColorGradingPass.h"
#include "Kans3D/Renderer/Passes/PostProcessSettings.h"
namespace Kans
{
    // ACES fitted (Narkowicz) + IEC sRGB. Inverse is used only at ordered
    // display -> HDR batch boundaries, never on material output bytecode.
    class ToneMappingPass
    {
    public:
        KANS_API void Record(RenderHardware::Device&                                             device,
                             RenderHardware::CommandList&                                        commands,
                             const RenderHardware::Handle<RenderHardware::Texture>&              source,
                             const std::vector<RenderHardware::Handle<RenderHardware::Texture>>& targets,
                             float                                                               exposure,
                             bool                                                                inverse = false,
                             ToneMappingMode                                        mode    = ToneMappingMode::ACES,
                             const ColorGradingSettings&                            grading = {},
                             const RenderHardware::Handle<RenderHardware::Texture>& userLut = {},
                             const RenderHardware::Handle<RenderHardware::Texture>& autoExposure = {},
                             const LensSettings&                                    lens         = {},
                             uint32_t                                               frameIndex   = 0);
        // Same bytes as Record(..., inverse = true, ...) when every source pixel holds the same
        // value (e.g. the TAA clear): the inverse is solved once into a 1x1 texel of the target
        // format and copied. Multisampled, non-float or differently sized targets fall back to
        // the per-pixel program.
        void         RecordUniformInverse(RenderHardware::Device&                                device,
                                          RenderHardware::CommandList&                           commands,
                                          const RenderHardware::Handle<RenderHardware::Texture>& source,
                                          const RenderHardware::Handle<RenderHardware::Texture>& target,
                                          float                                                  exposure,
                                          ToneMappingMode                                        mode,
                                          const ColorGradingSettings&                            grading,
                                          const RenderHardware::Handle<RenderHardware::Texture>& userLut,
                                          const RenderHardware::Handle<RenderHardware::Texture>& autoExposure);
        static float EffectiveExposure(float exposure);
        static void  PreparePreviewShader();
        bool         PreparePreview(RenderHardware::Device& device);

    private:
        RenderHardware::Handle<RenderHardware::Pipeline> PipelineFor(RenderHardware::Device&,
                                                                     const std::vector<RenderHardware::Format>& formats,
                                                                     uint32_t                                   samples,
                                                                     bool                                       graded,
                                                                     bool autoExposure,
                                                                     bool asynchronous);
        void RecordExtent(RenderHardware::Device&                                             device,
                          RenderHardware::CommandList&                                        commands,
                          const RenderHardware::Handle<RenderHardware::Texture>&              source,
                          const std::vector<RenderHardware::Handle<RenderHardware::Texture>>& targets,
                          float                                                               exposure,
                          bool                                                                inverse,
                          ToneMappingMode                                                     mode,
                          const ColorGradingSettings&                                         grading,
                          const RenderHardware::Handle<RenderHardware::Texture>&              userLut,
                          const RenderHardware::Handle<RenderHardware::Texture>&              autoExposure,
                          uint32_t                                                            width,
                          uint32_t                                                            height,
                          const RenderHardware::Handle<RenderHardware::Texture>&              gradingKey,
                          const LensSettings&                                                 lens       = {},
                          uint32_t                                                            frameIndex = 0);
        RenderHardware::Handle<RenderHardware::Texture>         m_Texel;
        RenderHardware::Handle<RenderHardware::Shader>          m_FillProgram;
        RenderHardware::Handle<RenderHardware::BindGroupLayout> m_FillLayout;
        RenderHardware::Handle<RenderHardware::Sampler>         m_FillSampler;
        std::map<std::pair<RenderHardware::Format, uint32_t>, RenderHardware::Handle<RenderHardware::Pipeline>>
            m_FillPipelines;
        // Matching settings are immutable and can be shared across submitted command lists.
        std::vector<std::pair<std::array<glm::vec4, 5>, RenderHardware::Handle<RenderHardware::Buffer>>> m_Uniforms;
        RenderHardware::Handle<RenderHardware::Shader>                                    m_Programs[2][2][2];
        RenderHardware::Handle<RenderHardware::BindGroupLayout>                           m_Layouts[2][2];
        ColorGradingPass                                                                  m_Grading;
        RenderHardware::Handle<RenderHardware::Sampler>                                   m_Sampler;
        struct PipelineState
        {
            RenderHardware::Handle<RenderHardware::Pipeline>                     Ready;
            std::shared_future<RenderHardware::Handle<RenderHardware::Pipeline>> Pending;
        };
        std::map<std::pair<std::vector<RenderHardware::Format>, uint32_t>, PipelineState> m_Pipelines;
    };
} // namespace Kans
