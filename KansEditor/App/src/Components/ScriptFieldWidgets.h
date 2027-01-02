#pragma once
#include <cctype>
#include <string>
#include <glm/gtc/quaternion.hpp>

namespace Kans::ComponentEditors
{
    inline std::string ScriptLabel(const std::string& key)
    {
        std::string result;
        bool        start = true;
        for (size_t i = key.rfind("m_", 0) == 0 ? 2 : 0; i < key.size(); ++i)
        {
            unsigned char ch = key[i];
            if (ch == '_')
            {
                start = true;
                continue;
            }
            if (!start && std::isupper(ch))
                start = !std::isupper((unsigned char)key[i - 1]) ||
                        (i + 1 < key.size() && std::islower((unsigned char)key[i + 1]));
            if (start && !result.empty())
                result += ' ';
            result += start ? char(std::toupper(ch)) : char(ch);
            start = false;
        }
        return result.empty() ? key : result;
    }

    struct ScriptRotation
    {
        glm::vec3 Degrees {};
        glm::quat Last {};
        bool      HasEdit = false;

        void Read(glm::quat q)
        {
            if (!HasEdit || glm::length(q - Last) > 1.e-6f)
            {
                Degrees = glm::degrees(glm::eulerAngles(q));
                HasEdit = false;
            }
            for (int i = 0; i < 3; ++i)
                if (glm::abs(Degrees[i]) < 0.0005f)
                    Degrees[i] = 0.f;
        }
        glm::quat Write()
        {
            HasEdit = true;
            Last    = glm::quat(glm::radians(Degrees));
            return Last;
        }
    };
} // namespace Kans::ComponentEditors
