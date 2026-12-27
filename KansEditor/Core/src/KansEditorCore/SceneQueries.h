#pragma once
#include "SceneOperations.h"
namespace Kans
{
    struct RenderView;
    class Renderer;
    class RenderAssetCache;
}
namespace Kans::SceneQueries
{
    using Json   = nlohmann::json;
    namespace fs = std::filesystem;
    Json TimelineDrafts(Scene& scene, const std::function<const AssetDocument*(SourceAssetID)>& lookup);
    void ApplyTimelineDrafts(Scene& scene, const Json& drafts);
    Json Inspect(Scene&, const Json&, const fs::path&);
    Json Validate(Scene&,
                  AssetManager&,
                  const fs::path&,
                  const fs::path&,
                  const std::shared_ptr<RenderHardware::Device>&,
                  const std::map<SourceAssetID, std::string>&);
    using SourcePath = std::function<std::string(SourceAssetID)>;
    void       CheckPictureFiles(const std::vector<Json>& requests, const fs::path& scene = {});
    Json       MaterialPicture(const std::shared_ptr<Renderer>&         renderer,
                               const std::shared_ptr<RenderAssetCache>& cache,
                               const MaterialData&                      material,
                               const ShaderData*                        shader,
                               const Json&                              args);
    RenderView CaptureView(Scene& scene, glm::uvec2 size);
    Json Render(Scene&,
                AssetManager&,
                const Json&,
                const std::shared_ptr<RenderHardware::Device>&,
                bool              windowDevice = false,
                const SourcePath& sourcePath   = {});
} // namespace Kans::SceneQueries
