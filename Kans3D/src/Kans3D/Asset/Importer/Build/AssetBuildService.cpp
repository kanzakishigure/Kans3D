#include "kspch.h"
#include "AssetBuildService.h"
#include <fstream>
#include "Kans3D/Asset/Loader/Loader.h"
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "ImportFingerprint.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <time.h>
#include <sys/stat.h>
#endif

namespace Kans
{
    namespace fs = std::filesystem;

    namespace
    {
        PublishedDigest Inspect(const fs::path& file, std::error_code& error)
        {
            PublishedDigest stamp;
#ifdef _WIN32
            FILETIME now;
            GetSystemTimeAsFileTime(&now);
            const auto handle = CreateFileW(file.c_str(),
                                            FILE_READ_ATTRIBUTES,
                                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                            nullptr,
                                            OPEN_EXISTING,
                                            0,
                                            nullptr);
            if (handle != INVALID_HANDLE_VALUE)
            {
                BY_HANDLE_FILE_INFORMATION info {};
                FILE_BASIC_INFO            basic {};
                const bool                 valid = GetFileInformationByHandle(handle, &info) &&
                                   GetFileInformationByHandleEx(handle, FileBasicInfo, &basic, sizeof(basic));
                CloseHandle(handle);
                if (valid && basic.ChangeTime.QuadPart && (info.nFileIndexHigh || info.nFileIndexLow))
                {
                    stamp.Size        = (uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
                    stamp.WriteTicks  = basic.LastWriteTime.QuadPart;
                    stamp.ChangeTicks = basic.ChangeTime.QuadPart;
                    stamp.FileID      = std::to_string(info.dwVolumeSerialNumber) + "-" +
                                   std::to_string((uint64_t(info.nFileIndexHigh) << 32) | info.nFileIndexLow);
                    stamp.Racy = stamp.ChangeTicks >= ((int64_t(now.dwHighDateTime) << 32) | now.dwLowDateTime);
                    return stamp;
                }
            }
#elif defined(__linux__)
            timespec    now {};
            struct stat info {};
            if (clock_gettime(CLOCK_REALTIME_COARSE, &now) == 0 && stat(file.c_str(), &info) == 0 && info.st_ino &&
                (info.st_ctim.tv_sec || info.st_ctim.tv_nsec))
            {
                const auto ticks  = [](timespec time) { return int64_t(time.tv_sec) * 1000000000 + time.tv_nsec; };
                stamp.Size        = info.st_size;
                stamp.WriteTicks  = ticks(info.st_mtim);
                stamp.ChangeTicks = ticks(info.st_ctim);
                stamp.FileID      = std::to_string(info.st_dev) + "-" + std::to_string(info.st_ino);
                stamp.Racy        = stamp.ChangeTicks >= ticks(now);
                return stamp;
            }
#endif
            // Size and write time alone cannot distinguish a replacement or a restored timestamp.
            stamp.Racy = true;
            stamp.Size = fs::file_size(file, error);
            if (!error)
                stamp.WriteTicks = fs::last_write_time(file, error).time_since_epoch().count();
            return stamp;
        }

    } // namespace

    void FileDigestCache::Seed(const fs::path& file, const PublishedDigest& value)
    {
        if (!value.Persistent() || !IsContentDigest(value.Digest))
            return;
        std::lock_guard lock(m_Mutex);
        m_Entries.try_emplace(file.lexically_normal().u8string(), value);
    }

