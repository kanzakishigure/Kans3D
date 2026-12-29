#include "kspch.h"
#include "TextureProduct.h"
#include <future>
#include "Kans3D/Asset/Storage/AssetProvider.h"

namespace Kans
{
    namespace
    {
        constexpr size_t kHeader = 48, kMaximumBytes = 512 * 1024 * 1024;
        constexpr uint32_t kMagic = 0x5845544b; // KTEX
        template<typename T>
        void Write(std::vector<std::byte>& out, T value)
        {
            for (size_t i = 0; i < sizeof(T); ++i)
                out.push_back(static_cast<std::byte>((value >> (i * 8)) & 255));
        }
        template<typename T>
        T Read(const std::byte*& cursor)
        {
            T value = 0;
            for (size_t i = 0; i < sizeof(T); ++i)
                value |= T(std::to_integer<uint8_t>(*cursor++)) << (i * 8);
            return value;
        }
    } // namespace

    uint16_t TextureProductVersion() { return 3; }

    bool TextureProductNeedsReimport(const std::byte* bytes, size_t size)
    {
        return bytes && size >= kHeader && Read<uint32_t>(bytes) == kMagic &&
               Read<uint16_t>(bytes) < TextureProductVersion();
    }

    std::optional<TextureProductStorageInfo> ReadTextureProductStorage(std::istream& stream)
    {
        std::array<std::byte, kHeader> header;
        if (!stream.read(reinterpret_cast<char*>(header.data()), header.size()))
            return {};
        const auto* cursor = header.data();
        if (Read<uint32_t>(cursor) != kMagic)
            return {};
        const auto version = Read<uint16_t>(cursor);
        if (!version || version > TextureProductVersion() || Read<uint16_t>(cursor) != uint16_t(AssetType::Texture))
            return {};
        Read<uint16_t>(cursor); // Kind
        const auto format = TexturePixelFormat(Read<uint16_t>(cursor));
        const auto space  = TextureColorSpace(Read<uint16_t>(cursor));
        if (!TexturePixelBlockBytes(format) || space > TextureColorSpace::SRGB)
            return {};
        return TextureProductStorageInfo {format, space};
    }

    std::variant<std::vector<std::byte>, AssetError> EncodeTextureProduct(const TextureData& texture)
    {
        auto valid = ValidateTextureData(texture);
        if (const auto* error = std::get_if<AssetError>(&valid))
            return *error;
        if (texture.RenderTexture)
        {
            auto text = SerializeRenderTexture(*texture.RenderTexture);
            if (auto* error = std::get_if<AssetError>(&text))
                return *error;
            const auto  source = std::string("KRTX") + std::get<std::string>(text);
            const auto* begin  = reinterpret_cast<const std::byte*>(source.data());
            return std::vector<std::byte>(begin, begin + source.size());
        }
        uint64_t payload = 0;
        for (const auto& mip : texture.Mips)
            payload += mip.Pixels.size();
        std::vector<std::byte> bytes;
        bytes.reserve(static_cast<size_t>(kHeader + payload));
        Write(bytes, kMagic);
        Write(bytes, TextureProductVersion());
        Write(bytes, uint16_t(AssetType::Texture));
        Write(bytes, uint16_t(texture.Kind));
        Write(bytes, uint16_t(texture.Format));
        Write(bytes, uint16_t(texture.ColorSpace));
        Write(bytes, uint16_t(texture.Usage));
        Write(bytes, texture.Width);
        Write(bytes, texture.Height);
        Write(bytes, texture.Depth);
        Write(bytes, texture.Layers);
        Write(bytes, uint32_t(texture.Mips.size()));
        Write(bytes, uint16_t(texture.AlphaMode));
        // v2 packs sampler settings into the former origin field. Linear/repeat
        // leave every byte other than the version identical to v1.
        Write(bytes,
              uint16_t(uint16_t(texture.Origin) | (uint16_t(texture.Filter) << 1) | (uint16_t(texture.Wrap) << 2) |
                       (texture.TopDownBlocks ? 16 : 0) | (texture.Readable ? 32 : 0)));
        Write(bytes, payload);
        for (const auto& mip : texture.Mips)
            bytes.insert(bytes.end(), mip.Pixels.begin(), mip.Pixels.end());
        return bytes;
    }

