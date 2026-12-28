#include "AssetScanner.h"
#include "Kans3D/Core/WorkCancellation.h"
#include "Importer/ImporterRegistry.h"
#include "Importer/TextureImportSettings.h"
#include "SourceAssetMetaSerializer.h"
#include "Importer/ImportWorkers.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <system_error>
#include <unordered_map>

namespace Kans
{
    namespace
    {
        namespace fs = std::filesystem;

        AssetError Error(AssetErrorCode code, const fs::path& path, const std::string& message)
        {
            return {code, path.generic_u8string() + ": " + message};
        }

        bool Ignore(const fs::path& path, bool directory)
        {
            std::string name = path.filename().u8string();
            if (!name.empty() && name.front() == '.')
                return true;
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            if (directory && (name == "cache" || name == "intermediate" || name == "products"))
                return true;
            return (name.size() >= 6 && name.compare(name.size() - 6, 6, ".kmeta") == 0) ||
                   name.find(".kmeta.tmp-") != std::string::npos;
        }

        std::variant<SourceAssetMetadata, AssetError>
        ReadSource(const fs::directory_entry& entry, const fs::path& root, bool readOnly)
        {
            const auto&     file = entry.path();
            const AssetPath logicalPath(file.lexically_relative(root));
            if (!logicalPath.IsValid())
                return Error(AssetErrorCode::InvalidArgument, file, "Invalid source path");

            // Reuse enumeration data when available. Digest validation takes a fresh stamp.
            std::error_code ec;
            const auto      size = entry.file_size(ec);
            if (ec)
                return Error(AssetErrorCode::IoError, file, ec.message());
            const auto modified = entry.last_write_time(ec);
            if (ec)
                return Error(AssetErrorCode::IoError, file, ec.message());

            fs::path metaPath = file;
            metaPath += ".kmeta";
            // Load checks symlink_status before reading, including dangling links.
            auto                loaded = SourceAssetMetaSerializer::Load(metaPath, logicalPath);
            SourceAssetMetadata metadata;
            if (const auto* error = std::get_if<AssetError>(&loaded))
            {
                if (error->Code != AssetErrorCode::NotFound)
                    return *error;
                if (readOnly)
                    return Error(
                        AssetErrorCode::NotFound, metaPath, "Plugin content requires a shipped .kmeta identity");
                metadata.Path          = logicalPath;
                metadata.sourceAssetID = SourceAssetID::Generate();
                static const auto registry = CreateDefaultImporterRegistry();
                if (const auto* error = std::get_if<AssetError>(&registry))
                    return *error;
                auto importer = std::get<ImporterRegistry>(registry).Resolve(file);
                if (const auto* model = std::get_if<RegisteredImporter>(&importer);
                    model && model->Name == "ModelImporter")
                    metadata.Import.Settings["animation.compression"] = "optimal";
                if (const auto* picture = std::get_if<RegisteredImporter>(&importer);
                    picture && picture->Name == "TextureImporter")
                {
                    for (auto folder = file.parent_path();; folder = folder.parent_path())
                    {
                        const auto defaults  = folder / ".pictures.kmeta";
                        auto       inherited = SourceAssetMetaSerializer::Load(defaults, logicalPath);
                        if (auto* data = std::get_if<SourceAssetMetadata>(&inherited))
                        {
                            metadata.Import = data->Import;
                            break;
                        }
                        const auto& failure = std::get<AssetError>(inherited);
                        if (failure.Code != AssetErrorCode::NotFound)
                            return failure;
                        if (folder == root || folder == folder.parent_path())
                            break;
                    }
                }
                auto saved             = SourceAssetMetaSerializer::Save(metaPath, metadata);
                if (const auto* saveError = std::get_if<AssetError>(&saved))
                    return *saveError;
            }
            else
            {
                metadata = std::get<SourceAssetMetadata>(loaded);
            }
            metadata.Exists         = true;
            metadata.Missing        = false;
            metadata.FileSize       = size;
            metadata.last_edit_time = modified;
            return metadata;
        }
    } // namespace

    std::variant<std::monostate, AssetError>
    AssetScanner::SavePictureDefaults(const fs::path& folder, const SourceImportConfiguration& configuration)
    {
        auto parsed = ParseTextureImportSettings(configuration.Settings);
        if (auto* error = std::get_if<AssetError>(&parsed))
            return *error;
        SourceAssetMetadata defaults;
        defaults.Path          = AssetPath("pictures");
        defaults.sourceAssetID = SourceAssetID::Generate();
        defaults.Import        = configuration;
        return SourceAssetMetaSerializer::Save(folder / ".pictures.kmeta", defaults);
    }

    bool AssetScanner::IsDiscoverablePath(const AssetPath& path)
    {
        if (!path.IsValid() || path.GetPath().filename().empty() || path.ToString().find('\0') != std::string::npos)
            return false;
        const auto end = path.GetPath().end();
        for (auto it = path.GetPath().begin(); it != end; ++it)
        {
            auto next = it;
            ++next;
            if (Ignore(*it, next != end))
                return false;
        }
        return true;
    }

