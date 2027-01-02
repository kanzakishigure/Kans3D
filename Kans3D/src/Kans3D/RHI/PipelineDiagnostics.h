#pragma once
#include <string>

namespace Kans
{
    struct ShaderProgramCode;
    std::string ShaderProgramKey(const ShaderProgramCode& program);
    void        ReportPipelineFailure(const std::string& name, const std::string& reason);
    bool        CheckingPackagedPipelines();
    void        ReportPipelineMiss(const char* kind, const std::string& key, const std::string& detail = {});
} // namespace Kans
