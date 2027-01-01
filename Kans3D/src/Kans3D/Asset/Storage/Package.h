#pragma once
#include "Kans3D/Core/Base/Api.h"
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
        KANS_API ~PackageKey();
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
        static KANS_API PackageKey Write(const std::filesystem::path&,
                                         PackageContents,
                                         const ProjectKey*,
                                         const PackageOptions& = {});
    };
    class PackageReader
    {
    public:
        static KANS_API PackageReader Open(const std::filesystem::path&, const PackageKey&, bool development = false);
        KANS_API Ref<const AssetRegistry> Registry() const;
        KANS_API const std::string& Manifest() const;
        KANS_API PackageBytes       Read(const std::string&           name,
                                         PackageKind                  kind,
                                         const std::function<bool()>& cancel = {}) const;
        PackageBytes             ReadRange(const std::string& name, uint64_t offset, size_t length) const;
        uint64_t                 BytesRead() const;
        void                     Verify() const;

    private:
        struct Mount;
        Ref<Mount> m_Data;
    };
    class KANS_TYPE_API PackageAssetProvider final : public IAssetProvider
    {
    public:
        bool                                   SupportsRanges() const override { return true; }
        KANS_API                               std::variant<PackageBytes, AssetError>
                                               ReadRange(const ProductRecord&, uint64_t, size_t) const override;
        explicit PackageAssetProvider(PackageReader reader) : m_Reader(std::move(reader)) {}
        KANS_API std::variant<PackageBytes, AssetError> Read(const ProductRecord&) const override;

    private:
        PackageReader m_Reader;
    };
} // namespace Kans
