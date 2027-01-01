#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <yaml-cpp/yaml.h>
#include "Timeline.h"
namespace Kans
{
    KANS_API YAML::Node                              EncodeTimelineNode(const TimelineData&);
    KANS_API TimelineData                            DecodeTimelineNode(const YAML::Node&);
    std::variant<std::vector<std::byte>, AssetError> EncodeTimelineProduct(const TimelineData&);
    std::variant<TimelineData, AssetError>           DecodeTimelineProduct(const std::byte*, size_t);
} // namespace Kans
