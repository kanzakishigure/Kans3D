#include "kspch.h"
#include "TextureImportSettings.h"
#include <charconv>
#include <cstdlib>
#include "Kans3D/Asset/Importer/Sprite/SpriteImport.h"

namespace Kans
{
    bool TextureCompressionEnabled()
    {
        const char* setting = std::getenv("KANS_TEXTURE_COMPRESSION");
        return !setting || std::string_view(setting) != "0";
    }

    std::variant<std::monostate, AssetError> ValidateTextureImportSettings(const TextureImportSettings& settings)
    {
        if (settings.MaxSize > 16384 || settings.Filter > TextureFilter::Nearest ||
            settings.Wrap > TextureWrap::Mirror || settings.Usage > TextureUsage::Normal ||
            settings.Compression > TextureCompression::BC7 || settings.BC7Quality > 4 ||
            (settings.ColorSpace && *settings.ColorSpace > TextureColorSpace::SRGB) ||
            (settings.AlphaMode && *settings.AlphaMode > TextureAlphaMode::Premultiplied))
            return AssetError {AssetErrorCode::InvalidArgument, "Unknown Texture import setting enum"};
        if ((settings.ColorSpace == TextureColorSpace::SRGB && settings.Usage != TextureUsage::Color) ||
            (settings.AlphaMode == TextureAlphaMode::Premultiplied && settings.Usage != TextureUsage::Color) ||
            (settings.NormalFlipY && settings.Usage != TextureUsage::Normal))
            return AssetError {AssetErrorCode::InvalidArgument,
                               "Incompatible Texture usage/color/alpha/normal settings"};
        return std::monostate {};
    }

