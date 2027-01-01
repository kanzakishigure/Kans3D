#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <variant>
#include "Kans3D/Asset/AssetError.h"
#include "Kans3D/Asset/Product/ProductRecord.h"

namespace Kans
{
    KANS_API void RenameWithRetry(const std::filesystem::path& from,
                                  const std::filesystem::path& to,
                                  std::error_code&             error,
                                  bool                         durable = false);

    class ProductStoreLock
    {
    public:
        KANS_API ~ProductStoreLock();
        ProductStoreLock(const ProductStoreLock&)                                                   = delete;
        ProductStoreLock&                                        operator=(const ProductStoreLock&) = delete;
        static KANS_API                                          std::variant<Scope<ProductStoreLock>, AssetError>
        Acquire(const std::filesystem::path& file, bool* inUse = nullptr, bool transient = false);

    private:
        explicit ProductStoreLock(intptr_t handle) : m_Handle(handle) {}
        intptr_t m_Handle = -1;
#ifndef _WIN32
        std::filesystem::path m_Transient;
#endif
    };

    [[nodiscard]] KANS_API std::variant<std::monostate, AssetError>
                           WriteProductFile(const std::filesystem::path& path, const std::vector<std::byte>& bytes);
    // Publish complete bytes without replacing a competing writer. False means the destination already exists.
    [[nodiscard]] std::variant<bool, AssetError> CreateSidecarFile(const std::filesystem::path& path,
                                                                   const std::string&           text);
    [[nodiscard]] KANS_API                       std::variant<std::monostate, AssetError>
    ReplaceProductCatalog(const std::filesystem::path& temporary, const std::filesystem::path& destination);
    [[nodiscard]] std::variant<std::monostate, AssetError> SyncProductDirectory(const std::filesystem::path& directory);
    [[nodiscard]] KANS_API                                 std::variant<std::filesystem::path, AssetError>
                           ResolveProductFile(const std::filesystem::path& root, const AssetPath& relative);
    [[nodiscard]] KANS_API std::variant<std::vector<std::byte>, AssetError>
    ReadProductFile(const std::filesystem::path& path, uint64_t maximumBytes = 512 * 1024 * 1024);
    [[nodiscard]] KANS_API std::variant<std::vector<std::byte>, AssetError>
                           ReadRegisteredProduct(const std::filesystem::path& root, const ProductRecord& record);
} // namespace Kans