    std::variant<TextureData, AssetError> DecodeTextureProduct(const std::byte* bytes, size_t size)
    {
        if (bytes && size > 4 && size <= 1024 * 1024 && std::memcmp(bytes, "KRTX", 4) == 0)
        {
            auto parsed = ParseRenderTexture(std::string(reinterpret_cast<const char*>(bytes + 4), size - 4));
            if (auto* error = std::get_if<AssetError>(&parsed))
                return *error;
            TextureData out;
            out.RenderTexture = std::get<RenderTextureSpecification>(parsed);
            out.Width         = out.RenderTexture->Width;
            out.Height        = out.RenderTexture->Height;
            out.Wrap          = TextureWrap::Clamp;
            out.ColorSpace    = out.RenderTexture->Format == RenderTextureFormat::RGBA8SRGB ? TextureColorSpace::SRGB :
                                                                                              TextureColorSpace::Linear;
            return out;
        }
        auto parsed = ReadTextureLayout(bytes, size);
        if (auto error = std::get_if<AssetError>(&parsed))
            return *error;
        auto& layout = std::get<TextureLayout>(parsed);
        auto  out    = std::move(layout.Metadata);
        for (size_t i = 1; i < layout.Offsets.size(); ++i)
            out.Mips.push_back({std::vector<std::byte>(bytes + layout.Offsets[i - 1], bytes + layout.Offsets[i])});
        auto valid = ValidateTextureData(out);
        if (auto error = std::get_if<AssetError>(&valid))
            return *error;
        return out;
    }
    std::variant<TextureLayout, AssetError> ReadTextureLayout(const std::byte* bytes, size_t size)
    {
        if (!bytes || size < kHeader || size > kMaximumBytes)
            return AssetError {AssetErrorCode::InvalidData, "Invalid Texture Product byte length"};
        auto cursor = bytes;
        if (Read<uint32_t>(cursor) != kMagic)
            return AssetError {AssetErrorCode::InvalidData, "Invalid Texture Product magic"};
        const auto version = Read<uint16_t>(cursor);
        if (!version || version > TextureProductVersion())
            return AssetError {AssetErrorCode::UnsupportedVersion, "Unsupported Texture Product version"};
        if (Read<uint16_t>(cursor) != uint16_t(AssetType::Texture))
            return AssetError {AssetErrorCode::InvalidData, "Invalid Texture Product type"};
        TextureData out;
        out.Kind           = TextureKind(Read<uint16_t>(cursor));
        out.Format         = TexturePixelFormat(Read<uint16_t>(cursor));
        if (version < 3 && IsBlockCompressed(out.Format))
            return AssetError {AssetErrorCode::InvalidData, "Block compression requires Texture Product v3"};
        out.ColorSpace     = TextureColorSpace(Read<uint16_t>(cursor));
        out.Usage          = TextureUsage(Read<uint16_t>(cursor));
        out.Width          = Read<uint32_t>(cursor);
        out.Height         = Read<uint32_t>(cursor);
        out.Depth          = Read<uint32_t>(cursor);
        out.Layers         = Read<uint32_t>(cursor);
        const auto levels  = Read<uint32_t>(cursor);
        out.AlphaMode      = TextureAlphaMode(Read<uint16_t>(cursor));
        const auto sampling = Read<uint16_t>(cursor);
        if ((version == 1 && sampling > 1) || (sampling & ~uint16_t(63)))
            return AssetError {AssetErrorCode::InvalidData, "Invalid Texture Product sampler flags"};
        out.Origin         = TextureOrigin(sampling & 1);
        out.Filter         = TextureFilter((sampling >> 1) & 1);
        out.Wrap           = TextureWrap((sampling >> 2) & 3);
        out.TopDownBlocks  = (sampling & 16) != 0;
        out.Readable       = (sampling & 32) != 0;
        if (out.TopDownBlocks && !IsBlockCompressed(out.Format))
            return AssetError {AssetErrorCode::InvalidData, "Unexpected block orientation"};
        const auto payload = Read<uint64_t>(cursor);
        if (!levels || levels > 15 || payload != size - kHeader)
            return AssetError {AssetErrorCode::InvalidData, "Invalid Texture Product payload/mip count"};
        uint64_t            expected = 0;
        TextureLayout       layout;
        layout.Offsets.push_back(kHeader);
        for (uint32_t level = 0; level < levels; ++level)
        {
            auto count = TextureMipByteSize(out, level);
            if (const auto* error = std::get_if<AssetError>(&count))
                return *error;
            const auto value = std::get<uint64_t>(count);
            if (value > payload - expected)
                return AssetError {AssetErrorCode::InvalidData, "Truncated Texture Product mip payload"};
            expected += value;
            layout.Offsets.push_back(kHeader + expected);
            if (level + 1 < levels && ((std::max)(out.Width, out.Height) >> level) > 64)
                ++layout.Tail;
        }
        if (expected != payload)
            return AssetError {AssetErrorCode::InvalidData, "Texture Product has trailing payload bytes"};
        layout.Metadata = std::move(out);
        return layout;
    }
    const TextureData& TextureAsset::GetData() const
    {
        if (!m_Ranges)
            return m_Data;
        std::call_once(m_Once, [this] { m_Full = std::async(std::launch::async, m_Ranges->ReadAll).get(); });
        return *m_Full;
    }
    namespace
    {
        template<class T>
        T CheckedTexture(std::variant<T, AssetError> result)
        {
            if (auto error = std::get_if<AssetError>(&result))
                throw std::runtime_error(error->Message);
            return std::get<T>(std::move(result));
        }
    } // namespace
    Ref<TextureAsset> ReadTextureTail(const Ref<IAssetProvider>& provider, const ProductRecord& record)
    {
        if (record.Location.ByteSize < kHeader)
            return {};
        auto header = CheckedTexture(provider->ReadRange(record, 0, kHeader));
        if (header.size() != kHeader || memcmp(header.data(), "KTEX\3\0", 6))
            return {};
        auto  range  = CreateRef<TextureRangeSource>();
        auto& layout = range->Layout;
        layout       = CheckedTexture(ReadTextureLayout(header.data(), record.Location.ByteSize));
        if (layout.Metadata.Kind != TextureKind::Texture2D || !layout.Tail)
            return {};
        range->ReadAll = [provider, record] {
            auto bytes = CheckedTexture(provider->Read(record));
            return CheckedTexture(DecodeTextureProduct(bytes.data(), bytes.size()));
        };
        range->ReadLevels = [provider, record, layout](uint32_t first, uint32_t end) {
            const auto start = layout.Offsets.at(first);
            const auto count = layout.Offsets.at(end) - start;
            auto       bytes = CheckedTexture(provider->ReadRange(record, start, count));
            if (bytes.size() != count)
                throw std::runtime_error("Truncated texture levels");
            auto data   = layout.Metadata;
            data.Width  = (std::max)(1u, data.Width >> first);
            data.Height = (std::max)(1u, data.Height >> first);
            if (end == first + 1)
                data.Mips.push_back({std::move(bytes)});
            else
                for (auto i = first; i < end; ++i)
                    data.Mips.push_back({std::vector<std::byte>(bytes.begin() + (layout.Offsets[i] - start),
                                                                bytes.begin() + (layout.Offsets[i + 1] - start))});
            CheckedTexture(ValidateTextureData(data));
            return data;
        };
        auto tail      = range->ReadLevels(layout.Tail, uint32_t(layout.Offsets.size() - 1));
        auto asset     = CreateRef<TextureAsset>(std::move(tail), range);
        asset->assetID = record.Metadata.assetID;
        return asset;
    }
} // namespace Kans
