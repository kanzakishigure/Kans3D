#pragma once
#include <map>
#include <memory>
#include <string>
#include "Kans3D/Core/UUID.h"

namespace Kans
{
    class Scene;
    // The player owns the preview. Inspector reads expire with it, including on scene replacement.
    struct TimelineFieldPreview
    {
        Scene*                                                                  World = nullptr;
        std::map<std::pair<UUID, uint64_t>, std::map<std::string, std::string>> Values;
        inline static std::weak_ptr<TimelineFieldPreview>                       Current;
    };
} // namespace Kans
