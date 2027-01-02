#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "SceneOperations.h"
namespace Kans
{
    struct RenderView;
    class Renderer;
    class PluginHost;
    class RenderAssetCache;
}
namespace Kans::SceneQueries
{
    using Json   = nlohmann::json;
    namespace fs = std::filesystem;
    KANS_EDITOR_API Json TimelineDrafts(Scene& scene, const std::function<const AssetDocument*(SourceAssetID)>& lookup);
    KANS_EDITOR_API void ApplyTimelineDrafts(Scene& scene, const Json& drafts);
    KANS_EDITOR_API Json Inspect(Scene&, const Json&, const fs::path&);
    KANS_EDITOR_API Json Validate(Scene&,
                                  AssetManager&,
                                  const fs::path&,
                                  const fs::path&,
                                  const std::shared_ptr<RenderHardware::Device>&,
                                  const std::map<SourceAssetID, std::string>&,
                                  const PluginHost&);
    using SourcePath = std::function<std::string(SourceAssetID)>;
    KANS_EDITOR_API void CheckPictureFiles(const std::vector<Json>& requests, const fs::path& scene = {});
    KANS_EDITOR_API Json MaterialPicture(const std::shared_ptr<Renderer>&         renderer,
                                         const std::shared_ptr<RenderAssetCache>& cache,
                                         const MaterialData&                      material,
                                         const ShaderData*                        shader,
                                         const Json&                              args);
    RenderView CaptureView(Scene& scene, glm::uvec2 size);
    KANS_EDITOR_API Json Render(Scene&,
                                AssetManager&,
                                const Json&,
                                const std::shared_ptr<RenderHardware::Device>&,
                                bool              windowDevice = false,
                                const SourcePath& sourcePath   = {},
                                const PluginHost* plugins      = nullptr);
} // namespace Kans::SceneQueries
