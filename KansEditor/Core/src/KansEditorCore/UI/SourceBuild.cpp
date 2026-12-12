#include "KansEditorCore/UI/SourceBuild.h"
#include "KansEditorCore/EditorAssetImportService.h"

namespace Kans
{
    std::string
    BuildSavedSource(EditorAssetImportService* service, const std::filesystem::path& file, bool rebuildDependents)
    {
        if (!service)
            return "Saved.";
        auto started = StartSavedSource(*service, file, rebuildDependents);
        if (const auto* error = std::get_if<AssetError>(&started))
            return "Saved; build not started: " + error->Message;
        return "Saved; building...";
    }

    std::variant<std::monostate, AssetError>
    StartSavedSource(EditorAssetImportService& service, const std::filesystem::path& file, bool rebuildDependents)
    {
        const auto canonical = [](const std::filesystem::path& path) {
            std::error_code error;
            auto            result = std::filesystem::weakly_canonical(path, error);
            return error ? path : result;
        };
        const auto target = canonical(file);
        // A new file is not a source until the sources are scanned again.
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            if (attempt)
            {
                auto refreshed = service.RefreshSources();
                if (auto error = std::get_if<AssetError>(&refreshed))
                    return *error;
            }
            auto sources = service.GetSources();
            if (auto error = std::get_if<AssetError>(&sources))
                return *error;
            for (const auto& source : std::get<std::vector<SourceAssetMetadata>>(sources))
                if (source.Exists && canonical(service.ResolveSourcePath(source.Path)) == target)
                {
                    AssetBuildOptions options;
                    options.Target = EditorAssetTarget;
                    options.RebuildDependents = rebuildDependents;
                    return service.Start(source.sourceAssetID, options);
                }
        }
        return AssetError {AssetErrorCode::NotFound, "The file is not a project asset."};
    }
} // namespace Kans