    std::variant<AssetScanResult, AssetError>
    AssetScanner::Scan(const fs::path& assetRoot, bool readOnly, const std::vector<fs::path>& excluded)
    {
        if (assetRoot.empty())
            return Error(AssetErrorCode::InvalidArgument, assetRoot, "Empty asset root");
        std::error_code ec;
        auto            root = fs::canonical(assetRoot, ec);
        if (ec)
            return Error(ec == std::errc::no_such_file_or_directory ? AssetErrorCode::NotFound :
                                                                      AssetErrorCode::IoError,
                         assetRoot,
                         ec.message());
#ifdef _WIN32
        // canonical can strip the extended path prefix needed by long children.
        if (assetRoot.native().rfind(L"\\\\?\\", 0) == 0 && root.native().rfind(L"\\\\?\\", 0) != 0)
            root = root.native().rfind(L"\\\\", 0) == 0 ? L"\\\\?\\UNC\\" + root.native().substr(2) :
                                                          L"\\\\?\\" + root.native();
#endif
        const bool directory = fs::is_directory(root, ec);
        if (ec)
            return Error(AssetErrorCode::IoError, root, ec.message());
        if (!directory)
            return Error(AssetErrorCode::InvalidArgument, root, "Asset root must be a directory");
        return ScanNode(root, readOnly, excluded);
    }

    std::variant<AssetScanResult, AssetError>
    AssetScanner::ScanNode(const fs::path& assetRoot, bool readOnly, const std::vector<fs::path>& excluded)
    {
        AssetScanResult                  result;
        std::vector<fs::directory_entry> files;
        std::error_code                  ec;
        fs::recursive_directory_iterator it(assetRoot, fs::directory_options::none, ec);
        if (ec)
            return Error(AssetErrorCode::IoError, assetRoot, ec.message());
        const fs::recursive_directory_iterator end;
        // Enumerate before creating sidecars, and fail rather than silently skipping
        // inaccessible subtrees: an incomplete traversal is not a complete snapshot.
        while (it != end)
        {
            WorkCancellation::Check();
            const fs::path path   = it->path();
            const auto     status = it->symlink_status(ec);
            if (ec)
                return Error(AssetErrorCode::IoError, path, ec.message());
            if (fs::is_symlink(status) || Ignore(path, fs::is_directory(status)))
            {
                it.disable_recursion_pending();
            }
            else if (fs::is_regular_file(status))
            {
                files.push_back(*it);
            }
            it.increment(ec);
            if (ec)
                return Error(AssetErrorCode::IoError, path, ec.message());
        }
        std::sort(files.begin(), files.end());

        files.erase(std::remove_if(files.begin(),
                                   files.end(),
                                   [&](const auto& file) {
                                       return std::find(excluded.begin(), excluded.end(), file.path()) !=
                                              excluded.end();
                                   }),
                    files.end());
        // Sidecars are independent. Register in path order so a duplicate identity
        // still reports every conflicting source in the same order on each scan.
        std::vector<std::variant<SourceAssetMetadata, AssetError>> records(files.size());
        const auto*                                                cancel = WorkCancellation::Flag();
        auto                                                       read   = [&](size_t i) {
            if (cancel && cancel->load())
                return;
            try
            {
                records[i] = ReadSource(files[i], assetRoot, readOnly);
            }
            catch (const std::exception& e)
            {
                records[i] = Error(AssetErrorCode::IoError, files[i].path(), e.what());
            }
        };
        RunImportJobs(files.size(), &read, [](void* data, size_t i) { (*static_cast<decltype(read)*>(data))(i); });
        WorkCancellation::Check();
        std::unordered_map<SourceAssetID, size_t> occurrences;
        for (size_t i = 0; i < records.size(); ++i)
            if (const auto* error = std::get_if<AssetError>(&records[i]))
            {
                result.Errors.push_back(*error);
                result.Skipped.emplace_back(files[i].path().lexically_relative(assetRoot));
            }
            else
                ++occurrences[std::get<SourceAssetMetadata>(records[i]).sourceAssetID];
        for (const auto& record : records)
        {
            WorkCancellation::Check();
            if (std::holds_alternative<AssetError>(record))
                continue;
            const auto& metadata = std::get<SourceAssetMetadata>(record);
            const auto path = assetRoot / metadata.Path.GetPath();
            if (occurrences.at(metadata.sourceAssetID) > 1)
            {
                result.Errors.push_back(Error(
                    AssetErrorCode::DuplicateID, path, "Conflicting source ID " + metadata.sourceAssetID.ToString()));
                result.Skipped.push_back(metadata.Path);
                continue;
            }
            auto registered = result.Database.RegisterSource(metadata);
            if (const auto* error = std::get_if<AssetError>(&registered))
            {
                result.Errors.push_back(Error(error->Code, path, error->Message));
                result.Skipped.push_back(metadata.Path);
            }
        }
        return result;
    }
} // namespace Kans
