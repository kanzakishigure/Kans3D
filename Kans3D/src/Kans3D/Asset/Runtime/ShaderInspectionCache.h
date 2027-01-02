#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "ShaderData.h"
#include <algorithm>

namespace Kans
{
    // A material edit can ask for the same reflection during schema lookup, packing and GPU binding.
    // Keep one successful inspection per thread. Shader programs can be edited in place, so neither
    // object addresses nor asset IDs identify the bytecode.
    class ShaderInspectionCache
    {
    public:
        uint64_t Inspections() const { return m_Inspections; }

    private:
        friend std::variant<std::vector<ShaderStageReflection>, AssetError> InspectShaderProgram(const ShaderProgramCode&);

        const std::vector<ShaderStageReflection>* Find(const ShaderProgramCode& code) const
        {
            if (m_Code.Modules.empty() ||
                !std::equal(m_Code.Modules.begin(), m_Code.Modules.end(), code.Modules.begin(), code.Modules.end(),
                            [](const ShaderModuleCode& a, const ShaderModuleCode& b) {
                                return a.Stage == b.Stage && a.EntryPoint == b.EntryPoint && a.Words == b.Words;
                            }))
                return nullptr;
            return &m_Reflection;
        }

        void Store(const ShaderProgramCode& code, const std::vector<ShaderStageReflection>& reflection)
        {
            // Publish the pair only after both copies succeed.
            auto program = code;
            auto stages  = reflection;
            m_Code       = std::move(program);
            m_Reflection = std::move(stages);
            ++m_Inspections;
        }

        ShaderProgramCode                  m_Code;
        std::vector<ShaderStageReflection> m_Reflection;
        uint64_t                           m_Inspections = 0;
    };

    KANS_API ShaderInspectionCache& ShaderInspections();
} // namespace Kans
