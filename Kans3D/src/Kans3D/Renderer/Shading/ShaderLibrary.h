#pragma once
#include <future>
#include <memory>
#include "ShaderVariant.h"

namespace Kans
{
    namespace RenderHardware
    {
        class RayTracingPipeline;
        struct RayTracingPipelineDesc;
    } // namespace RenderHardware
    class ShaderLibrary
    {
    public:
        void RememberTrace(const std::shared_ptr<RenderHardware::RayTracingPipeline>& pipeline) const;
        std::shared_ptr<RenderHardware::RayTracingPipeline>
             PreparedTrace(const RenderHardware::RayTracingPipelineDesc& launch) const;
        void Include(const ShaderLibrary& previous)
        {
            m_Builtins.insert(previous.m_Builtins.begin(), previous.m_Builtins.end());
            m_Programs.insert(previous.m_Programs.begin(), previous.m_Programs.end());
        }
        void                     Add(const std::string& key, const ShaderProgramCode& code);
        const ShaderProgramCode* Find(const std::string& key) const;
        void                     AddBuiltin(const std::string& key, const ShaderData& data);
        const ShaderData&        Builtin(const std::string& key) const;
        size_t                   Size() const { return m_Programs.size(); }
        using StoreModule = std::function<void(uint32_t, std::vector<std::byte>)>;
        using ReadModule  = std::function<std::vector<std::byte>(uint32_t)>;
        std::vector<std::byte> Encode(const StoreModule& store = {}) const;
        static ShaderLibrary   Decode(const std::vector<std::byte>& bytes, const ReadModule& read = {});

    private:
        struct Traces
        {
            std::mutex                                                               Mutex;
            std::map<std::string, std::weak_ptr<RenderHardware::RayTracingPipeline>> Pipelines;
        };
        std::shared_ptr<Traces>                               m_Traces = std::make_shared<Traces>();
        std::map<std::string, std::shared_future<ShaderData>> m_Builtins;
        std::map<std::string, ShaderProgramCode> m_Programs;
    };

    using ShaderResult = std::variant<ShaderData, AssetError>;
    const ShaderResult& LookupCachedShader(const ShaderLibrary& library,
                                           const std::string&   key,
                                           const std::string&   label,
                                           bool                 reflect = true);
    ShaderData          RequireShader(ShaderResult result);
    ShaderData          LookupShader(const ShaderLibrary& library,
                                     const std::string&   key,
                                     const std::string&   label,
                                     const std::string&   pass,
                                     bool                 reflect = false);
    ShaderProgramCode   FragmentCode(const ShaderProgramCode& program);
    ShaderData          LookupTransform(const ShaderLibrary& library,
                                        const ShaderData&    source,
                                        ShaderVariantDesc    variant,
                                        const char*          pass);
    ShaderData          LookupFragment(const ShaderLibrary&     library,
                                       const ShaderProgramCode& code,
                                       ShaderVariantDesc        variant,
                                       const char*              pass);

    struct ShaderCookingScope
    {
        ShaderCookingScope();
        ~ShaderCookingScope();
    };
    // Install before creating renderer resources. Null selects project mode.
    void                                 SetShaderLibrary(std::shared_ptr<const ShaderLibrary> library);
    std::shared_ptr<const ShaderLibrary> GetShaderLibrary();
    std::string                          ShaderSourceKey(ShaderOperation                           operation,
                                                         const std::string&                        first,
                                                         const std::string&                        second   = {},
                                                         const std::map<std::string, std::string>& includes = {},
                                                         uint32_t                                  argument = 0);
} // namespace Kans
