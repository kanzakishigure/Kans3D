#pragma once
#include <array>
#include <functional>
#include "Kans3D/Asset/AssetRegistry.h"
#include "AssetProvider.h"
namespace Kans
{
    using PackageBytes = std::vector<std::byte>;
    using KeyIdentity  = std::array<unsigned char, 16>;
    struct PackageKey
    {
        std::array<unsigned char, 32> Bytes {};
        ~PackageKey();
    };
    struct ProjectKey
    {
        KeyIdentity ID {};
        PackageKey  Master;
    };
    enum class PackageKind : uint8_t
    {
        Product = 1,
        Scene,
        Environment,
        Font,
        ManagedAssembly,
        ShaderArtifact,
        SplashPicture
    };
    struct PackageInput
    {
        PackageKind                   Kind;
        std::string                   Name;
        AssetID                       ID;
        std::function<PackageBytes()> Load;
    };
    struct PackageContents
    {
        std::string               Manifest;
        AssetRegistry             Registry;
        std::vector<PackageInput> Entries;
    };
    struct PackageOptions
    {
        bool                  Development = false;
        bool                  Encrypt     = true;
        std::function<bool()> Cancel;
        std::function<void(const std::string&, uint64_t)> Stored;
    };
    class ExportPackageWriter
    {
    public:
        // Returns the key for this player only. Throws before publication on failure.
        static PackageKey
        Write(const std::filesystem::path&, PackageContents, const ProjectKey*, const PackageOptions& = {});
    };
    class PackageReader
    {
    public:
        static PackageReader     Open(const std::filesystem::path&, const PackageKey&, bool development = false);
        Ref<const AssetRegistry> Registry() const;
        const std::string&       Manifest() const;
        PackageBytes Read(const std::string& name, PackageKind kind, const std::function<bool()>& cancel = {}) const;
        PackageBytes             ReadRange(const std::string& name, uint64_t offset, size_t length) const;
        uint64_t                 BytesRead() const;
        void                     Verify() const;

    private:
        struct Mount;
        Ref<Mount> m_Data;
    };
    class PackageAssetProvider final : public IAssetProvider
    {
    public:
        bool                                   SupportsRanges() const override { return true; }
        std::variant<PackageBytes, AssetError> ReadRange(const ProductRecord&, uint64_t, size_t) const override;
        explicit PackageAssetProvider(PackageReader reader) : m_Reader(std::move(reader)) {}
        std::variant<PackageBytes, AssetError> Read(const ProductRecord&) const override;

    private:
        PackageReader m_Reader;
    };
} // namespace Kans
