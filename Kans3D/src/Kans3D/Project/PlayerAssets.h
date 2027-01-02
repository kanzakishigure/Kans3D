#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Project.h"

namespace Kans::Player
{
    inline constexpr auto ImportHint = "\nPlease open the project in the editor once.";

    template<class T>
    T Require(std::variant<T, AssetError> result, const std::filesystem::path& path, const char* hint = "")
    {
        if (const auto* error = std::get_if<AssetError>(&result))
            throw std::runtime_error(path.u8string() + ": " + error->Message + hint);
        return std::get<T>(std::move(result));
    }

    struct ModuleSource
    {
        std::string Path, Digest;
    };
    using ModuleIndex = std::map<SourceAssetID, ModuleSource>;
    KANS_API ModuleIndex ReadModuleIndex();

    KANS_API Scope<AssetManager> OpenAssets(const ProjectConfig&     config,
                                            const std::set<AssetID>& roots,
                                            const PluginHost*        plugins    = nullptr,
                                            const PluginResolution*  resolution = nullptr,
                                            const ModuleIndex*       modules    = nullptr);
} // namespace Kans::Player
