#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <mutex>
#include <optional>
#include <set>
#include <unordered_map>
#include "Kans3D/Asset/SourceAssetMetaData.h"
#include "Kans3D/Asset/Storage/ProductStore.h"
#include "Kans3D/Core/Debug/Profiler.h"
#include "ImportFingerprint.h"
#include "Kans3D/Asset/Importer/ImporterRegistry.h"

namespace Kans
{
    struct AssetSourceProgress
    {
        SourceAssetID             Source;
        std::string               Path; // Relative to the project asset directory.
        uint64_t                  Completed = 0, Total = 0;
        bool                      Finished = false;
        std::optional<AssetError> Error;
    };

    struct AssetBuildOptions
    {
        // Identifies the tool version producing Products; part of the build key.
        std::string Toolchain = "Kans3D";
        std::string Target    = "default";
        // Import even if the build key matches the published build.
        bool                                  Force = false;
        std::function<bool(PublicationPhase)> Progress;
        // Project coordinator: also build published dependents of the root,
        // transitively, for Target. Unrelated sources are never selected.
        bool RebuildDependents = false;
        // Checked between sources/dependencies, including fingerprint cache hits.
        std::function<bool()> CancelRequested;
        // Project coordinator; called on the build thread. Totals grow when new
        // dependencies are discovered; each source is counted once, including failures.
        std::function<void(const AssetSourceProgress&)> SourceProgress;
        // Explicit imports verify only their selected roots, even when reached as dependencies.
        bool VerifyProducts = false;
        // Export observes files before discovery and verifies the entire reached graph.
        std::function<void(const std::filesystem::path&)> TrackInput;
    };

    enum class AssetBuildDisposition
    {
        Published,
        UpToDate
    };

    struct AssetBuildResult
    {
        SourceAssetID            Source;
        AssetBuildDisposition    Disposition = AssetBuildDisposition::Published;
        std::string              Fingerprint;
        Ref<const AssetRegistry> Registry;
        // Complete object key -> LocalID mapping after the build.
        LocalIDMap LocalIDs;
        std::string SpriteRecords;
        // Problems that did not stop the build.
        std::vector<std::string> Warnings;
    };

    // Only a stable change time and file identity can carry a digest across sessions.
    class FileDigestCache
    {
    public:
        [[nodiscard]] KANS_API std::variant<std::string, AssetError> Digest(const std::filesystem::path& file);

        [[nodiscard]] std::variant<std::monostate, AssetError> VerifyProduct(const std::filesystem::path& root,
                                                                             const ProductRecord&         product);
        uint64_t                                               BytesRead();

        KANS_API PublishedDigest Describe(const std::filesystem::path& file);
        KANS_API void            Seed(const std::filesystem::path& file, const PublishedDigest& value);

    private:
        KANS_PROFILE_LOCKABLE(std::mutex, m_Mutex, "Asset file digest cache");
        std::unordered_map<std::string, PublishedDigest> m_Entries;
        std::set<std::string>                            m_ValidShaders;
        uint64_t                                         m_BytesRead = 0;
    };

    // One source build with all inputs already resolved by the coordinator.
    struct AssetBuildInputs
    {
        SourceAssetMetadata   Source;
        std::filesystem::path SourceFile; // Absolute.
        std::map<std::string, std::filesystem::path> ShaderIncludeRoots;
        std::filesystem::path AssetRoot;  // Absolute.
        RegisteredImporter    Importer;
        LocalIDMap            PreviousLocalIDs;
        // Other source files the import reads.
        std::map<std::filesystem::path, SourceAssetID> SourceInputs;
        // Path-referenced sources -> their published primary Product.
        std::map<std::filesystem::path, AssetID> ProductsBySource;
        KANS_API void
        AddAtlasPicture(const SourceAssetMetadata& picture, const std::filesystem::path& path, AssetID primary);
        // Every Product of another source the import uses (published for the target).
        std::vector<AssetID> ProductInputs;
        // Preserve discovery hints so an incremental build can still configure texture sources.
        std::optional<ModelBindings> Bindings;
    };

    // Validate against the scanned sidecars. Never open a path supplied by the catalog.
    KANS_API bool CurrentModelBuild(AssetBuildInputs&                                          inputs,
                                    const ProductBuildRecord&                                  build,
                                    const std::function<std::filesystem::path(SourceAssetID)>& sourcePath,
                                    const AssetBuildOptions&                                   options,
                                    const AssetRegistry&                                       registry,
                                    FileDigestCache&                                           digests);

    KANS_API std::variant<ImportFingerprintInput, AssetError> PrepareImportKey(const AssetBuildInputs&  inputs,
                                                                               const AssetBuildOptions& options,
                                                                               const AssetRegistry&     registry,
                                                                               FileDigestCache&         digests);

    class AssetBuildService
    {
    public:
        // Imports the source unless its build key matches the published build, then
        // publishes the complete Product set. Inputs that change while importing
        // fail the build instead of publishing mixed versions.
        [[nodiscard]] static std::variant<AssetBuildResult, AssetError> Build(const AssetBuildInputs&      inputs,
                                                                              const AssetBuildOptions&     options,
                                                                              ProductStore&                store,
                                                                              FileDigestCache&             digests,
                                                                              const std::filesystem::path& workRoot,
                                                                              DigestUpdates*      updates  = nullptr,
                                                                              SourcePublications* pictures = nullptr);
    };
} // namespace Kans
