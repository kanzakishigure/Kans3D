#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <glm/glm.hpp>
namespace Kans
{
    class Scene;
    class Entity;
    KANS_API const std::vector<std::string>& TimelinePropertyPaths();
    KANS_API std::vector<std::string> EntityRecordPaths(Entity);
    // Stable paths; vector fields may select a trailing .x/.y/.z/.w (or .r/.g/.b/.a).
    // Material.<slot>.<parameter> uses per-instance overrides, never edits the asset.
    KANS_API bool
    TimelineProperty(Scene&, Entity, const std::string& path, glm::vec4& value, bool write, int* width = nullptr);
    KANS_API std::optional<std::pair<std::string_view, std::string_view>> MaterialParameterPath(std::string_view path);
    KANS_API bool TimelineHasComponent(Entity, const std::string& name);
} // namespace Kans