    std::variant<std::string, AssetError> FileDigestCache::Digest(const fs::path& file)
    {
        std::error_code error;
        auto            stamp = Inspect(file, error);
        if (error)
            return AssetError {AssetErrorCode::NotFound, "Cannot read " + file.u8string() + ": " + error.message()};
        const auto key = file.lexically_normal().u8string();
        {
            std::lock_guard lock(m_Mutex);
            const auto      found = m_Entries.find(key);
            if (found != m_Entries.end() && found->second.CanReuse(stamp))
                return found->second.Digest;
        }
        std::ifstream input(file, std::ios::binary);
        if (!input)
            return AssetError {AssetErrorCode::IoError, "Cannot open " + file.u8string()};
        ContentHasher     hash;
        std::vector<char> buffer(static_cast<size_t>((std::min)(stamp.Size, uintmax_t(256 * 1024))));
        for (auto remaining = stamp.Size; remaining;)
        {
            const auto part = static_cast<size_t>((std::min)(remaining, uintmax_t(buffer.size())));
            if (!input.read(buffer.data(), part))
                return AssetError {AssetErrorCode::IoError, "Cannot read " + file.u8string()};
            hash.Update(buffer.data(), part);
            remaining -= part;
        }
        if (input.peek() != std::char_traits<char>::eof() || input.bad())
            return AssetError {AssetErrorCode::IoError, file.u8string() + ": File changed while reading"};
        stamp.Digest     = hash.Finish();
        const auto after = Inspect(file, error);
        if (error || !after.SameVersion(stamp))
            return AssetError {AssetErrorCode::IoError,
                               file.u8string() + ": " + (error ? error.message() : "File changed while reading")};
        std::lock_guard lock(m_Mutex);
        m_BytesRead += stamp.Size;
        m_Entries[key] = stamp;
        return stamp.Digest;
    }

    uint64_t FileDigestCache::BytesRead()
    {
        std::lock_guard lock(m_Mutex);
        return m_BytesRead;
    }

    std::variant<std::monostate, AssetError> FileDigestCache::VerifyProduct(const fs::path&      root,
                                                                            const ProductRecord& product)
    {
        const auto& location = product.Location;
        auto        resolved = ResolveProductFile(root, location.RelativeFile);
        if (auto error = std::get_if<AssetError>(&resolved))
            return *error;
        const auto&     file = std::get<fs::path>(resolved);
        const auto      key  = file.lexically_normal().u8string();
        std::error_code error;
        auto            before = Inspect(file, error);
        if (error)
            return AssetError {AssetErrorCode::IoError, file.u8string() + ": " + error.message()};
        const bool shader = product.Metadata.Type == AssetType::Shader;
        {
            std::lock_guard lock(m_Mutex);
            auto            found = m_Entries.find(key);
            if (found != m_Entries.end() && found->second.CanReuse(before) && before.Size == location.ByteSize &&
                found->second.Digest == location.ContentDigest &&
                (!shader || m_ValidShaders.count(location.ContentDigest)))
                return std::monostate {};
        }
        // Stream products that need no decoding. Keep ReadRegisteredProduct's
        // size bound and shader contract validation on the other path.
        if (!shader && location.ByteSize && location.ByteSize <= 512ull * 1024 * 1024 &&
            before.Size == location.ByteSize)
        {
            auto digest = Digest(file);
            if (auto failure = std::get_if<AssetError>(&digest))
                return *failure;
            if (std::get<std::string>(digest) != location.ContentDigest || !Describe(file).SameVersion(before))
                return AssetError {AssetErrorCode::DamagedProduct,
                                   location.RelativeFile.ToString() + ": product is damaged or changed while reading"};
            return std::monostate {};
        }
        auto bytes = ReadRegisteredProduct(root, product);
        if (auto failure = std::get_if<AssetError>(&bytes))
            return *failure;
        const auto& data = std::get<std::vector<std::byte>>(bytes);
        if (shader)
        {
            auto loaded =
                Loader<ShaderDataAsset>().Load({product.Metadata.assetID, AssetType::Shader, data.data(), data.size()});
            if (auto failure = std::get_if<AssetError>(&loaded))
                return *failure;
        }
        const auto after = Inspect(file, error);
        if (error || !before.SameVersion(after))
            return AssetError {AssetErrorCode::IoError,
                               file.u8string() + ": " + (error ? error.message() : "Product changed while reading")};
        before.Digest = location.ContentDigest;
        std::lock_guard lock(m_Mutex);
        m_BytesRead += data.size();
        m_Entries[key] = std::move(before);
        if (shader)
            m_ValidShaders.insert(location.ContentDigest);
        return std::monostate {};
    }

