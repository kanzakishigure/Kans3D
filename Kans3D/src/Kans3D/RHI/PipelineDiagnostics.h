#pragma once
#include <string>

namespace Kans
{
    struct ShaderProgramCode;
    // Only the native creation job has this origin. Plugin callbacks may also draw through the engine.
    struct PluginPipelineScope
    {
        inline static thread_local unsigned Depth = 0;
        PluginPipelineScope() { ++Depth; }
        ~PluginPipelineScope() { --Depth; }
    };
    std::string ShaderProgramKey(const ShaderProgramCode& program);
    const std::string* PipelinePlugin(const void* caller);
    void ReportPluginPipeline(const std::string& plugin, const char* kind, const std::string& key,
                              const std::string& name);
    void        ReportPipelineFailure(const std::string& name, const std::string& reason);
    bool        CheckingPackagedPipelines();
    void        ReportPipelineMiss(const char* kind, const std::string& key, const std::string& detail = {});
} // namespace Kans
