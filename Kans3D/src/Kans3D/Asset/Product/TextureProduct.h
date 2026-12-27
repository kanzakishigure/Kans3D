#pragma once
#include <iosfwd>
#include "Kans3D/Asset/Runtime/TextureData.h"

namespace Kans
{
    class IAssetProvider;
    struct ProductRecord;
    std::variant<TextureLayout, AssetError> ReadTextureLayout(const std::byte* header, size_t size);
    Ref<TextureAsset> ReadTextureTail(const Ref<IAssetProvider>& provider, const ProductRecord& record);
    uint16_t TextureProductVersion();
    bool     TextureProductNeedsReimport(const std::byte* bytes, size_t size);
    struct TextureProductStorageInfo
    {
        TexturePixelFormat Format;
        TextureColorSpace  ColorSpace;
    };
    std::optional<TextureProductStorageInfo>                       ReadTextureProductStorage(std::istream& stream);
    [[nodiscard]] std::variant<std::vector<std::byte>, AssetError> EncodeTextureProduct(const TextureData& texture);
    [[nodiscard]] std::variant<TextureData, AssetError> DecodeTextureProduct(const std::byte* bytes, size_t size);
} // namespace Kans