    PublishedDigest FileDigestCache::Describe(const fs::path& file)
    {
        std::lock_guard lock(m_Mutex);
        return m_Entries.at(file.lexically_normal().u8string());
    }

    namespace
    {
        struct StageDirectory
        {
            fs::path Path;
            ~StageDirectory()
            {
                std::error_code ignored;
                if (!Path.empty())
                    fs::remove_all(Path, ignored);
            }
        };

        // Digests of the source and its file inputs, used both for the build key and
        // to detect edits made while the importer runs.
        std::variant<std::vector<SourceFingerprintInput>, AssetError> DigestSources(const AssetBuildInputs& inputs,
                                                                                    FileDigestCache&        digests)
        {
            std::vector<SourceFingerprintInput> result;
            auto                                primary = digests.Digest(inputs.SourceFile);
            if (auto* error = std::get_if<AssetError>(&primary))
                return std::move(*error);
            result.push_back({inputs.Source.sourceAssetID, std::get<std::string>(std::move(primary))});
            for (const auto& [file, id] : inputs.SourceInputs)
            {
                auto digest = digests.Digest(file);
                if (auto* error = std::get_if<AssetError>(&digest))
                    return std::move(*error);
                result.push_back({id, std::get<std::string>(std::move(digest))});
            }
            return result;
        }
    } // namespace

    bool CurrentModelBuild(AssetBuildInputs&                             inputs,
                           const ProductBuildRecord&                     build,
                           const std::function<fs::path(SourceAssetID)>& sourcePath,
                           const AssetBuildOptions&                      options,
                           const AssetRegistry&                          registry,
                           FileDigestCache&                              digests)
    {
        const auto directory = inputs.SourceFile.parent_path();
        if (build.Bindings && !build.Bindings->Complete)
            return false;
        for (auto id : build.SourceInputs)
        {
            const auto file = sourcePath(id);
            if (file.empty())
                return false;
            if (build.Bindings)
            {
                const auto& paths = build.Bindings->Sources;
                const auto  found = paths.find(file.lexically_relative(directory).generic_u8string());
                if (found == paths.end() || found->second != id)
                    return false;
            }
            inputs.SourceInputs.emplace(file, id);
        }
        for (auto id : build.ProductInputs)
        {
            const auto record = registry.Find(id, options.Target);
            if (!record)
                return false;
            if (record->Metadata.Type != AssetType::Texture)
                continue;
            const auto file = sourcePath(id.GetSourceID());
            if (file.empty())
                return false;
            if (build.Bindings)
            {
                const auto& paths = build.Bindings->Products;
                const auto  found = paths.find(file.lexically_relative(directory).generic_u8string());
                if (found == paths.end() || found->second != id)
                    return false;
            }
            inputs.ProductsBySource.emplace(file, id);
        }
        if (build.Bindings && (build.Bindings->Products.size() != inputs.ProductsBySource.size() ||
                               build.Bindings->Sources.size() != inputs.SourceInputs.size()))
            return false;
        if (!options.TrackInput)
            for (const auto& [id, stamp] : build.Files)
                digests.Seed(sourcePath(id), stamp);
        inputs.ProductInputs = build.ProductInputs;
        auto  prepared       = PrepareImportKey(inputs, options, registry, digests);
        auto* key            = std::get_if<ImportFingerprintInput>(&prepared);
        if (!key)
            return false;
        auto matches = [&] {
            const auto  fingerprint = ComputeImportFingerprint(*key);
            const auto* value       = std::get_if<std::string>(&fingerprint);
            return value && *value == build.Fingerprint;
        };
        if (matches())
            return true;
        // Before paths were part of the key, catalogs recorded only the input IDs.
        if (build.Bindings || key->ProductPaths.empty())
            return false;
        key->ProductPaths.clear();
        return matches();
    }

