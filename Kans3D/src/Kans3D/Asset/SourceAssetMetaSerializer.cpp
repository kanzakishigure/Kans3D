#include "Kans3D/Asset/SourceAssetMetaSerializer.h"
#include "Kans3D/Core/Utilities/StringUtils.h"
#include "Importer/Sprite/SpriteImport.h"
#include "Product/ContentDigest.h"
#include "SourceImportConfigurationYaml.h"
#include "Storage/ProductFiles.h"

#include <yaml-cpp/yaml.h>

#include <fstream>
#include <string>
#include <system_error>

#ifdef _WIN32
#include "Kans3D/Core/FileSystem/FileTrace.h"
#include <windows.h>
#endif

namespace Kans
{
    namespace
    {

        constexpr uint32_t kCurrentMetaVersion = 3;
        constexpr uint64_t kMaximumMetaBytes   = 8 * 1024 * 1024;

        AssetError MakeMetaError(AssetErrorCode code, const std::filesystem::path& path, const std::string& message)
        {
            return AssetError {code, path.u8string() + ": " + message};
        }

        struct TemporaryMetaDirectory
        {
            std::filesystem::path Directory;
            ~TemporaryMetaDirectory()
            {
                if (Directory.empty())
                    return;
                std::error_code ignored;
                std::filesystem::remove(Directory / "payload", ignored);
                std::filesystem::remove(Directory, ignored);
            }
        };

        std::variant<std::monostate, AssetError> CheckMetaFile(const std::filesystem::path& path, bool require)
        {
            std::error_code error;
            const auto      status = std::filesystem::symlink_status(path, error);
            if (status.type() == std::filesystem::file_type::not_found)
                return require ? std::variant<std::monostate, AssetError>(
                                     MakeMetaError(AssetErrorCode::NotFound, path, "Missing .kmeta")) :
                                 std::variant<std::monostate, AssetError>(std::monostate {});
            if (error)
                return MakeMetaError(AssetErrorCode::IoError, path, error.message());
            if (!std::filesystem::is_regular_file(status))
                return MakeMetaError(AssetErrorCode::InvalidData, path, ".kmeta must be a regular file without a link");
            return std::monostate {};
        }

#ifdef _WIN32
        std::variant<std::vector<std::byte>, AssetError> ReadMetaFile(const std::filesystem::path& path)
        {
            // MoveFileEx can expose the name before it closes its DELETE handle. Share
            // deletion and validate the opened file itself, even if the name changes again.
            constexpr DWORD sharing = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
            HANDLE          file;
            for (unsigned attempt = 0;; ++attempt)
            {
                file = CreateFileW(path.c_str(),
                                   GENERIC_READ,
                                   sharing,
                                   nullptr,
                                   OPEN_EXISTING,
                                   FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
                                   nullptr);
                if (file != INVALID_HANDLE_VALUE)
                    break;
                const auto code    = GetLastError();
                const bool missing = code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND;
                if (missing && !attempt)
                    return MakeMetaError(AssetErrorCode::NotFound, path, "Missing .kmeta");
                if (attempt == 4 || (!missing && code != ERROR_SHARING_VIOLATION && code != ERROR_LOCK_VIOLATION &&
                                     code != ERROR_DELETE_PENDING && code != ERROR_ACCESS_DENIED))
                    return MakeMetaError(AssetErrorCode::IoError,
                                         path,
                                         "Cannot open .kmeta: " +
                                             std::error_code(code, std::system_category()).message());
                Sleep(1u << attempt);
            }
            std::unique_ptr<void, decltype(&CloseHandle)> handle(file, CloseHandle);
            FileTrace::Opened(path);
            BY_HANDLE_FILE_INFORMATION info {};
            if (!GetFileInformationByHandle(file, &info))
                return MakeMetaError(AssetErrorCode::IoError, path, "Cannot inspect .kmeta");
            if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                return MakeMetaError(AssetErrorCode::InvalidData, path, ".kmeta must be a regular file without a link");
            if (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            {
                FILE_ATTRIBUTE_TAG_INFO tag {};
                if (!GetFileInformationByHandleEx(file, FileAttributeTagInfo, &tag, sizeof(tag)))
                    return MakeMetaError(AssetErrorCode::IoError, path, "Cannot inspect .kmeta reparse tag");
                if (IsReparseTagNameSurrogate(tag.ReparseTag))
                    return MakeMetaError(AssetErrorCode::InvalidData, path, ".kmeta must not be a link");

                // Let the provider hydrate or decompress the same file, without another path lookup.
                const auto content = ReOpenFile(file, GENERIC_READ, sharing, 0);
                if (content != INVALID_HANDLE_VALUE)
                {
                    handle.reset(content);
                    if (!GetFileInformationByHandle(content, &info))
                        return MakeMetaError(AssetErrorCode::IoError, path, "Cannot inspect .kmeta content");
                }
                else
                {
                    // A local private tag without a registered filter still has ordinary file data.
                    const auto code = GetLastError();
                    if (code != ERROR_CANT_ACCESS_FILE || IsReparseTagMicrosoft(tag.ReparseTag) ||
                        (info.dwFileAttributes & FILE_ATTRIBUTE_OFFLINE))
                        return MakeMetaError(AssetErrorCode::IoError,
                                             path,
                                             "Cannot open .kmeta content: " +
                                                 std::error_code(code, std::system_category()).message());
                }
            }
            if (info.nFileSizeHigh || info.nFileSizeLow > kMaximumMetaBytes)
                return MakeMetaError(AssetErrorCode::InvalidData, path, ".kmeta exceeds byte limit");
            std::vector<std::byte> bytes(info.nFileSizeLow + 1);
            DWORD                  count = 0;
            if (!ReadFile(handle.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) ||
                count != info.nFileSizeLow)
                return MakeMetaError(AssetErrorCode::IoError, path, "Changed or incomplete .kmeta");
            bytes.resize(count);
            return bytes;
        }
#endif
    } // namespace

