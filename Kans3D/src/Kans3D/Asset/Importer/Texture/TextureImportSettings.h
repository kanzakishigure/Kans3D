#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <map>
#include <optional>
#include <string>
#include "Kans3D/Asset/Runtime/TextureData.h"

namespace Kans
{
    enum class TextureCompression
    {
        Auto,
        None,
        BC1,
        BC4,
        BC5,
        BC3,
        BC7
    };
    bool TextureCompressionEnabled();

    enum class SpriteMode
    {
        None,
        One,
        Several
    };
    enum class SpriteCut
    {
        Cell,
        Count,
        Automatic,
        Manual
    };
    struct SpriteSettings
    {
        SpriteMode Mode  = SpriteMode::None;
        SpriteCut  Cut   = SpriteCut::Cell;
        uint32_t   Width = 32, Height = 32, Columns = 1, Rows = 1;
        uint32_t   OffsetX = 0, OffsetY = 0, SpacingX = 0, SpacingY = 0;
        float      PixelsPerUnit = 100;
    };

    struct TextureImportSettings
    {
        // Qualified: Kans::RenderHardware also declares TextureUsage (MSVC C2872 in some translation units).
        ::Kans::TextureUsage             Usage = ::Kans::TextureUsage::Color;
        std::optional<TextureColorSpace> ColorSpace;
        std::optional<TextureAlphaMode>  AlphaMode;
        uint32_t                         MaxSize      = 0;
        TextureFilter                    Filter       = TextureFilter::Linear;
        TextureWrap                      Wrap         = TextureWrap::Repeat;
        bool                             GenerateMips = true;
        bool                             FlipY        = false;
        bool                             NormalFlipY  = false;
        TextureCompression               Compression  = TextureCompression::Auto;
        uint32_t                         BC7Quality   = 0;
        SpriteSettings                   Sprites;
        bool                             Readable = false;
    };

    [[nodiscard]] KANS_API std::variant<TextureImportSettings, AssetError>
                           ParseTextureImportSettings(const std::map<std::string, std::string>& values);
    [[nodiscard]] std::variant<std::monostate, AssetError>
    ValidateTextureImportSettings(const TextureImportSettings& settings);
} // namespace Kans
