#include "kspch.h"
#include "TextureBlocks.h"
#include <bc7decomp.h>
#include <bc7enc.h>
#include <rgbcx.h>
#include "Kans3D/Core/ParallelFor.h"
#include "Kans3D/RHI/RHI.h"

namespace Kans
{
    namespace
    {
        constexpr uint32_t BlockExtent = 4;
        using PixelBlock               = std::array<bc7decomp::color_rgba, 16>;
        static_assert(sizeof(PixelBlock) == 64);

        uint32_t SourceRow(const TextureData& texture, uint32_t height, uint32_t y)
        {
            return !texture.TopDownBlocks && texture.Origin == TextureOrigin::TopLeft ? height - 1 - y : y;
        }

        struct EncodeLevel
        {
            TexturePixelFormat           Format;
            TextureOrigin                Origin;
            uint32_t                     Width, Height, Columns, BlockBytes;
            const std::byte*             Source;
            std::byte*                   Target;
            bc7enc_compress_block_params Parameters;

            static void Row(void* context, size_t blockY)
            {
                const auto& level = *static_cast<const EncodeLevel*>(context);
                for (uint32_t blockX = 0; blockX < level.Columns; ++blockX)
                {
                    std::array<uint8_t, 64> rgba;
                    for (uint32_t y = 0; y < BlockExtent; ++y)
                    {
                        const auto edgeY   = (std::min)(uint32_t(blockY) * BlockExtent + y, level.Height - 1);
                        const auto sourceY = level.Origin == TextureOrigin::TopLeft ? level.Height - 1 - edgeY : edgeY;
                        for (uint32_t x = 0; x < BlockExtent; ++x)
                        {
                            const auto sourceX = (std::min)(blockX * BlockExtent + x, level.Width - 1);
                            std::memcpy(rgba.data() + (y * BlockExtent + x) * 4,
                                        level.Source + (size_t(sourceY) * level.Width + sourceX) * 4,
                                        4);
                        }
                    }
                    auto* output = level.Target + (blockY * level.Columns + blockX) * level.BlockBytes;
                    switch (level.Format)
                    {
                        case TexturePixelFormat::BC3:
                            rgbcx::encode_bc3(8u, output, rgba.data());
                            break;
                        case TexturePixelFormat::BC1:
                            rgbcx::encode_bc1(8u, output, rgba.data(), false, false);
                            break;
                        case TexturePixelFormat::BC4:
                            rgbcx::encode_bc4(output, rgba.data());
                            break;
                        case TexturePixelFormat::BC5:
                            rgbcx::encode_bc5(output, rgba.data());
                            break;
                        default:
                            bc7enc_compress_block(output, rgba.data(), &level.Parameters);
                            break;
                    }
                }
            }
        };

        bool DecodeBlock(TexturePixelFormat format, const std::byte* block, PixelBlock& rgba)
        {
            auto* channels = reinterpret_cast<uint8_t*>(rgba.data());
            switch (format)
            {
                case TexturePixelFormat::BC1:
                    rgbcx::unpack_bc1(block, channels);
                    break;
                case TexturePixelFormat::BC3:
                    rgbcx::unpack_bc3(block, channels);
                    break;
                case TexturePixelFormat::BC4:
                    rgbcx::unpack_bc4(block, channels);
                    break;
                case TexturePixelFormat::BC5:
                    rgbcx::unpack_bc5(block, channels);
                    break;
                default:
                    return bc7decomp::unpack_bc7(block, rgba.data());
            }
            return true;
        }
    } // namespace

