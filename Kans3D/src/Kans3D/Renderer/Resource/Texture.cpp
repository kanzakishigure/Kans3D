#include "kspch.h"
#include "Texture.h"
#include <cstring>
#include <stdexcept>
#include <glm/gtc/packing.hpp>
#include "Kans3D/Asset/Runtime/TextureBlocks.h"
#include "Kans3D/RHI/Backend.h"
#include "Kans3D/RHI/Vulkan/VulkanDevice.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Renderer/Resource/GpuBuildError.h"
#include "TextureFile.h"
namespace Kans
{
    Texture2D::Texture2D(std::shared_ptr<RenderHardware::Device>         device,
                         RenderHardware::Handle<RenderHardware::Texture> image,
                         const RenderHardware::SamplerDesc&              sampling,
                         std::filesystem::path                           path) :
        m_Device(std::move(device)), m_Image(std::move(image)), m_Sampling(sampling), m_Path(std::move(path))
    {
        if (!m_Device || !m_Image || m_Image->GetDesc().Dimension != RenderHardware::TextureDimension::Texture2D)
            throw std::invalid_argument("Texture2D requires a device and a 2D image");
        m_Width  = m_Image->GetDesc().Width;
        m_Height = m_Image->GetDesc().Height;
    }
    RenderHardware::TextureDesc Texture2D::ProductDescription(const TextureData& data, uint32_t firstMip)
    {
        using namespace RenderHardware;
        TextureDesc desc;
        desc.Width          = (std::max)(1u, data.Width >> firstMip);
        desc.Height         = (std::max)(1u, data.Height >> firstMip);
        desc.MipLevels      = uint32_t(data.Mips.size()) - firstMip;
        desc.ProductTexture = true;
        desc.Usage          = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::CopySource |
                              RenderHardware::TextureUsage::CopyDestination;
        switch (data.Format)
        {
            case TexturePixelFormat::R8:
                desc.PixelFormat = Format::R8Unorm;
                break;
            case TexturePixelFormat::RG8:
                desc.PixelFormat = Format::RG8Unorm;
                break;
            case TexturePixelFormat::RGBA8:
                desc.PixelFormat = data.ColorSpace == TextureColorSpace::SRGB ? Format::RGBA8Srgb : Format::RGBA8Unorm;
                break;
            case TexturePixelFormat::RGBA32Float:
                desc.PixelFormat = Format::RGBA32Float;
                break;
            case TexturePixelFormat::BC1:
                desc.PixelFormat = data.ColorSpace == TextureColorSpace::SRGB ? Format::BC1Srgb : Format::BC1Unorm;
                break;
            case TexturePixelFormat::BC4:
                desc.PixelFormat = Format::BC4Unorm;
                break;
            case TexturePixelFormat::BC5:
                desc.PixelFormat = Format::BC5Unorm;
                break;
            case TexturePixelFormat::BC3:
                desc.PixelFormat = data.ColorSpace == TextureColorSpace::SRGB ? Format::BC3Srgb : Format::BC3Unorm;
                break;
            case TexturePixelFormat::BC7:
                desc.PixelFormat = data.ColorSpace == TextureColorSpace::SRGB ? Format::BC7Srgb : Format::BC7Unorm;
                break;
        }
        return desc;
    }

    namespace
    {
        // BC1 stores one byte of selectors per row. BC4 stores 12 bits per row.
        // Both layouts allow a vertical flip without changing endpoints.
        void ReverseBlockRows(std::byte* block, TexturePixelFormat format, unsigned rows)
        {
            using F = TexturePixelFormat;
            if (format == F::BC1 || format == F::BC3)
            {
                auto* selectors = block + (format == F::BC1 ? 4 : 12);
                std::reverse(selectors, selectors + rows);
                if (format == F::BC1)
                    return;
            }
            for (unsigned channel = 0; channel < (format == F::BC5 ? 2u : 1u); ++channel)
            {
                auto*    selectors = block + channel * 8 + 2;
                uint64_t bits      = 0;
                for (unsigned j = 0; j < 6; ++j)
                    bits |= uint64_t(selectors[j]) << (8 * j);
                uint64_t result = 0;
                for (unsigned j = 0; j < rows; ++j)
                    result = (result << 12) | ((bits >> (12 * j)) & 4095);
                for (unsigned j = 0; j < 6; ++j)
                    selectors[j] = std::byte(result >> (8 * j));
            }
        }
    } // namespace

    bool Texture2D::ProductNeedsDecoding(const TextureData& data, RenderHardware::Device& device)
    {
        if (data.TopDownBlocks)
        {
            // BC7 partitions and partial last block rows cannot simply be reversed.
            if (data.Format == TexturePixelFormat::BC7)
                return true;
            for (size_t level = 0; level < data.Mips.size(); ++level)
            {
                const auto height = data.Height >> level;
                if (height > 4 && height % 4)
                    return true;
            }
        }
        return IsBlockCompressed(data.Format) && (!device.SupportsBlockCompressedTextures() ||
                                                  !(device.GetSupportedSampleCounts(ProductDescription(data, 0)) & 1u));
    }

