#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <optional>
#include <string>
#include <vector>
#include <glm/glm.hpp>

namespace Kans
{
    struct RichSpan
    {
        uint32_t                 Begin = 0;
        int                      Size  = 0;
        bool                     Bold  = false;
        std::optional<glm::vec4> Color;
        std::string              Icon, Link;
        uint32_t                 LinkIndex = 0;
    };
    struct RichText
    {
        std::string           Text;
        std::vector<RichSpan> Spans;
        std::vector<uint32_t> SourceOffsets;
    };
    KANS_API std::optional<RichText> ParseRichText(const std::string& source);
} // namespace Kans
