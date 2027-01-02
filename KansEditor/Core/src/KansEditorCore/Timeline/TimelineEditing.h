#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <filesystem>
#include <nlohmann/json.hpp>
#include "Kans3D/Timeline/Timeline.h"

namespace Kans
{
    class AssetManager;
    class AssetDocuments;
    std::map<AssetID, Ref<const TimelineAsset>>
    TimelineDraftTree(AssetManager* assets, std::vector<AssetID> pending, const TimelineResolver& lookup);
    class Entity;
    struct TransformComponent;
    KANS_EDITOR_API std::array<glm::vec3, 3> TimelineTransformValues(const TransformComponent& now,
                                                                     const TransformComponent* base);
    KANS_EDITOR_API void                     CheckBindingNames(const TimelineData& data, const std::string& source);
    KANS_EDITOR_API Entity                   ResolveToolEntity(Scene& scene, const std::string& ref);
    void                     CheckTimelineBinding(Scene&                                 scene,
                                                  AssetID                                timeline,
                                                  const std::string&                     id,
                                                  Entity                                 target,
                                                  const std::function<nlohmann::json()>& rows,
                                                  const AssetDocuments*                  documents);
    KANS_EDITOR_API std::string TimelineSnapshot(const std::string& disk);
    nlohmann::json           DescribeTimeline();
    struct TimelineAccess
    {
        std::string                                                    Path;
        std::function<AssetID(const std::string&, const std::string&)> Resolve;
        TimelineResolver                                               Draft;
    };

    std::optional<std::string> TimelineTool(const TimelineAccess&        access,
                                            Scene*                       scene,
                                            AssetManager*                assets,
                                            const std::filesystem::path& project,
                                            const std::string&           op,
                                            const nlohmann::json&        args,
                                            const std::string&           current,
                                            nlohmann::json&              result);
} // namespace Kans
