#pragma once
#include "Kans3D/Core/Base/Api.h"

#include "AssetError.h"
#include "SourceAssetDatabase.h"

#include <atomic>
#include <filesystem>
#include <variant>
#include <vector>

namespace Kans
{

    struct AssetScanResult
    {
        SourceAssetDatabase Database;
        // Recoverable per-file errors. Messages must identify the affected path.
        std::vector<AssetError> Errors;
        // One path per error, in the same order. These files are absent from Database.
        std::vector<AssetPath> Skipped;
        // Kept separately so the project can retain each identity and issue one warning.
        std::vector<std::pair<AssetPath, AssetError>> CreationFailures;
    };

    struct AssetScanProgress
    {
        std::atomic<size_t> Completed {0}, Total {0};
    };

    class AssetScanner
    {
    public:
        // Same logical visibility rules as Scan; no filesystem access.
        static KANS_API std::variant<std::monostate, AssetError>
        SavePictureDefaults(const std::filesystem::path& folder, const SourceImportConfiguration& configuration);
        static bool IsDiscoverablePath(const AssetPath& path);
        // Synchronous full scan. Concurrent creators load the winning sidecar.
        // Each result owns a fresh database. Errors contains per-file failures;
        // an outer AssetError means directory traversal could not finish.
        // Skips dotfiles, symlinks, .kmeta sidecars and .kmeta.tmp-* files, and
        // directories named Cache, Intermediate or Products (case-insensitive).
        // Created sidecars persist even if a later part of the scan fails.
        [[nodiscard]] static KANS_API std::variant<AssetScanResult, AssetError>
                                      Scan(const std::filesystem::path&              assetRoot,
                                           bool                                      readOnly = false,
                                           const std::vector<std::filesystem::path>& excluded = {},
                                           AssetScanProgress*                        progress = nullptr);

    private:
        static std::variant<AssetScanResult, AssetError> ScanNode(const std::filesystem::path&              assetRoot,
                                                                  bool                                      readOnly,
                                                                  const std::vector<std::filesystem::path>& excluded,
                                                                  AssetScanProgress*                        progress);
    };

} // namespace Kans
