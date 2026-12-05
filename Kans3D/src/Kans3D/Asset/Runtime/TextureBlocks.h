#pragma once

#include "TextureData.h"

namespace Kans
{
    // Blocks are stored in GPU row order. Origin records the row order of decoded pixels.
    [[nodiscard]] std::variant<std::monostate, AssetError>
    EncodeTextureBlocks(TextureData& texture, TexturePixelFormat format, uint32_t bc7Quality);
    [[nodiscard]] std::variant<TextureData, AssetError> DecodeTextureBlocks(const TextureData& texture,
                                                                            uint32_t           mipCount = UINT32_MAX);
} // namespace Kans