    RenderHardware::SamplerDesc Texture2D::ProductSampling(const TextureData& data)
    {
        using namespace RenderHardware;
        SamplerDesc sampling;
        sampling.Min = sampling.Mag = sampling.Mip =
            data.Filter == TextureFilter::Nearest ? Filter::Nearest : Filter::Linear;
        sampling.U = sampling.V = sampling.W = data.Wrap == TextureWrap::Clamp  ? AddressMode::ClampToEdge :
                                               data.Wrap == TextureWrap::Mirror ? AddressMode::MirrorRepeat :
                                                                                  AddressMode::Repeat;
        return sampling;
    }

    void Texture2D::RecordProductRegion(RenderHardware::Device&                                device,
                                        RenderHardware::CommandList&                           commands,
                                        const RenderHardware::Handle<RenderHardware::Texture>& image,
                                        const TextureData&                                     data,
                                        uint32_t                                               sourceMip,
                                        uint32_t                                               destinationMip,
                                        uint32_t                                               x,
                                        uint32_t                                               y,
                                        uint32_t                                               width,
                                        uint32_t                                               height)
    {
        auto upload = StageProductRegion(device, data, sourceMip, x, y, width, height);
        commands.CopyBufferToTextureRegion(upload, 0, image, x, y, width, height, {destinationMip, 0});
    }

    RenderHardware::Handle<RenderHardware::Buffer> Texture2D::StageProductRegion(RenderHardware::Device& device,
                                                                                 const TextureData&      data,
                                                                                 uint32_t                sourceMip,
                                                                                 uint32_t                x,
                                                                                 uint32_t                y,
                                                                                 uint32_t                width,
                                                                                 uint32_t                height)
    {
        using namespace RenderHardware;
        const auto&  source       = data.Mips[sourceMip].Pixels;
        const auto   block        = IsBlockCompressed(data.Format) ? 4u : 1u;
        const auto   sourceHeight = TextureBlockCount((std::max)(1u, data.Height >> sourceMip), block);
        const auto   sourceWidth  = TextureBlockCount((std::max)(1u, data.Width >> sourceMip), block);
        const auto   blockBytes   = TexturePixelBlockBytes(data.Format);
        const size_t stride       = size_t(sourceWidth) * blockBytes;
        const size_t row          = size_t(TextureBlockCount(width, block)) * blockBytes;
        const auto   rows         = TextureBlockCount(height, block);
        const size_t bytes        = row * rows;
        x /= block;
        y /= block;
        auto         upload       = device.CreateBuffer({bytes, BufferUsage::CopySource, MemoryUsage::Upload});
        // Authored UV v=0 addresses the bottom of imported images. Float Products are little-endian.
        const bool     flip        = data.TopDownBlocks || (block == 1 && data.Origin == TextureOrigin::TopLeft);
        const uint32_t endianProbe = 1;
        const bool     swapFloats =
            *reinterpret_cast<const uint8_t*>(&endianProbe) == 0 && data.Format == TexturePixelFormat::RGBA32Float;
        if (!flip && !swapFloats && row == stride)
            upload->Write(0, source.data() + y * stride, bytes);
        else
        {
            std::vector<std::byte> packed(bytes);
            for (size_t line = 0; line < rows; ++line)
            {
                const size_t sourceRow = flip ? sourceHeight - 1 - (y + line) : y + line;
                std::memcpy(packed.data() + line * row, source.data() + sourceRow * stride + x * blockBytes, row);
            }
            if (data.TopDownBlocks)
            {
                const unsigned validRows = std::clamp(data.Height >> sourceMip, 1u, 4u);
                for (size_t offset = 0; offset < bytes; offset += blockBytes)
                    ReverseBlockRows(packed.data() + offset, data.Format, validRows);
            }
            if (swapFloats)
                for (size_t offset = 0; offset < bytes; offset += 4)
                    std::reverse(packed.data() + offset, packed.data() + offset + 4);
            upload->Write(0, packed.data(), bytes);
        }
        return upload;
    }

