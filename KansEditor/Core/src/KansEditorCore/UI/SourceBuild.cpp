#include "KansEditorCore/UI/SourceBuild.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"

namespace Kans
{
    namespace
    {
        constexpr const char* Building = "Saved; building...";
    }

    std::string BuildSavedSource(EditorAssetImportService* service, const std::filesystem::path& file)
    {
        if (!service)
            return "Saved.";
        auto started = StartSavedSource(*service, file);
        if (const auto* error = std::get_if<AssetError>(&started))
            return "Saved; build not started: " + error->Message;
        return Building;
    }

    void UpdateSavedStatus(const EditorAssetImportService* service, const std::filesystem::path& file, std::string& status)
    {
        if (!service || status != Building)
            return;
        const auto* build = service->LastBuild(file);
        if (!build)
            status = "Saved.";
        else if (!build->Status.empty())
            status = build->Status;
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

    std::variant<std::monostate, AssetError> StartSavedSource(EditorAssetImportService&    service,
                                                              const std::filesystem::path& file)
    {
        const auto source = FindSource(service, file);
        if (const auto* error = std::get_if<AssetError>(&source))
            return *error;
        AssetBuildOptions options;
        options.Target = EditorAssetTarget;
        return service.Start(std::get<SourceAssetMetadata>(source).sourceAssetID, options);
    }
} // namespace Kans
