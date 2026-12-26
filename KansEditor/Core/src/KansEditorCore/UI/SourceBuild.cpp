#include "KansEditorCore/UI/SourceBuild.h"
#include <algorithm>
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "KansEditorCore/EditorAssetImportService.h"

namespace Kans
{
    namespace
    {
        constexpr const char* Building = "Saved; building...";
    }

    std::string
    BuildSavedSource(EditorAssetImportService* service, const std::filesystem::path& file, bool rebuildDependents)
    {
        if (!service)
            return "Saved.";
        auto started = StartSavedSource(*service, file, rebuildDependents);
        if (const auto* error = std::get_if<AssetError>(&started))
            return "Saved; build not started: " + error->Message;
        return Building;
    }

    void UpdateSavedStatus(const EditorAssetImportService* service, const std::filesystem::path& file, std::string& status)
    {
        if (!service || status != Building)
            return;
        const auto  result   = service->GetSnapshot();
        const auto* snapshot = std::get_if<EditorAssetImportSnapshot>(&result);
        // A build of another file means that this one is over; editors that were hidden do not see its end.
        const auto path    = service->LogicalSourcePath(file).ToString();
        const auto sources = service->GetKnownSources();
        const bool own     = snapshot && std::any_of(sources.begin(), sources.end(), [&](const auto& source) {
            return source.sourceAssetID == snapshot->Source && source.Path.ToString() == path;
        });
        if (own && snapshot->State == EditorAssetImportState::Building)
            return;
        if (own && snapshot->State == EditorAssetImportState::Cancelled)
            status = "Saved; build cancelled.";
        else if (own && snapshot->State == EditorAssetImportState::Failed)
            status = "Saved; build failed: " + (snapshot->Error ? snapshot->Error->Message : std::string("unknown error"));
        else
            status = "Saved.";
    }

    std::filesystem::path CanonicalFile(const std::filesystem::path& file)
    {
        std::error_code error;
        auto            result = std::filesystem::weakly_canonical(file, error);
        return error ? file : result;
    }

    bool SameEditorSource(const std::filesystem::path& current, const std::filesystem::path& requested)
    {
        return !current.empty() && (current == requested || CanonicalFile(current) == CanonicalFile(requested));
    }

    std::optional<AssetError> WriteEditorSource(const std::filesystem::path& file, const std::string& text, bool replace)
    {
        if (file.empty())
            return AssetError {AssetErrorCode::InvalidArgument, "Choose a file before saving."};
        const auto*                  first = reinterpret_cast<const std::byte*>(text.data());
        const std::vector<std::byte> bytes(first, first + text.size());
        auto                         target = file;
        if (replace)
            target = file.parent_path() / ("." + SourceAssetID::Generate().ToString() + ".tmp");
        // WriteProductFile creates exclusively, checks flush and close, and removes an incomplete write.
        auto written = WriteProductFile(target, bytes);
        if (const auto* error = std::get_if<AssetError>(&written))
            return AssetError {error->Code, "Cannot write " + file.filename().u8string() + ". " + error->Message};
        if (replace)
        {
            auto stored = ReplaceProductCatalog(target, file);
            if (const auto* error = std::get_if<AssetError>(&stored))
            {
                AssetError failure {error->Code, "Cannot replace " + file.filename().u8string() + ". " + error->Message};
                std::error_code cleanup;
                std::filesystem::remove(target, cleanup);
                if (cleanup)
                    failure.Message += " Cannot remove " + target.u8string() + ". " + cleanup.message();
                return failure;
            }
        }
        return std::nullopt;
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
