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

    std::filesystem::path CanonicalFile(const std::filesystem::path& file)
    {
        std::error_code error;
        auto            result = std::filesystem::weakly_canonical(file, error);
        return error ? file : result;
    }

    std::variant<SourceAssetMetadata, AssetError> FindSource(EditorAssetImportService&    service,
                                                             const std::filesystem::path& file)
    {
        const auto target = CanonicalFile(file);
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
                if (source.Exists && CanonicalFile(service.ResolveSourcePath(source.Path)) == target)
                    return source;
        }
        return AssetError {AssetErrorCode::NotFound, file.filename().u8string() + " is not a project asset."};
    }

    std::variant<std::monostate, AssetError>
    StartSavedSource(EditorAssetImportService& service, const std::filesystem::path& file, bool rebuildDependents)
    {
        const auto source = FindSource(service, file);
        if (const auto* error = std::get_if<AssetError>(&source))
            return *error;
        AssetBuildOptions options;
        options.Target            = EditorAssetTarget;
        options.RebuildDependents = rebuildDependents;
        return service.Start(std::get<SourceAssetMetadata>(source).sourceAssetID, options);
    }
} // namespace Kans
