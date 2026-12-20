#include "kspch.h"
#include "TextureImportSettings.h"
#include <charconv>
#include <cstdlib>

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
            if (key == "max_size")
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
            else if (key == "generate_mips" || key == "flip_y" || key == "normal_flip_y")
            {
                if (value != "true" && value != "false")
                    return AssetError {AssetErrorCode::InvalidArgument, "Invalid Texture boolean: " + key};
                const bool enabled = value == "true";
                if (key == "generate_mips")
                    result.GenerateMips = enabled;
                else if (key == "flip_y")
                    result.FlipY = enabled;
                else
                    result.NormalFlipY = enabled;
            }
            else
                return AssetError {AssetErrorCode::InvalidArgument, "Unknown Texture import setting: " + key};
        }
        if (const auto validated = ValidateTextureImportSettings(result); std::holds_alternative<AssetError>(validated))
            return std::get<AssetError>(validated);
        return result;
    }
} // namespace Kans
