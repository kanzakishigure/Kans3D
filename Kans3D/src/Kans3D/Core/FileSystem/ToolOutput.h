#pragma once
#include <optional>
#include "Kans3D/Asset/Storage/ProductFiles.h"

namespace Kans
{
    // Publish only complete files. An existing temporary file belongs to someone else.
    [[nodiscard]] inline std::optional<AssetError> SaveToolOutput(const std::filesystem::path&  destination,
                                                                  const std::vector<std::byte>& bytes)
    {
        const auto temporary = destination.parent_path() / (".tmp-" + SourceAssetID::Generate().ToString());
        auto       written   = WriteProductFile(temporary, bytes);
        if (const auto* error = std::get_if<AssetError>(&written))
            return AssetError {error->Code, "Cannot write " + destination.u8string() + ": " + error->Message};
        auto published = ReplaceProductCatalog(temporary, destination);
        if (const auto* error = std::get_if<AssetError>(&published))
        {
            std::error_code cleanup;
            std::filesystem::remove(temporary, cleanup);
            return AssetError {error->Code,
                               error->Message + (cleanup ? ". Cannot remove " + temporary.u8string() : "")};
        }
        return std::nullopt;
    }

    [[nodiscard]] inline std::optional<AssetError>
    SaveToolText(const std::filesystem::path& file, const std::string& text, bool createOnly = false)
    {
        const auto* bytes = reinterpret_cast<const std::byte*>(text.data());
        if (!createOnly)
            return SaveToolOutput(file, {bytes, bytes + text.size()});
        const auto written = WriteProductFile(file, {bytes, bytes + text.size()});
        if (const auto* error = std::get_if<AssetError>(&written))
            return *error;
        return std::nullopt;
    }
} // namespace Kans
