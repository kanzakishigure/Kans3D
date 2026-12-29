#pragma once
#include "Kans3D/Asset/Runtime/TextureData.h"
namespace Kans
{
    std::variant<TextureData, AssetError> DecodeWebPicture(const std::vector<std::byte>& bytes);
}
