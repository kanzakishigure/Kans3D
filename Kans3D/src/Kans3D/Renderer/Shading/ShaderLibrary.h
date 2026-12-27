#pragma once
#include <memory>
#include "ShaderVariant.h"

namespace Kans
{
    class ShaderLibrary
    {
    public:
        void                     Add(const std::string& key, const ShaderProgramCode& code);
        const ShaderProgramCode* Find(const std::string& key) const;
        void                     AddBuiltin(const std::string& key, const ShaderData& data);
        const ShaderData&        Builtin(const std::string& key) const;
        size_t                   Size() const { return m_Programs.size(); }
        std::vector<std::byte>   Encode() const;
        static ShaderLibrary     Decode(const std::vector<std::byte>& bytes);

    private:
        std::map<std::string, ShaderData>        m_Builtins;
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

    // Install before creating renderer resources. Null selects project mode.
    void                                 SetShaderLibrary(std::shared_ptr<const ShaderLibrary> library);
    std::shared_ptr<const ShaderLibrary> GetShaderLibrary();
    std::string                          ShaderSourceKey(ShaderOperation                           operation,
                                                         const std::string&                        first,
                                                         const std::string&                        second   = {},
                                                         const std::map<std::string, std::string>& includes = {},
                                                         uint32_t                                  argument = 0);
} // namespace Kans
