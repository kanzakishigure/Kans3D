#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "ImportedModelData.h"
#include "Kans3D/Asset/Product/ContentDigest.h"
#include <assimp/scene.h>

namespace Kans
{
    KANS_API bool EncodeEmbeddedPng(EmbeddedImage& image, unsigned width, unsigned height, const void* rgba);
    EmbeddedImage CopyEmbeddedImage(const aiTexture& image, const std::string& reference);

    // Canonicalize FBX filenames and *N aliases before collecting usage hints.
    inline std::string EmbeddedReference(const aiScene& scene, const char* name)
    {
        const auto [image, index] = scene.GetEmbeddedTextureAndIndex(name);
        return image ? "*" + std::to_string(index) : std::string(name);
    }
} // namespace Kans
