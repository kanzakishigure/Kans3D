#pragma once
#include "Kans3D/Core/Base/Api.h"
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
    KANS_API std::optional<TextureProductStorageInfo> ReadTextureProductStorage(std::istream& stream);
    [[nodiscard]] KANS_API                            std::variant<std::vector<std::byte>, AssetError>
                                                      EncodeTextureProduct(const TextureData& texture);
    [[nodiscard]] KANS_API std::variant<TextureData, AssetError> DecodeTextureProduct(const std::byte* bytes,
                                                                                      size_t           size);
} // namespace Kans