    std::variant<SourceAssetMetadata, AssetError> SourceAssetMetaSerializer::Load(const std::filesystem::path& metaPath,
                                                                                  const AssetPath& sourcePath,
                                                                                  std::string*     digest)
    {
        if (digest)
            digest->clear();
        if (metaPath.empty())
            return MakeMetaError(AssetErrorCode::InvalidArgument, metaPath, "Empty .kmeta path");
        if (!sourcePath.IsValid())
            return MakeMetaError(AssetErrorCode::InvalidArgument, metaPath, "Invalid source asset path");
        try
        {
#ifdef _WIN32
            auto bytes = ReadMetaFile(metaPath);
#else
            if (const auto checked = CheckMetaFile(metaPath, true); std::holds_alternative<AssetError>(checked))
                return std::get<AssetError>(checked);
            auto bytes = ReadProductFile(metaPath, kMaximumMetaBytes);
#endif
            if (const auto* error = std::get_if<AssetError>(&bytes))
                return *error;
            const auto& data = std::get<std::vector<std::byte>>(bytes);
            if (digest)
                *digest = ComputeContentDigest(data);
            if (data.empty())
                return MakeMetaError(AssetErrorCode::InvalidData, metaPath, "Empty .kmeta");
            const auto documents = YAML::LoadAll(std::string(reinterpret_cast<const char*>(data.data()), data.size()));
            if (documents.size() != 1)
                return MakeMetaError(AssetErrorCode::InvalidData, metaPath, ".kmeta requires one YAML document");
            const YAML::Node root = documents.front();
            if (!root.IsMap())
                return MakeMetaError(AssetErrorCode::InvalidData, metaPath, ".kmeta root must be a map");

            const YAML::Node versionNode = root["version"];
            const YAML::Node idNode      = root["source_id"];
            if (!versionNode.IsScalar() || !idNode.IsScalar())
                return MakeMetaError(
                    AssetErrorCode::InvalidData, metaPath, ".kmeta requires scalar version and source_id");

            const uint32_t version = versionNode.as<uint32_t>();
            if (version < 1 || version > kCurrentMetaVersion)
                return MakeMetaError(AssetErrorCode::UnsupportedVersion,
                                     metaPath,
                                     "Unsupported .kmeta version: " + std::to_string(version));
            auto fields = version == 1 ? SourceMetadataDetail::CheckFields(root, {"version", "source_id"}) :
                          version == 2 ? SourceMetadataDetail::CheckFields(root, {"version", "source_id", "import"}) :
                                         SourceMetadataDetail::CheckFields(
                                             root, {"version", "source_id", "import", "local_ids", "sprites"});
            if (const auto* error = std::get_if<AssetError>(&fields))
                return MakeMetaError(error->Code, metaPath, error->Message);

            if (idNode.Scalar().size() != 16)
                return MakeMetaError(AssetErrorCode::InvalidData, metaPath, "Invalid .kmeta source_id length");
            const std::string   idText = idNode.as<std::string>();
            const SourceAssetID id     = SourceAssetID::FromString(idText);
            if (!id.IsValid())
                return MakeMetaError(AssetErrorCode::InvalidData, metaPath, "Invalid .kmeta source_id");

            SourceAssetMetadata metadata;
            metadata.sourceAssetID = id;
            metadata.Path          = sourcePath;
            metadata.MetaVersion   = version;
            if (root["sprites"])
            {
                metadata.SpriteRecords = root["sprites"].as<std::string>();
                auto parsed            = ReadSpriteRecords(metadata.SpriteRecords);
                if (auto* error = std::get_if<AssetError>(&parsed))
                    return MakeMetaError(error->Code, metaPath, error->Message);
            }
            if (version >= 2)
            {
                auto configuration = SourceMetadataDetail::DecodeImport(root["import"]);
                if (const auto* error = std::get_if<AssetError>(&configuration))
                    return MakeMetaError(error->Code, metaPath, error->Message);
                metadata.Import = std::get<SourceImportConfiguration>(std::move(configuration));
            }
            if (version >= 3 && root["local_ids"])
            {
                const YAML::Node ids = root["local_ids"];
                if (!ids.IsMap())
                    return MakeMetaError(AssetErrorCode::InvalidData, metaPath, ".kmeta local_ids must be a map");
                for (const auto& entry : ids)
                {
                    uint64_t   local = 0;
                    const auto key   = entry.first.as<std::string>();
                    if (key.empty() || !entry.second.IsScalar() || !Utils::HexToUint64(entry.second.Scalar(), local) ||
                        !local || !metadata.LocalIDs.emplace(key, local).second)
                        return MakeMetaError(AssetErrorCode::InvalidData, metaPath, "Invalid .kmeta local_ids entry");
                }
            }
            return metadata;
        }
        catch (const YAML::BadFile& exception)
        {
            std::error_code statusError;
            const bool      exists = std::filesystem::exists(metaPath, statusError);
            const auto      code   = !statusError && !exists ? AssetErrorCode::NotFound : AssetErrorCode::IoError;
            return MakeMetaError(code, metaPath, "Cannot open .kmeta: " + std::string(exception.what()));
        }
        catch (const YAML::Exception& exception)
        {
            return MakeMetaError(
                AssetErrorCode::InvalidData, metaPath, "Cannot parse .kmeta: " + std::string(exception.what()));
        }
        catch (const std::exception& exception)
        {
            return MakeMetaError(
                AssetErrorCode::IoError, metaPath, "Cannot load .kmeta: " + std::string(exception.what()));
        }
    }