    void Texture2D::UploadProductMips(RenderHardware::Device&                                device,
                                      const RenderHardware::Handle<RenderHardware::Texture>& image,
                                      const TextureData&                                     data,
                                      uint32_t                                               first,
                                      bool                                                   asyncUpload)
    {
        using namespace RenderHardware;
        std::vector<InitialUpload> uploads;
        auto                       commands = asyncUpload ? Handle<CommandList> {} : device.CreateCommandList();
        for (uint32_t mip = first; mip < data.Mips.size(); ++mip)
        {
            const uint32_t width   = (std::max)(1u, data.Width >> mip);
            const uint32_t height  = (std::max)(1u, data.Height >> mip);
            auto           staging = StageProductRegion(device, data, mip, 0, 0, width, height);
            if (asyncUpload)
                uploads.push_back({std::move(staging), {}, image, {mip - first, 0}});
            else
                commands->CopyBufferToTexture(staging, 0, image, {mip - first, 0});
        }
        if (asyncUpload)
            SubmitVulkanInitialUploads(device, uploads);
        else
            device.Submit(commands);
    }

    uintptr_t Texture2D::GetImGuiTextureID() const
    {
        using namespace RenderHardware;
        const auto& source = m_Image->GetDesc();
        // Live colour targets sample as linear RGB. ImGui writes to UNORM, so use
        // the renderer's display transfer at unit exposure and keep the scene image intact.
        if ((uint32_t(source.Usage) & uint32_t(RenderHardware::TextureUsage::RenderTarget)) &&
            (source.PixelFormat == Format::RGBA8Srgb || source.PixelFormat == Format::RGBA16Float))
        {
            if (!m_Display)
            {
                TextureDesc desc;
                desc.Width       = source.Width;
                desc.Height      = source.Height;
                desc.PixelFormat = Format::RGBA8Unorm;
                desc.Usage       = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::RenderTarget;
                m_Display        = m_Device->CreateTexture(desc);
            }
            auto renderer = Renderer::Acquire(m_Device);
            auto commands = m_Device->CreateCommandList();
            renderer->GetToneMapping().Record(
                *m_Device, *commands, m_Image, {m_Display}, 1.f, false, ToneMappingMode::Standard);
            m_Device->Submit(commands);
            return m_Device->GetImGuiTextureID(m_Display, &m_Sampling);
        }
        return m_Device->GetImGuiTextureID(m_Image, &m_Sampling);
    }
    std::variant<Ref<Texture2D>, AssetError>
    Texture2D::CreateFromProduct(const TextureData&                      data,
                                 std::shared_ptr<RenderHardware::Device> device,
                                 bool                                    asyncUpload)
    {
        if (data.RenderTexture)
            return AssetError {AssetErrorCode::InvalidArgument, "RenderTexture requires RenderAssetCache"};
        auto valid = ValidateTextureData(data);
        if (auto* error = std::get_if<AssetError>(&valid))
            return *error;
        if (data.Kind != TextureKind::Texture2D)
            return AssetError {AssetErrorCode::NotImplemented, "Only 2D product textures are supported"};
        if (!device)
        {
            if (RenderHardware::GetBackend() == RenderHardware::Backend::None)
                return AssetError {AssetErrorCode::NotImplemented, "Texture upload is unavailable for this backend"};
            try
            {
                device = RenderHardware::GetSharedDevice();
            }
            catch (const std::exception& e)
            {
                return AssetError {AssetErrorCode::InvalidArgument, e.what()};
            }
        }
        try
        {
            std::optional<TextureData> decoded;
            if (ProductNeedsDecoding(data, *device))
            {
                auto result = DecodeTextureBlocks(data);
                if (const auto* error = std::get_if<AssetError>(&result))
                    return *error;
                decoded = std::get<TextureData>(std::move(result));
            }
            const auto& upload = decoded ? *decoded : data;
            auto        image  = device->CreateTexture(ProductDescription(upload, 0));
            UploadProductMips(*device, image, upload, 0, asyncUpload);
            return CreateRef<Texture2D>(std::move(device), std::move(image), ProductSampling(upload));
        }
        catch (const std::exception& e)
        {
            return GpuBuildError(e);
        }
    }

