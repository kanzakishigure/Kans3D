#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "InternalShader.h"

namespace Kans::Shaders
{
    struct Source
    {
        std::string                               Label, Vertex, Fragment, Compute;
        const std::map<std::string, std::string>* Includes = nullptr;
        bool                                      Skin = false, Particles = false, Bindless = false;

        auto Create(RenderHardware::Device& device) const
        {
            return CreateInternalShader(device, Label, Vertex, Fragment);
        }
        const InternalShaderData& Product() const
        {
            if (Compute.empty())
                return GetInternalShaderData(Label, Vertex, Fragment);
            if (Includes)
                return GetInternalComputeShaderData(Label, Compute, *Includes);
            return GetInternalComputeShaderData(Label, Compute);
        }
        template<class Services>
        auto Program(Services& services) const
        {
            return services.GetInternalProgram(Label.c_str(), Vertex.c_str(), Fragment.c_str());
        }
    };

    struct Family
    {
        unsigned Count;
        Source (*Get)(unsigned);

        Source operator()(unsigned index = 0) const { return Get(index); }
    };

#define KANS_SHADER_FAMILY(id, unit) extern KANS_API const Family id;
#include "Kans3D/Renderer/Shading/ShaderFamilies.inc"
#undef KANS_SHADER_FAMILY
} // namespace Kans::Shaders
