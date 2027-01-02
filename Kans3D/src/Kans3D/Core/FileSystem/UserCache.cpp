#include "kspch.h"
#include "UserCache.h"
#include <cstdlib>
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/Engine.h"

namespace Kans
{
    namespace
    {
        constexpr size_t DigestBytes = 64; // SHA-256 encoded as hex.
    }

    std::filesystem::path GetUserCacheDirectory()
    {
        // KANS_USER_CACHE=off disables the per-user caches (test isolation); an absolute path replaces the folder.
#ifdef _WIN32
        if (const auto* overridden = _wgetenv(L"KANS_USER_CACHE"); overridden && *overridden)
        {
            if (std::wstring_view(overridden) == L"off")
                return {};
            if (const auto path = std::filesystem::path(overridden); path.is_absolute())
                return path;
        }
        if (const auto* appData = _wgetenv(L"LOCALAPPDATA"); appData && std::filesystem::path(appData).is_absolute())
            return std::filesystem::path(appData) / "Kans3D" / "Cache" / EngineVersion;
#else
        if (const auto* overridden = std::getenv("KANS_USER_CACHE"); overridden && *overridden)
        {
            if (std::string_view(overridden) == "off")
                return {};
            if (const auto path = std::filesystem::u8path(overridden); path.is_absolute())
                return path;
        }
        if (const auto* xdg = std::getenv("XDG_CACHE_HOME"); xdg && std::filesystem::path(xdg).is_absolute())
            return std::filesystem::path(xdg) / "Kans3D" / EngineVersion;
        if (const auto* home = std::getenv("HOME"); home && std::filesystem::path(home).is_absolute())
            return std::filesystem::path(home) / ".cache" / "Kans3D" / EngineVersion;
#endif
        return {};
    }

    bool WriteUserCacheEntry(const std::filesystem::path& path, const std::vector<std::byte>& data)
    {
        if (path.empty())
            return false;
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        if (error)
            return false;

        auto        bytes  = data;
        const auto  digest = ComputeContentDigest(data);
        const auto* first  = reinterpret_cast<const std::byte*>(digest.data());
        bytes.insert(bytes.end(), first, first + digest.size());
        auto temporary = path;
        temporary += "." + SourceAssetID::Generate().ToString() + ".tmp";
        if (std::holds_alternative<AssetError>(WriteProductFile(temporary, bytes)))
            return false;
        if (std::holds_alternative<AssetError>(ReplaceProductCatalog(temporary, path)))
        {
            std::filesystem::remove(temporary, error);
            return false;
        }
        (void)SyncProductDirectory(path.parent_path());
        return true;
    }

    std::optional<std::vector<std::byte>> ReadUserCacheEntry(const std::filesystem::path& path, size_t maximumBytes)
    {
        if (path.empty())
            return std::nullopt;
        auto  read  = ReadProductFile(path, maximumBytes);
        auto* bytes = std::get_if<std::vector<std::byte>>(&read);
        if (!bytes || bytes->size() <= DigestBytes)
            return std::nullopt;
        const std::string digest(reinterpret_cast<const char*>(bytes->data() + bytes->size() - DigestBytes),
                                 DigestBytes);
        bytes->resize(bytes->size() - DigestBytes);
        if (ComputeContentDigest(*bytes) != digest)
            return std::nullopt;
        return std::move(*bytes);
    }
} // namespace Kans
