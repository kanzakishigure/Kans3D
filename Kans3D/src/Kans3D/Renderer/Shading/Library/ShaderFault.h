#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/RHI/PipelineDiagnostics.h"
#include <stdexcept>
#include <map>
#include <string>

namespace Kans
{
    class KANS_TYPE_API MissingShader final : public std::runtime_error
    {
    public:
        MissingShader(const std::string& key, const std::string& material, const std::string& pass);
    };

    KANS_API std::string ShaderFaultMessage();
    KANS_API unsigned    MissingShaderCount();
    KANS_API unsigned    MissingPipelineCount();
    KANS_API unsigned    FailedPipelineCount();
    KANS_API std::map<std::string, unsigned> UnannouncedPluginPipelines();
    KANS_API void        CheckPackagedPipelines();
    class ShaderDrawScope
    {
    public:
        explicit ShaderDrawScope(const std::string& material);
        ~ShaderDrawScope();
        ShaderDrawScope(const ShaderDrawScope&)            = delete;
        ShaderDrawScope& operator=(const ShaderDrawScope&) = delete;

    private:
        const std::string* m_Previous;
    };
} // namespace Kans