    void AssetBuildInputs::AddAtlasPicture(const SourceAssetMetadata& picture, const fs::path& path, AssetID primary)
    {
        ProductsBySource.emplace(path.lexically_normal(), primary);
        const auto id                          = primary.GetSourceID().ToString();
        Source.Import.Settings["frames." + id] = picture.SpriteRecords;
        auto units                             = picture.Import.Settings.find("sprite_pixels_per_unit");
        if (units != picture.Import.Settings.end())
            Source.Import.Settings["units." + id] = units->second;
    }

    static std::string SpriteDigest(const std::string& records)
    {
        const auto* data = reinterpret_cast<const std::byte*>(records.data());
        return ComputeContentDigest(std::vector<std::byte>(data, data + records.size()));
    }

    std::variant<ImportFingerprintInput, AssetError> PrepareImportKey(
        const AssetBuildInputs& inputs, const AssetBuildOptions& options,
        const AssetRegistry& registry, FileDigestCache& digests)
    {
        auto sources = DigestSources(inputs, digests);
        if (auto* error = std::get_if<AssetError>(&sources))
            return std::move(*error);
        const auto&            sourceDigests = std::get<std::vector<SourceFingerprintInput>>(sources);

        ImportFingerprintInput key;
        key.Source          = sourceDigests.front();
        key.Sources         = {sourceDigests.begin() + 1, sourceDigests.end()};
        key.Importer        = inputs.Importer.Name;
        key.ImporterVersion = inputs.Importer.Importer->GetVersion();
        key.Toolchain       = options.Toolchain;
        const auto environment = inputs.Importer.Importer->GetEnvironmentFingerprint();
        if (!environment.empty())
            key.Toolchain += ";engine=" + environment;
        key.Target          = options.Target;
        if (inputs.Importer.Name == "SpriteAtlasImporter")
        {
            std::string members;
            for (const auto& [name, value] : inputs.Source.Import.Settings)
                members += std::to_string(name.size()) + ":" + name + std::to_string(value.size()) + ":" + value;
            key.Settings["$atlas"] = SpriteDigest(members);
        }
        else
            key.Settings = inputs.Source.Import.Settings;
        if (!inputs.Source.SpriteRecords.empty())
            key.Settings["$sprites"] = SpriteDigest(inputs.Source.SpriteRecords);
        key.LocalIDs        = inputs.PreviousLocalIDs;
        for (AssetID id : inputs.ProductInputs)
        {
            const auto record = registry.Find(id, options.Target);
            if (!record)
                return AssetError {AssetErrorCode::NotFound, "Input Product " + id.ToString() + " is not built"};
            key.Products.push_back({id, record->Location.ContentDigest});
        }
        const auto directory = inputs.SourceFile.parent_path();
        for (const auto& [path, id] : inputs.ProductsBySource)
            if (id.IsValid())
                key.ProductPaths.emplace(path.lexically_relative(directory).generic_u8string(), id);

        return key;
    }

