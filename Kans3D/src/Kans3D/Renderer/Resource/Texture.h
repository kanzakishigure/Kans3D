#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <filesystem>
#include "Kans3D/Asset/Runtime/TextureData.h"
#include "Kans3D/Core/ByteBuffer.h"
#include "Kans3D/RHI/RHI.h"
namespace Kans
{
    struct TextureSpecification
    {
        uint32_t                    Width = 0, Height = 0;
        RenderHardware::Format      Format = RenderHardware::Format::RGBA8Unorm;
        RenderHardware::Filter      Minf = RenderHardware::Filter::Linear, Maxf = RenderHardware::Filter::Nearest;
        RenderHardware::AddressMode Wrap         = RenderHardware::AddressMode::Repeat;
        bool                        GenerateMips = false, SRGB = false;
    };
    class Texture : public Asset
    {
    public:
        virtual uint32_t                                  GetHeight() const         = 0;
        virtual uint32_t                                  GetWidth() const          = 0;
        virtual uintptr_t                                 GetImGuiTextureID() const = 0;
        virtual const std::filesystem::path&              GetPath() const = 0;
    };
    class KANS_TYPE_API Texture2D : public Texture
    {
    public:
        KANS_API Texture2D(std::shared_ptr<RenderHardware::Device>         device,
                           RenderHardware::Handle<RenderHardware::Texture> image,
                           const RenderHardware::SamplerDesc&              sampling = {},
                           std::filesystem::path                           path     = {});
        uint32_t                                               GetHeight() const override { return m_Height; }
        uint32_t                                               GetWidth() const override { return m_Width; }
        KANS_API uintptr_t                                     GetImGuiTextureID() const override;
        const std::filesystem::path& GetPath() const override { return m_Path; }
        const RenderHardware::Handle<RenderHardware::Texture>& GetResource() const { return m_Image; }
        const RenderHardware::SamplerDesc&                     GetSampling() const { return m_Sampling; }
        const std::shared_ptr<RenderHardware::Device>&         GetDevice() const { return m_Device; }
        [[nodiscard]] static KANS_API                          std::variant<Ref<Texture2D>, AssetError>
                        CreateFromProduct(const TextureData&                      data,
                                          std::shared_ptr<RenderHardware::Device> device      = {},
                                          bool                                    asyncUpload = false);
        static KANS_API Ref<Texture2D> Create(const TextureSpecification&  specification,
                                              const std::filesystem::path& filepath);
        static KANS_API Ref<Texture2D> Create(const TextureSpecification& specification, Buffer buffer = Buffer());

    private:
        static bool ProductNeedsDecoding(const TextureData&, RenderHardware::Device&);
        friend class TextureStreaming;
        friend class RenderAssetCache;
        static RenderHardware::TextureDesc ProductDescription(const TextureData& data, uint32_t firstMip);
        static RenderHardware::SamplerDesc ProductSampling(const TextureData& data);
        static RenderHardware::Handle<RenderHardware::Buffer> StageProductRegion(RenderHardware::Device&,
                                                                                 const TextureData&,
                                                                                 uint32_t mip,
                                                                                 uint32_t x,
                                                                                 uint32_t y,
                                                                                 uint32_t width,
                                                                                 uint32_t height);
        static void UploadProductMips(RenderHardware::Device&,
                                      const RenderHardware::Handle<RenderHardware::Texture>&,
                                      const TextureData&,
                                      uint32_t firstMip,
                                      bool     asyncUpload);
        static void RecordProductRegion(RenderHardware::Device&                                device,
                                        RenderHardware::CommandList&                           commands,
                                        const RenderHardware::Handle<RenderHardware::Texture>& image,
                                        const TextureData&                                     data,
                                        uint32_t                                               sourceMip,
                                        uint32_t                                               destinationMip,
                                        uint32_t                                               x,
                                        uint32_t                                               y,
                                        uint32_t                                               width,
                                        uint32_t                                               height);

        std::shared_ptr<RenderHardware::Device>         m_Device;
        RenderHardware::Handle<RenderHardware::Texture> m_Image;
        mutable RenderHardware::Handle<RenderHardware::Texture> m_Display;
        RenderHardware::SamplerDesc                     m_Sampling;
        std::filesystem::path                           m_Path;
        uint32_t                                        m_Width, m_Height;
    };
} // namespace Kans