    std::variant<std::string, AssetError> SourceAssetMetaSerializer::Encode(const std::filesystem::path& metaPath,
                                                                            const SourceAssetMetadata&   metadata)
    {
        if (metaPath.empty())
            return MakeMetaError(AssetErrorCode::InvalidArgument, metaPath, "Empty .kmeta path");
        if (!metadata.IsValid())
            return MakeMetaError(AssetErrorCode::InvalidArgument, metaPath, "Invalid source asset metadata");
        if (metadata.MetaVersion < 1 || metadata.MetaVersion > kCurrentMetaVersion)
            return MakeMetaError(AssetErrorCode::UnsupportedVersion,
                                 metaPath,
                                 "Unsupported .kmeta version: " + std::to_string(metadata.MetaVersion));
        try
        {
            YAML::Emitter emitter;
            emitter << YAML::BeginMap;
            emitter << YAML::Key << "version" << YAML::Value << kCurrentMetaVersion;
            emitter << YAML::Key << "source_id" << YAML::Value << metadata.sourceAssetID.ToString();
            emitter << YAML::Key << "import" << YAML::Value;
            SourceMetadataDetail::EncodeImport(emitter, metadata.Import);
            if (!metadata.SpriteRecords.empty())
                emitter << YAML::Key << "sprites" << YAML::Value << metadata.SpriteRecords;
            if (!metadata.LocalIDs.empty())
            {
                emitter << YAML::Key << "local_ids" << YAML::Value << YAML::BeginMap;
                for (const auto& [key, local] : metadata.LocalIDs)
                    emitter << YAML::Key << key << YAML::Value << Utils::Uint64ToHex(local);
                emitter << YAML::EndMap;
            }
            emitter << YAML::EndMap;
            if (!emitter.good())
                return MakeMetaError(AssetErrorCode::InvalidData,
                                     metaPath,
                                     ".kmeta YAML emission failed: " + std::string(emitter.GetLastError()));

            const std::string text = std::string(emitter.c_str()) + '\n';
            if (text.size() > kMaximumMetaBytes)
                return MakeMetaError(AssetErrorCode::InvalidData, metaPath, "Encoded .kmeta exceeds byte limit");
            return text;
        }
        catch (const std::exception& error)
        {
            return MakeMetaError(
                AssetErrorCode::InvalidData, metaPath, "Cannot encode .kmeta: " + std::string(error.what()));
        }
    }