    std::variant<AssetBuildResult, AssetError> AssetBuildService::Build(const AssetBuildInputs&  inputs,
                                                                        const AssetBuildOptions& options,
                                                                        ProductStore&            store,
                                                                        FileDigestCache&         digests,
                                                                        const fs::path&          workRoot,
                                                                        DigestUpdates*           updates,
                                                                        SourcePublications*      pictures)
    {
#ifdef TRACY_ENABLE
        // Editor imports enter through an async worker. Preserve names already assigned
        // by the application and asset loader when they build a product directly.
        [[maybe_unused]] static thread_local const bool named = [] {
            if (TracyIsStarted && !tracy::GetThreadNameData(tracy::GetThreadHandle()))
                KANS_PROFILE_THREAD("Asset importer");
            return true;
        }();
#endif
        KANS_PROFILE_SCOPE("Asset import job");
        const auto source = inputs.Source.sourceAssetID;
        if (!source.IsValid() || !inputs.Importer.Importer || !inputs.SourceFile.is_absolute() ||
            options.Toolchain.empty() || !IsProductTarget(options.Target))
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid asset build request"};
        try
        {
            const auto registry   = store.Snapshot();
            const auto previous   = store.FindBuild(source, options.Target);
            auto       visitFiles = [&](const auto& visit) {
                visit(source, inputs.SourceFile);
                for (const auto& [file, id] : inputs.SourceInputs)
                    visit(id, file);
            };
            if (previous && !options.TrackInput)
                visitFiles([&](SourceAssetID id, const fs::path& file) {
                    const auto found = previous->Files.find(id);
                    if (found != previous->Files.end())
                        digests.Seed(file, found->second);
                });
            auto prepared = PrepareImportKey(inputs, options, *registry, digests);
            if (auto* error = std::get_if<AssetError>(&prepared))
                return *error;
            auto key = std::get<ImportFingerprintInput>(std::move(prepared));
            auto sourceDigests = key.Sources;
            sourceDigests.insert(sourceDigests.begin(), key.Source);
            AssetBuildResult result;
            result.Source    = source;
            auto fingerprint = ComputeImportFingerprint(key);
            if (auto* error = std::get_if<AssetError>(&fingerprint))
                return std::move(*error);
            result.Fingerprint  = std::get<std::string>(std::move(fingerprint));

            const auto intact   = [&] {
                for (const auto& product : previous->Products)
                {
                    const auto& location = product.Location;
                    const auto  file     = store.GetRoot() / location.RelativeFile.GetPath();
                    if (options.TrackInput)
                    {
                        if (std::holds_alternative<AssetError>(digests.VerifyProduct(store.GetRoot(), product)))
                            return false;
                        continue;
                    }
                    if (!options.VerifyProducts)
                    {
                        std::error_code error;
                        if (!location.ByteSize || fs::file_size(file, error) != location.ByteSize || error)
                            return false;
                        if (product.Metadata.Type != AssetType::Shader)
                            continue;
                        if (std::holds_alternative<AssetError>(
                                ResolveProductFile(store.GetRoot(), location.RelativeFile)))
                            return false;
                    }
                    auto bytes = options.VerifyProducts ? ReadRegisteredProduct(store.GetRoot(), product) :
                                                            ReadProductFile(file);
                    if (std::holds_alternative<AssetError>(bytes))
                        return false;
                    if (product.Metadata.Type == AssetType::Shader)
                    {
                        const auto& data = std::get<std::vector<std::byte>>(bytes);
                        if (data.size() != location.ByteSize)
                            return false;
                        auto loaded = Loader<ShaderDataAsset>().Load(
                            {product.Metadata.assetID, AssetType::Shader, data.data(), data.size()});
                        if (std::holds_alternative<AssetError>(loaded))
                            return false; // Cached contract failure is stale: use the normal import below.
                    }
                }
                return true;
            };
            if (!options.Force && previous && previous->Fingerprint == result.Fingerprint && intact())
            {
                if (updates)
                    visitFiles([&](SourceAssetID id, const fs::path& file) {
                        auto       stamp = digests.Describe(file);
                        const auto old   = previous->Files.find(id);
                        if (stamp.Persistent() && (old == previous->Files.end() || !old->second.CanReuse(stamp) ||
                                                   old->second.Digest != stamp.Digest))
                            (*updates)[source].insert_or_assign(id, std::move(stamp));
                    });
                result.Disposition = AssetBuildDisposition::UpToDate;
                result.Registry    = registry;
                result.LocalIDs    = inputs.PreviousLocalIDs;
                result.SpriteRecords = inputs.Source.SpriteRecords;
                return result;
            }

            StageDirectory stage;
            fs::create_directories(workRoot);
            auto candidate = workRoot / ("stage-" + SourceAssetID::Generate().ToString());
            if (!fs::create_directory(candidate))
                return AssetError {AssetErrorCode::IoError, "Cannot create import staging directory"};
            stage.Path = std::move(candidate);
            ImportContext context;
            context.SourceID         = source;
            context.SourceFile       = inputs.SourceFile;
            context.AssetRoot        = inputs.AssetRoot;
            context.ShaderIncludeRoots = inputs.ShaderIncludeRoots;
            context.Target           = options.Target;
            context.StagingDirectory = stage.Path;
            context.Settings         = inputs.Source.Import.Settings;
            context.PreviousLocalIDs = inputs.PreviousLocalIDs;
            context.SpriteRecords      = inputs.Source.SpriteRecords;
            context.SourceInputs     = inputs.SourceInputs;
            context.ProductsBySource = inputs.ProductsBySource;
            if (inputs.Importer.Importer->RequiresProductBytes())
                for (AssetID id : inputs.ProductInputs)
                {
                    auto bytes = ReadRegisteredProduct(store.GetRoot(), *registry->Find(id, options.Target));
                    if (auto* error = std::get_if<AssetError>(&bytes))
                        return std::move(*error);
                    context.ProductBytes.emplace(id, std::get<std::vector<std::byte>>(std::move(bytes)));
                }
            auto imported = inputs.Importer.Importer->Import(context);
            if (auto* error = std::get_if<AssetError>(&imported))
                return std::move(*error);
            auto& output = std::get<ImportResult>(imported);
            for (const auto& product : output.Products)
                if (product.Type == AssetType::Shader)
                {
                    auto bytes = ReadProductFile(stage.Path / product.StagedFile);
                    if (auto* error = std::get_if<AssetError>(&bytes))
                        return *error;
                    const auto& data   = std::get<std::vector<std::byte>>(bytes);
                    auto        loaded = Loader<ShaderDataAsset>().Load(
                        {{source, product.LocalID}, AssetType::Shader, data.data(), data.size()});
                    if (auto* error = std::get_if<AssetError>(&loaded))
                        return *error;
                }

            // Publishing Products of a half-edited source would mix versions.
            auto after = DigestSources(inputs, digests);
            if (auto* error = std::get_if<AssetError>(&after))
                return std::move(*error);
            const auto& afterDigests = std::get<std::vector<SourceFingerprintInput>>(after);
            for (size_t i = 0; i < afterDigests.size(); ++i)
                if (afterDigests[i].ContentDigest != sourceDigests[i].ContentDigest)
                    return AssetError {AssetErrorCode::InvalidData, "Source files changed during import; build again"};

            key.LocalIDs = output.LocalIDs;
            result.SpriteRecords = output.SpriteRecords;
            if (!output.SpriteRecords.empty())
                key.Settings["$sprites"] = SpriteDigest(output.SpriteRecords);
            else
                key.Settings.erase("$sprites");
            auto final   = ComputeImportFingerprint(key);
            if (auto* error = std::get_if<AssetError>(&final))
                return std::move(*error);
            result.Fingerprint = std::get<std::string>(std::move(final));

            PublishRequest request;
            visitFiles(
                [&](SourceAssetID id, const fs::path& file) { request.Files.emplace(id, digests.Describe(file)); });
            request.Source           = source;
            request.Target           = options.Target;
            request.Fingerprint      = result.Fingerprint;
            request.StagingDirectory = stage.Path;
            request.Imported         = output;
            request.ProductInputs    = inputs.ProductInputs;
            if (key.Importer == "ModelImporter")
            {
                request.Bindings           = inputs.Bindings.value_or(ModelBindings {});
                request.Bindings->Products = key.ProductPaths;
                for (const auto& [path, id] : inputs.SourceInputs)
                    request.Bindings->Sources.emplace(
                        path.lexically_relative(inputs.SourceFile.parent_path()).generic_u8string(), id);
            }
            request.Progress         = options.Progress;
            for (const auto& [file, id] : inputs.SourceInputs)
                request.SourceInputs.push_back(id);
            auto published = store.Publish(request, inputs.Importer.Name == "TextureImporter" ? pictures : nullptr);
            if (auto* error = std::get_if<AssetError>(&published))
                return std::move(*error);
            result.Registry = std::get<Ref<const AssetRegistry>>(std::move(published));
            result.LocalIDs = std::move(output.LocalIDs);
            result.Warnings = std::move(output.Warnings);
            return result;
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::IoError, std::string("Asset build failed: ") + error.what()};
        }
    }
} // namespace Kans