    float SampleTextureChannel(const TextureData& t, float u, float v, unsigned channel)
    {
        if (t.Kind != TextureKind::Texture2D || t.Mips.empty() || !t.Width || !t.Height || channel >= 4 ||
            !std::isfinite(u) || !std::isfinite(v))
            return 0;
        const auto& pixels = t.Mips.front().Pixels;
        const auto stride = TexturePixelBlockBytes(t.Format);
        const bool compressed = IsBlockCompressed(t.Format);
        const bool flip = compressed ? t.TopDownBlocks : t.Origin == TextureOrigin::TopLeft;
        auto        read       = [&](unsigned x, unsigned y) -> float {
            if (flip)
                y = t.Height - 1 - y;
            const size_t index = compressed ? size_t(y / 4) * ((t.Width + 3) / 4) + x / 4 : size_t(y) * t.Width + x;
            if (!stride || index >= pixels.size() / stride)
                return 0;
            const auto* bytes = pixels.data() + index * stride;
            if (t.Format == TexturePixelFormat::RGBA32Float)
            {
                float value;
                std::memcpy(&value, bytes + channel * sizeof(float), sizeof(float));
                return value;
            }
            PixelBlock block;
            if (compressed)
            {
                if ((t.Format == TexturePixelFormat::BC4 && channel > 0) ||
                    (t.Format == TexturePixelFormat::BC5 && channel > 1))
                    return channel == 3 ? 1.f : 0.f;
                if (!DecodeBlock(t.Format, bytes, block))
                    return 0;
                bytes = reinterpret_cast<const std::byte*>(&block[4 * (y % 4) + x % 4]);
            }
            else if (channel >= stride)
                return channel == 3 ? 1.f : 0.f;
            float value = std::to_integer<unsigned>(bytes[channel]) / 255.f;
            if (t.ColorSpace == TextureColorSpace::SRGB && channel < 3)
                return value <= .04045f ? value / 12.92f : std::pow((value + .055f) / 1.055f, 2.4f);
            return value;
        };
        float    x    = std::clamp(u * t.Width - .5f, 0.f, float(t.Width - 1));
        float    y    = std::clamp(v * t.Height - .5f, 0.f, float(t.Height - 1));
        unsigned left = unsigned(x), bottom = unsigned(y);
        unsigned right = (std::min)(left + 1, t.Width - 1), top = (std::min)(bottom + 1, t.Height - 1);
        auto row = [&](unsigned line) { return (1 - (x - left)) * read(left, line) + (x - left) * read(right, line); };
        return (1 - (y - bottom)) * row(bottom) + (y - bottom) * row(top);
    }

    std::variant<std::monostate, AssetError>
    EncodeTextureBlocks(TextureData& texture, TexturePixelFormat format, uint32_t bc7Quality)
    {
        if (texture.RenderTexture || texture.Kind != TextureKind::Texture2D ||
            texture.Format != TexturePixelFormat::RGBA8 || !IsBlockCompressed(format) ||
            bc7Quality > BC7ENC_MAX_UBER_LEVEL)
            return AssetError {AssetErrorCode::InvalidArgument, "Block encoding requires an RGBA8 2D texture"};
        if (auto valid = ValidateTextureData(texture); std::holds_alternative<AssetError>(valid))
            return std::get<AssetError>(valid);
        auto layout = TextureData {texture.Kind,
                                   format,
                                   texture.ColorSpace,
                                   texture.Usage,
                                   texture.AlphaMode,
                                   texture.Origin,
                                   texture.Width,
                                   texture.Height};
        if (format == TexturePixelFormat::BC5 && texture.Usage == TextureUsage::Normal)
            layout.AlphaMode = TextureAlphaMode::Opaque;
        if (format == TexturePixelFormat::BC1 && layout.AlphaMode != TextureAlphaMode::Opaque)
            return AssetError {AssetErrorCode::InvalidArgument, "BC1 requires opaque alpha mode"};
        if (auto size = TextureMipByteSize(layout, 0); std::holds_alternative<AssetError>(size))
            return AssetError {AssetErrorCode::InvalidArgument,
                               "Compression is incompatible with texture usage, color space or alpha"};

        static std::once_flag initialized;
        std::call_once(initialized, [] {
            bc7enc_compress_block_init();
            rgbcx::init();
        });
        bc7enc_compress_block_params parameters;
        bc7enc_compress_block_params_init(&parameters);
        bc7enc_compress_block_params_init_linear_weights(&parameters);
        parameters.m_uber_level = bc7Quality;

        const auto blockBytes = TexturePixelBlockBytes(format);
        for (uint32_t mip = 0; mip < texture.Mips.size(); ++mip)
        {
            const auto             width   = (std::max)(1u, texture.Width >> mip);
            const auto             height  = (std::max)(1u, texture.Height >> mip);
            const auto             columns = RenderHardware::TextureBlockCount(width, BlockExtent);
            const auto             rows    = RenderHardware::TextureBlockCount(height, BlockExtent);
            auto&                  pixels  = texture.Mips[mip].Pixels;
            std::vector<std::byte> encoded(size_t(columns) * rows * blockBytes);
            EncodeLevel            job {
                format, texture.Origin, width, height, columns, blockBytes, pixels.data(), encoded.data(), parameters};
            if (size_t(columns) * rows >= 1024)
            {
                static ParallelFor workers(12);
                static std::mutex  dispatch;
                std::unique_lock   lock(dispatch, std::try_to_lock);
                if (lock)
                {
                    workers.Run(rows, &job, &EncodeLevel::Row);
                    pixels = std::move(encoded);
                    continue;
                }
            }
            for (size_t row = 0; row < rows; ++row)
                EncodeLevel::Row(&job, row);
            pixels = std::move(encoded);
        }
        texture.Format    = format;
        texture.AlphaMode = layout.AlphaMode;
        return std::monostate {};
    }

