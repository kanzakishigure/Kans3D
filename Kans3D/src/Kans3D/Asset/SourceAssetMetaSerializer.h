#pragma once
#include "Kans3D/Core/Base/Api.h"

#include "Kans3D/Asset/AssetError.h"
#include "Kans3D/Asset/SourceAssetMetaData.h"

#include <filesystem>
#include <variant>

namespace Kans
{

    class SourceAssetMetaSerializer
    {
    public:
        // The source path is project-relative and cannot be inferred from a .kmeta
        // file alone. Filesystem observations remain the metadata defaults.
        static KANS_API std::variant<SourceAssetMetadata, AssetError>
        Load(const std::filesystem::path& metaPath, const AssetPath& sourcePath, std::string* digest = nullptr);
        // Encode without writing so a new source and its sidecar can be installed together.
        static KANS_API std::variant<std::string, AssetError> Encode(const std::filesystem::path& metaPath,
                                                                     const SourceAssetMetadata&   metadata);
        static KANS_API std::variant<std::monostate, AssetError> Save(const std::filesystem::path& metaPath,
                                                                      const SourceAssetMetadata&   metadata);
    };

} // namespace Kans