    std::variant<TextureImportSettings, AssetError>
    ParseTextureImportSettings(const std::map<std::string, std::string>& values)
    {
        TextureImportSettings result;
        for (const auto& [key, value] : values)
        {
            if (key.rfind("sprite_edit.", 0) == 0)
            {
                if (value.empty()) // Empty pattern defaults leave the imported rectangle unchanged.
                    continue;
                auto  records = ReadSpriteRecords(value);
                auto* rows    = std::get_if<std::vector<SpriteRegion>>(&records);
                if (!rows || rows->size() != 1 || key != "sprite_edit." + std::to_string(rows->front().Local))
                    return AssetError {AssetErrorCode::InvalidArgument, "Invalid sprite setting: " + key};
            }
            else if (key == "sprites")
            {
                if (value == "none")
                    result.Sprites.Mode = SpriteMode::None;
                else if (value == "one")
                    result.Sprites.Mode = SpriteMode::One;
                else if (value == "several")
                    result.Sprites.Mode = SpriteMode::Several;
                else
                    return AssetError {AssetErrorCode::InvalidArgument, "Invalid sprite mode: " + value};
            }
            else if (key == "sprite_cut")
            {
                if (value == "cell")
                    result.Sprites.Cut = SpriteCut::Cell;
                else if (value == "count")
                    result.Sprites.Cut = SpriteCut::Count;
                else if (value == "automatic")
                    result.Sprites.Cut = SpriteCut::Automatic;
                else if (value == "manual")
                    result.Sprites.Cut = SpriteCut::Manual;
                else
                    return AssetError {AssetErrorCode::InvalidArgument, "Invalid sprite cut: " + value};
            }
            else if (key == "max_size")
            {
                auto parsed = std::from_chars(value.data(), value.data() + value.size(), result.MaxSize);
                if (parsed.ec != std::errc {} || parsed.ptr != value.data() + value.size())
                    return AssetError {AssetErrorCode::InvalidArgument, "Invalid Texture max_size: " + value};
            }
            else if (key == "compression")
            {
                constexpr std::string_view choices[] = {"auto", "none", "bc1", "bc4", "bc5", "bc3", "bc7"};
                const auto                 choice    = std::find(std::begin(choices), std::end(choices), value);
                if (choice == std::end(choices))
                    return AssetError {AssetErrorCode::InvalidArgument, "Invalid Texture compression: " + value};
                result.Compression = TextureCompression(choice - std::begin(choices));
            }
            else if (key == "bc7_quality")
            {
                auto parsed = std::from_chars(value.data(), value.data() + value.size(), result.BC7Quality);
                if (parsed.ec != std::errc {} || parsed.ptr != value.data() + value.size())
                    return AssetError {AssetErrorCode::InvalidArgument, "Invalid Texture BC7 quality: " + value};
            }
            else if (key == "filter")
            {
                if (value == "linear")
                    result.Filter = TextureFilter::Linear;
                else if (value == "nearest")
                    result.Filter = TextureFilter::Nearest;
                else
                    return AssetError {AssetErrorCode::InvalidArgument, "Invalid Texture filter: " + value};
            }
            else if (key == "wrap")
            {
                if (value == "repeat")
                    result.Wrap = TextureWrap::Repeat;
                else if (value == "clamp")
                    result.Wrap = TextureWrap::Clamp;
                else if (value == "mirror")
                    result.Wrap = TextureWrap::Mirror;
                else
                    return AssetError {AssetErrorCode::InvalidArgument, "Invalid Texture wrap: " + value};
            }
            else if (key == "usage")
            {
                if (value == "color")
                    result.Usage = TextureUsage::Color;
                else if (value == "data")
                    result.Usage = TextureUsage::Data;
                else if (value == "normal")
                    result.Usage = TextureUsage::Normal;
                else
                    return AssetError {AssetErrorCode::InvalidArgument, "Invalid Texture usage: " + value};
            }
            else if (key == "color_space")
            {
                if (value == "auto")
                    result.ColorSpace.reset();
                else if (value == "linear")
                    result.ColorSpace = TextureColorSpace::Linear;
                else if (value == "srgb")
                    result.ColorSpace = TextureColorSpace::SRGB;
                else
                    return AssetError {AssetErrorCode::InvalidArgument, "Invalid Texture color_space: " + value};
            }
            else if (key == "alpha_mode")
            {
                if (value == "auto")
                    result.AlphaMode.reset();
                else if (value == "opaque")
                    result.AlphaMode = TextureAlphaMode::Opaque;
                else if (value == "straight")
                    result.AlphaMode = TextureAlphaMode::Straight;
                else if (value == "premultiplied")
                    result.AlphaMode = TextureAlphaMode::Premultiplied;
                else
                    return AssetError {AssetErrorCode::InvalidArgument, "Invalid Texture alpha_mode: " + value};
            }
            else if (key == "readable" || key == "generate_mips" || key == "flip_y" || key == "normal_flip_y")
            {
                if (value != "true" && value != "false")
                    return AssetError {AssetErrorCode::InvalidArgument, "Invalid Texture boolean: " + key};
                const bool enabled = value == "true";
                if (key == "readable")
                    result.Readable = enabled;
                else if (key == "generate_mips")
                    result.GenerateMips = enabled;
                else if (key == "flip_y")
                    result.FlipY = enabled;
                else
                    result.NormalFlipY = enabled;
            }
            else
            {
                auto number = [&value = value](auto& target, bool positive) {
                    auto parsed = std::from_chars(value.data(), value.data() + value.size(), target);
                    return parsed.ec == std::errc {} && parsed.ptr == value.data() + value.size() &&
                           std::isfinite(double(target)) && (!positive || target > 0);
                };
                bool valid = false;
                if (key == "sprite_width")
                    valid = number(result.Sprites.Width, true);
                else if (key == "sprite_height")
                    valid = number(result.Sprites.Height, true);
                else if (key == "sprite_columns")
                    valid = number(result.Sprites.Columns, true);
                else if (key == "sprite_rows")
                    valid = number(result.Sprites.Rows, true);
                else if (key == "sprite_offset_x")
                    valid = number(result.Sprites.OffsetX, false);
                else if (key == "sprite_offset_y")
                    valid = number(result.Sprites.OffsetY, false);
                else if (key == "sprite_spacing_x")
                    valid = number(result.Sprites.SpacingX, false);
                else if (key == "sprite_spacing_y")
                    valid = number(result.Sprites.SpacingY, false);
                else if (key == "sprite_pixels_per_unit")
                    valid = number(result.Sprites.PixelsPerUnit, true);
                else
                    return AssetError {AssetErrorCode::InvalidArgument, "Unknown Texture import setting: " + key};
                if (!valid)
                    return AssetError {AssetErrorCode::InvalidArgument, "Invalid " + key + ": " + value};
            }
        }
        if (const auto validated = ValidateTextureImportSettings(result); std::holds_alternative<AssetError>(validated))
            return std::get<AssetError>(validated);
        return result;
    }
} // namespace Kans
