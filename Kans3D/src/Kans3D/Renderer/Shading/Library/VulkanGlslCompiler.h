#pragma once
#include <spirv_cross/spirv_glsl.hpp>

namespace Kans
{
    class VulkanGlslCompiler final : public spirv_cross::CompilerGLSL
    {
    public:
        explicit VulkanGlslCompiler(const std::vector<uint32_t>& words) : CompilerGLSL(words)
        {
            auto options             = get_common_options();
            options.version          = 450;
            options.vulkan_semantics = true;
            set_common_options(options);
        }

    private:
        std::string image_type_glsl(const spirv_cross::SPIRType& type, uint32_t id, bool member) override
        {
            // A stage may declare a shadow sampler without any Dref instructions.
            // Preserve its descriptor contract when generating GLSL for recompilation.
            if (type.basetype == spirv_cross::SPIRType::SampledImage && type.image.depth)
                comparison_ids.insert(id);
            return CompilerGLSL::image_type_glsl(type, id, member);
        }
    };
} // namespace Kans