    std::variant<std::monostate, AssetError> SourceAssetMetaSerializer::Save(const std::filesystem::path& metaPath,
                                                                             const SourceAssetMetadata&   metadata)
    {
        auto encoded = Encode(metaPath, metadata);
        if (auto* error = std::get_if<AssetError>(&encoded))
            return *error;
        const auto& text = std::get<std::string>(encoded);
        if (const auto checked = CheckMetaFile(metaPath, false); std::holds_alternative<AssetError>(checked))
            return std::get<AssetError>(checked);
        TemporaryMetaDirectory temporary;
        try
        {
            // Own an exclusively created directory beside the destination.
            for (int attempt = 0; attempt < 8; ++attempt)
            {
                auto candidate = metaPath.parent_path() / (".kmeta.tmp-" + SourceAssetID::Generate().ToString());
                if (std::filesystem::create_directory(candidate))
                {
                    temporary.Directory = std::move(candidate);
                    break;
                }
            }
            if (temporary.Directory.empty())
                return MakeMetaError(AssetErrorCode::IoError, metaPath, "Cannot allocate temporary .kmeta filename");

            std::vector<std::byte> bytes;
            bytes.reserve(text.size());
            for (unsigned char value : text)
                bytes.push_back(static_cast<std::byte>(value));
            const auto payload = temporary.Directory / "payload";
            auto       written = WriteProductFile(payload, bytes);
            if (const auto* error = std::get_if<AssetError>(&written))
                return *error;
            // Recheck the destination immediately before the atomic replacement.
            auto checked = CheckMetaFile(metaPath, false);
            if (const auto* error = std::get_if<AssetError>(&checked))
                return MakeMetaError(error->Code, metaPath, error->Message);
            auto replaced = ReplaceProductCatalog(payload, metaPath);
            if (const auto* error = std::get_if<AssetError>(&replaced))
                return *error;
            return std::monostate {};
        }
        catch (const std::exception& exception)
        {
            return MakeMetaError(
                AssetErrorCode::IoError, metaPath, "Cannot save .kmeta: " + std::string(exception.what()));
        }
    }

} // namespace Kans