    namespace
    {
        RenderHardware::SamplerDesc Sampling(const TextureSpecification& spec)
        {
            RenderHardware::SamplerDesc sampling;
            sampling.Min = spec.Minf;
            sampling.Mag = spec.Maxf;
            sampling.Mip = spec.Minf;
            sampling.U = sampling.V = sampling.W = spec.Wrap;
            if (!spec.GenerateMips)
                sampling.MaxLod = 0;
            return sampling;
        }
    }
    Ref<Texture2D> Texture2D::Create(const TextureSpecification& spec, const std::filesystem::path& path)
    {
        // Preserve the caller's path spelling, but resolve relative files against the current working directory.
        std::error_code pathError;
        auto            absolutePath = std::filesystem::absolute(path, pathError);
        const auto      colorSpace   = spec.SRGB || spec.Format == RenderHardware::Format::RGBA8Srgb ?
                                           TextureColorSpace::SRGB :
                                           TextureColorSpace::Linear;
        auto            decoded =
            pathError ?
                std::variant<TextureData, AssetError>(AssetError {AssetErrorCode::IoError, pathError.message()}) :
                DecodeTextureFileForDisplay(absolutePath, colorSpace);
        if (auto* error = std::get_if<AssetError>(&decoded))
        {
            if (Log::GetCoreLogger())
                CORE_ERROR(
                    "Cannot load texture '{}': {}. Using magenta checker fallback.", path.u8string(), error->Message);
            else
                std::cerr << "Cannot load texture '" << path.u8string() << "': " << error->Message
                          << ". Using magenta checker fallback.\n";
            auto fallbackSpec  = spec;
            fallbackSpec.Width = fallbackSpec.Height = 2;
            fallbackSpec.Format                      = RenderHardware::Format::RGBA8Unorm;
            fallbackSpec.SRGB                        = false;
            uint8_t pixels[]                         = {255, 0, 255, 255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 0, 255, 255};
            auto    fallback                         = Create(fallbackSpec, Buffer(pixels, sizeof(pixels)));
            fallback->m_Path                         = path;
            return fallback;
        }
        auto data = std::get<TextureData>(std::move(decoded));
        if (data.Format == TexturePixelFormat::RGBA32Float)
        {
            // The old file loader stored HDR files at half precision, unlike authored full-float Products.
            auto       device = RenderHardware::GetSharedDevice();
            const bool            flip   = data.Origin == TextureOrigin::TopLeft;
            std::vector<uint16_t> half(size_t(data.Width) * data.Height * 4);
            for (size_t y = 0; y < data.Height; ++y)
                for (size_t x = 0; x < size_t(data.Width) * 4; ++x)
                {
                    auto* bytes =
                        data.Mips[0].Pixels.data() + ((flip ? data.Height - 1 - y : y) * data.Width * 4 + x) * 4;
                    uint32_t word = 0;
                    for (unsigned b = 0; b < 4; ++b)
                        word |= uint32_t(std::to_integer<uint8_t>(bytes[b])) << (8 * b);
                    float value;
                    std::memcpy(&value, &word, 4);
                    half[y * data.Width * 4 + x] = glm::packHalf1x16(value);
                }
            auto hdrSpec    = spec;
            hdrSpec.Width   = data.Width;
            hdrSpec.Height  = data.Height;
            hdrSpec.Format  = RenderHardware::Format::RGBA16Float;
            hdrSpec.SRGB    = false;
            auto texture    = Create(hdrSpec, Buffer(half.data(), uint32_t(half.size() * sizeof(uint16_t))));
            texture->m_Path = path;
            return texture;
        }
        uint32_t levels = 1;
        if (spec.GenerateMips)
            for (auto size = std::max(data.Width, data.Height); size > 1; size >>= 1)
                ++levels;
        for (uint32_t level = 1; level < levels; ++level)
            data.Mips.push_back({std::vector<std::byte>(std::get<uint64_t>(TextureMipByteSize(data, level)))});
        auto uploaded = CreateFromProduct(data);
        if (auto* error = std::get_if<AssetError>(&uploaded))
            throw std::runtime_error(error->Message);
        auto texture        = std::get<Ref<Texture2D>>(std::move(uploaded));
        texture->m_Path     = path;
        texture->m_Sampling = Sampling(spec);
        if (levels > 1)
        {
            auto commands = texture->m_Device->CreateCommandList();
            commands->GenerateMips(texture->m_Image);
            texture->m_Device->Submit(commands);
        }
        return texture;
    }
    Ref<Texture2D> Texture2D::Create(const TextureSpecification& spec, Buffer bytes)
    {
        auto                        device = RenderHardware::GetSharedDevice();
        RenderHardware::TextureDesc desc;
        desc.Width       = spec.Width;
        desc.Height      = spec.Height;
        desc.PixelFormat = spec.SRGB && spec.Format == RenderHardware::Format::RGBA8Unorm ?
                               RenderHardware::Format::RGBA8Srgb :
                               spec.Format;
        desc.Usage       = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::CopySource |
                           RenderHardware::TextureUsage::CopyDestination;
        if (spec.GenerateMips)
            for (auto size = std::max(desc.Width, desc.Height); size > 1; size >>= 1)
                ++desc.MipLevels;
        auto image = device->CreateTexture(desc);
        if (bytes.Data && bytes.Size)
        {
            auto upload = device->CreateBuffer(
                {bytes.Size, RenderHardware::BufferUsage::CopySource, RenderHardware::MemoryUsage::Upload});
            upload->Write(0, bytes.Data, bytes.Size);
            auto commands = device->CreateCommandList();
            commands->CopyBufferToTexture(upload, 0, image, {});
            if (desc.MipLevels > 1)
                commands->GenerateMips(image);
            device->Submit(commands);
        }
        return CreateRef<Texture2D>(std::move(device), std::move(image), Sampling(spec));
    }
} // namespace Kans
