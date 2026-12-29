#pragma once
#include <stdexcept>
#include <string>

namespace Kans
{
    class MissingShader final : public std::runtime_error
    {
    public:
        MissingShader(const std::string& key, const std::string& material, const std::string& pass);
    };

    std::string ShaderFaultMessage();
    unsigned    MissingShaderCount();
    unsigned    MissingPipelineCount();
    unsigned    FailedPipelineCount();
    void        ReportPipelineFailure(const std::string& name, const std::string& reason);
    void        CheckPackagedPipelines();
    bool        CheckingPackagedPipelines();
    void        ReportPipelineMiss(const char* kind, const std::string& key, const std::string& detail = {});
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
