#pragma once
#include "Kans3D/Core/Base/Api.h"

#include "TextureData.h"

namespace Kans
{
    // Linear clamp-to-edge sampling at mip zero, matching the post-skin mask sampler.
    float SampleTextureChannel(const TextureData&, float u, float v, unsigned channel);

    // Blocks are stored in GPU row order. Origin records the row order of decoded pixels.
    [[nodiscard]] std::variant<std::monostate, AssetError>
    EncodeTextureBlocks(TextureData& texture, TexturePixelFormat format, uint32_t bc7Quality);
    [[nodiscard]] KANS_API std::variant<TextureData, AssetError> DecodeTextureBlocks(const TextureData& texture,
                                                                                     uint32_t mipCount = UINT32_MAX);
} // namespace Kans
