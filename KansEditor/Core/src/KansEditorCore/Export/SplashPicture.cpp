#include "kspch.h"
#include "SplashPicture.h"
#ifdef _WIN32
#include <glm/gtc/color_space.hpp>
#include <glm/gtc/packing.hpp>
#include <glm/gtc/type_precision.hpp>
#endif
#include "Kans3D/Asset/Importer/Texture/TextureSource.h"
#include "Kans3D/Asset/Runtime/TextureBlocks.h"
#include "Kans3D/Asset/SourceAssetMetaSerializer.h"
#include "Kans3D/Project/PlayerAssets.h"

namespace Kans
{
    SplashSource ReadSplashSource(const std::filesystem::path& root, const std::filesystem::path& picture)
    {
        const auto path = root / picture;
        const auto relative =
            std::filesystem::weakly_canonical(path).lexically_relative(std::filesystem::canonical(root));
        if (relative.empty() || *relative.begin() == "..")
            throw std::runtime_error("Choose a picture inside the project");
        return {path, picture.lexically_normal(), Player::Require(ReadTextureSourceBytes(path), path)};
    }

    std::string SplashWarning(const std::filesystem::path& picture, const std::exception& error)
    {
        return "Cannot use splash picture " + picture.generic_u8string() + ". " + error.what();
    }

    TextureData SplashSource::Decode(std::string* metadataDigest)
    {
        auto bytes   = std::move(Bytes);
        auto sidecar = File;
        sidecar += ".kmeta";
        auto                  metadata = SourceAssetMetaSerializer::Load(sidecar, AssetPath(Picture), metadataDigest);
        TextureImportSettings options;
        const auto*           error = std::get_if<AssetError>(&metadata);
        if (!error || error->Code != AssetErrorCode::NotFound)
        {
            auto source = Player::Require(std::move(metadata), sidecar);
            options     = Player::Require(ParseTextureImportSettings(source.Import.Settings), sidecar);
        }
        options.GenerateMips = false;
        auto texture         = Player::Require(ParseTextureBytes(File, bytes, options), File);
        if (texture.Kind != TextureKind::Texture2D || texture.RenderTexture || texture.Mips.empty())
            throw std::runtime_error("Choose a 2D texture for the splash picture");
        if (IsBlockCompressed(texture.Format))
            texture = Player::Require(DecodeTextureBlocks(texture, 1), File);
        return texture;
    }

#ifdef _WIN32
    SplashPicture PrepareSplashPicture(const std::filesystem::path& root, const SplashSettings& settings)
    {
        return PrepareSplashPicture(ReadSplashSource(root, settings.Picture).Decode(), settings.Background);
    }

    SplashPicture PrepareSplashPicture(const TextureData& texture, glm::vec3 background)
    {
        SplashPicture picture;
        picture.Size = {texture.Width, texture.Height};
        picture.Pixels.resize(size_t(texture.Width) * texture.Height * 4);
        const auto& source = texture.Mips.front().Pixels;
        const auto  stride = TexturePixelBlockBytes(texture.Format);
        for (unsigned y = 0; y < texture.Height; ++y)
        {
            unsigned row = texture.Origin == TextureOrigin::TopLeft ? y : texture.Height - y - 1;
            for (unsigned x = 0; x < texture.Width; ++x)
            {
                const auto* pixel = source.data() + (size_t(row) * texture.Width + x) * stride;
                glm::vec4   rgba(0, 0, 0, 1);
                if (texture.Format == TexturePixelFormat::RGBA32Float)
                    std::memcpy(&rgba, pixel, 16);
                else if (texture.Format == TexturePixelFormat::RGBA16Float)
                {
                    glm::u16vec4 half;
                    std::memcpy(&half, pixel, 8);
                    rgba = glm::unpackHalf(half);
                }
                else
                    for (unsigned c = 0; c < stride; ++c)
                        rgba[c] = std::to_integer<unsigned>(pixel[c]) / 255.f;
                auto rgb = glm::vec3(rgba);
                if (texture.ColorSpace == TextureColorSpace::Linear)
                    rgb = glm::convertLinearToSRGB(rgb);
                if (texture.AlphaMode == TextureAlphaMode::Straight)
                    rgb = glm::mix(background, rgb, rgba.a);
                else if (texture.AlphaMode == TextureAlphaMode::Premultiplied)
                    rgb += background * (1 - rgba.a);
                auto dib = glm::packUnorm4x8(glm::vec4(rgb.b, rgb.g, rgb.r, 1));
                std::memcpy(picture.Pixels.data() + (size_t(y) * texture.Width + x) * 4, &dib, 4);
            }
        }
        return picture;
    }
#endif
} // namespace Kans
