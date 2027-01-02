#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "ProductFiles.h"

namespace Kans
{
    class IAssetProvider
    {
    public:
        virtual ~IAssetProvider() = default;
        // Providers own the returned bytes and must support simultaneous reads.
        [[nodiscard]] virtual std::variant<std::vector<std::byte>, AssetError>
        Read(const ProductRecord& record) const = 0;
        virtual bool SupportsRanges() const { return false; }
        virtual std::variant<std::vector<std::byte>, AssetError>
        ReadRange(const ProductRecord& record, uint64_t offset, size_t length) const
        {
            if (offset > record.Location.ByteSize || length > record.Location.ByteSize - offset)
                return AssetError {AssetErrorCode::InvalidArgument, "Read outside asset"};
            auto result = Read(record);
            if (auto error = std::get_if<AssetError>(&result))
                return *error;
            const auto& bytes = std::get<std::vector<std::byte>>(result);
            if (bytes.size() != record.Location.ByteSize)
                return AssetError {AssetErrorCode::InvalidData, "Wrong asset size"};
            return std::vector<std::byte>(bytes.begin() + offset, bytes.begin() + offset + length);
        }
        // Source-aware providers may rebuild once after an engine ABI mismatch.
        // Returns the newly published bytes; read-only packages retain the original failure.
        virtual std::variant<std::vector<std::byte>, AssetError> RebuildStale(const ProductRecord&) const
        {
            return AssetError {AssetErrorCode::NotImplemented, "Provider has no source importer"};
        }
    };

    class KANS_TYPE_API LooseFileAssetProvider final : public IAssetProvider
    {
    public:
        [[nodiscard]] static KANS_API std::variant<Ref<LooseFileAssetProvider>, AssetError>
                                      Open(const std::filesystem::path& root);
        [[nodiscard]] KANS_API        std::variant<std::vector<std::byte>, AssetError>
                                      Read(const ProductRecord& record) const override;
        const std::filesystem::path&                                   GetRoot() const { return m_Root; }

    private:
        explicit LooseFileAssetProvider(std::filesystem::path root) : m_Root(std::move(root)) {}
        std::filesystem::path m_Root;
    };
} // namespace Kans