    std::variant<TextureData, AssetError> DecodeTextureBlocks(const TextureData& texture, uint32_t mipCount)
    {
        if (texture.RenderTexture || !IsBlockCompressed(texture.Format) || !mipCount)
            return AssetError {AssetErrorCode::InvalidArgument, "Block decoding requires compressed mip data"};
        if (auto valid = ValidateTextureData(texture); std::holds_alternative<AssetError>(valid))
            return std::get<AssetError>(valid);
        TextureData out {texture.Kind,
                         TexturePixelFormat::RGBA8,
                         texture.ColorSpace,
                         texture.Usage,
                         texture.AlphaMode,
                         texture.Origin,
                         texture.Width,
                         texture.Height,
                         texture.Depth,
                         texture.Layers,
                         {},
                         texture.Filter,
                         texture.Wrap};
        mipCount              = (std::min)(mipCount, uint32_t(texture.Mips.size()));
        const auto blockBytes = TexturePixelBlockBytes(texture.Format);
        uint64_t   total      = 0;
        for (uint32_t mip = 0; mip < mipCount; ++mip)
        {
            const auto size = TextureMipByteSize(out, mip);
            if (auto* error = std::get_if<AssetError>(&size))
                return *error;
            total += std::get<uint64_t>(size);
            if (total > 512 * 1024 * 1024 - 48)
                return AssetError {AssetErrorCode::InvalidData, "Decoded Texture chain exceeds pixel budget"};
        }
        for (uint32_t mip = 0; mip < mipCount; ++mip)
        {
            const auto  width   = (std::max)(1u, texture.Width >> mip);
            const auto  height  = (std::max)(1u, texture.Height >> mip);
            const auto  columns = RenderHardware::TextureBlockCount(width, BlockExtent);
            const auto  rows    = RenderHardware::TextureBlockCount(height, BlockExtent);
            const auto& blocks  = texture.Mips[mip].Pixels;
            auto&       pixels  = out.Mips.emplace_back().Pixels;
            pixels.resize(size_t(width) * height * 4);
            for (uint32_t blockY = 0; blockY < rows; ++blockY)
                for (uint32_t blockX = 0; blockX < columns; ++blockX)
                {
                    PixelBlock rgba;
                    rgba.fill(bc7decomp::color_rgba(0, 0, 0, 255));
                    if (!DecodeBlock(
                            texture.Format, blocks.data() + (size_t(blockY) * columns + blockX) * blockBytes, rgba))
                        return AssetError {AssetErrorCode::InvalidData, "Invalid BC7 block"};
                    const auto x        = blockX * BlockExtent;
                    const auto y        = blockY * BlockExtent;
                    const auto rowBytes = (std::min)(BlockExtent, width - x) * 4;
                    for (uint32_t line = 0; line < BlockExtent && y + line < height; ++line)
                        std::memcpy(pixels.data() + (size_t(SourceRow(texture, height, y + line)) * width + x) * 4,
                                    rgba.data() + line * BlockExtent,
                                    rowBytes);
                }
        }
        return out;
    }
} // namespace Kans
