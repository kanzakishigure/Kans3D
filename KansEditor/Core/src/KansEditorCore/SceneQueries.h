#pragma once
#include "SceneOperations.h"
namespace Kans
{
    struct RenderView;
}
namespace Kans::SceneQueries
{
    using Json   = nlohmann::json;
    namespace fs = std::filesystem;
    Json Inspect(Scene&, const Json&, const fs::path&);
    Json Validate(Scene&,
                  AssetManager&,
                  const fs::path&,
                  const fs::path&,
                  const std::shared_ptr<RenderHardware::Device>&,
                  const std::map<SourceAssetID, std::string>&);
    using SourcePath = std::function<std::string(SourceAssetID)>;
    void       CheckPictureFiles(const std::vector<Json>& requests, const fs::path& scene = {});
    RenderView CaptureView(Scene& scene, glm::uvec2 size);
    Json Render(Scene&,
                AssetManager&,
                const Json&,
                const std::shared_ptr<RenderHardware::Device>&,
                bool              windowDevice = false,
                const SourcePath& sourcePath   = {});
} // namespace Kans::SceneQueries
