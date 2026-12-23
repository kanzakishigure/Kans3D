#pragma once
#include "SceneOperations.h"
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
    Json Render(Scene&, AssetManager&, const Json&, const std::shared_ptr<RenderHardware::Device>&, bool windowDevice = false);
} // namespace Kans::SceneQueries
