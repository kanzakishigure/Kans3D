#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <atomic>
#include <cstring>
#include <functional>
#include <mutex>
#include <optional>
#include <variant>
#include <vector>
#include "Kans3D/Asset/Asset.h"
#include "Kans3D/Asset/AssetError.h"
#include "RenderTexture.h"

namespace Kans
{
    enum class TextureKind : uint16_t
    {
        Texture2D = 0,
        Array2D   = 1,
        Cube      = 2,
        CubeArray = 3,
        Volume3D  = 4
    };
    enum class TexturePixelFormat : uint16_t
    {
        R8          = 0,
        RG8         = 1,
        RGBA8       = 2,
        RGBA32Float = 3,
        BC1         = 4,
        BC4         = 5,
        BC5         = 6,
        BC7         = 7,
        RGBA16Float = 8,
        BC3 = 9
    };
    constexpr bool IsBlockCompressed(TexturePixelFormat format)
    {
        return format == TexturePixelFormat::BC3 || (format >= TexturePixelFormat::BC1 && format <= TexturePixelFormat::BC7);
    }
    KANS_API uint32_t TexturePixelBlockBytes(TexturePixelFormat format);
    enum class TextureColorSpace : uint16_t
    {
        Linear = 0,
        SRGB   = 1
    };
    enum class TextureUsage : uint16_t
    {
        Data   = 0,
        Color  = 1,
        Normal = 2
    };
    enum class TextureAlphaMode : uint16_t
    {
        Opaque        = 0,
        Straight      = 1,
        Premultiplied = 2
    };
    enum class TextureOrigin : uint16_t
    {
        TopLeft    = 0,
        BottomLeft = 1
    };

    enum class TextureFilter : uint16_t
    {
        Linear  = 0,
        Nearest = 1
    };
    enum class TextureWrap : uint16_t
    {
        Repeat = 0,
        Clamp  = 1,
        Mirror = 2
    };

    struct TextureMipData
    {
        // Tightly packed layers, then depth slices, rows, pixels, components.
        // RGBA32Float components are canonical little-endian IEEE binary32 bytes.
        std::vector<std::byte> Pixels;
    };

    struct TextureData
    {
        TextureKind        Kind       = TextureKind::Texture2D;
        TexturePixelFormat Format     = TexturePixelFormat::RGBA8;
        TextureColorSpace  ColorSpace = TextureColorSpace::Linear;
        TextureUsage       Usage      = TextureUsage::Color;
        TextureAlphaMode   AlphaMode  = TextureAlphaMode::Straight;
        TextureOrigin      Origin     = TextureOrigin::TopLeft;
        uint32_t           Width = 0, Height = 0, Depth = 1, Layers = 1;
        // Contiguous levels starting at base. Layers remain constant; volume
        // depth shrinks with width/height. Cube face order: +X,-X,+Y,-Y,+Z,-Z.
        std::vector<TextureMipData> Mips;
        TextureFilter               Filter = TextureFilter::Linear;
        TextureWrap                 Wrap   = TextureWrap::Repeat;
        std::optional<RenderTextureSpecification> RenderTexture;
        bool TopDownBlocks = false; // Native DDS order, unlike GPU-ready encoded blocks.
        bool Readable      = false;
    };

    [[nodiscard]] std::variant<uint64_t, AssetError> TextureMipByteSize(const TextureData& texture, uint32_t level);
    [[nodiscard]] std::variant<std::monostate, AssetError> ValidateTextureData(const TextureData& texture);
    // Regenerates the full chain from base data. Cube seam-aware filtering is a
    // separate pending operation; this function rejects Cube/CubeArray input.
    [[nodiscard]] std::variant<TextureData, AssetError> GenerateTextureMips(const TextureData& texture);

    // Area filter in linear color space, with alpha association and normal renormalization.
    [[nodiscard]] std::variant<TextureData, AssetError> ResizeTexture(const TextureData&, uint32_t maxSize);

    struct TextureLayout
    {
        TextureData           Metadata;
        std::vector<uint64_t> Offsets;
        uint32_t              Tail = 0;
    };
    struct TextureRangeSource
    {
        TextureLayout                                  Layout;
        std::function<TextureData(uint32_t, uint32_t)> ReadLevels;
        std::function<TextureData()>                   ReadAll;
    };
    class TextureAsset final : public Asset
    {
    public:
        explicit TextureAsset(TextureData data) : m_Data(std::move(data)) {}
        static AssetType   GetStaticType() { return AssetType::Texture; }
        AssetType          GetAssetType() const override { return GetStaticType(); }
        TextureAsset(TextureData tail, Ref<const TextureRangeSource> ranges) :
            m_Data(std::move(tail)), m_Ranges(std::move(ranges))
        {}
        KANS_API const TextureData&          GetData() const;
        const TextureData&                   Resident() const { return m_Data; }
        const Ref<const TextureRangeSource>& Ranges() const { return m_Ranges; }
        bool WritePixels(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* pixels, size_t bytes)
        {
            if (!assetID.IsRuntime() || m_Data.RenderTexture || m_Data.Mips.empty() || !pixels || !width || !height ||
                x >= m_Data.Width || width > m_Data.Width - x || y >= m_Data.Height || height > m_Data.Height - y)
                return false;
            const size_t stride = TexturePixelBlockBytes(m_Data.Format);
            if (!stride || IsBlockCompressed(m_Data.Format) || bytes != stride * width * height)
                return false;
            auto& base = m_Data.Mips.front().Pixels;
            if (base.size() != stride * m_Data.Width * m_Data.Height)
                return false;
            for (size_t row = 0; row < height; ++row)
                std::memcpy(base.data() + ((row + y) * m_Data.Width + x) * stride,
                            static_cast<const std::byte*>(pixels) + row * width * stride,
                            width * stride);
            RequestUpdate();
            return true;
        }
        void               RequestUpdate() const { m_Requests.fetch_add(1, std::memory_order_relaxed); }
        uint64_t           UpdateRequests() const { return m_Requests.load(std::memory_order_relaxed); }

    private:
        TextureData m_Data;
        Ref<const TextureRangeSource>      m_Ranges;
        mutable std::once_flag             m_Once;
        mutable std::optional<TextureData> m_Full;
        mutable std::atomic<uint64_t> m_Requests {0};
    };
} // namespace Kans
