#include "kspch.h"
#include "TextureImporter.h"
#include "Kans3D/Asset/Product/TextureProduct.h"
#include "Kans3D/Asset/Runtime/TextureBlocks.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Asset/Importer/Sprite/SpriteImport.h"
#include "TextureSource.h"

namespace Kans
{
    namespace
    {
        TexturePixelFormat CompressionFormat(TextureCompression compression, const TextureData& texture, int channels)
        {
            if (compression == TextureCompression::Auto)
            {
                if (texture.Usage == TextureUsage::Normal)
                    return TexturePixelFormat::BC5;
                if (texture.Usage == TextureUsage::Data && channels == 1 &&
                    texture.AlphaMode == TextureAlphaMode::Opaque)
                    return TexturePixelFormat::BC4;
                return TexturePixelFormat::BC7;
            }
            switch (compression)
            {
                case TextureCompression::BC1:
                    return TexturePixelFormat::BC1;
                case TextureCompression::BC4:
                    return TexturePixelFormat::BC4;
                case TextureCompression::BC5:
                    return TexturePixelFormat::BC5;
                case TextureCompression::BC3:
                    return TexturePixelFormat::BC3;
                case TextureCompression::BC7:
                    return TexturePixelFormat::BC7;
                default:
                    return texture.Format;
            }
        }
    } // namespace

    uint32_t TextureImporter::GetVersion() const { return TextureProductVersion() + 6; }

    std::variant<ImportInputs, AssetError> TextureImporter::DiscoverInputs(const ImportContext& context) const
    {
        auto parsed = ParseTextureImportSettings(context.Settings);
        if (auto* issue = std::get_if<AssetError>(&parsed))
            return *issue;
        ImportInputs inputs;
        if (std::get<TextureImportSettings>(parsed).Sprites.Mode != SpriteMode::None)
            DiscoverSpriteMaps(context.SourceFile, inputs);
        return inputs;
    }

    std::string TextureImporter::GetEnvironmentFingerprint() const
    {
        return TextureCompressionEnabled() ? "" : "texture-compression=0";
    }

    std::variant<SourceInventory, AssetError> TextureImporter::Inspect(const ImportContext& context) const
    {
        return InspectTextureSource(context.SourceFile);
    }

    std::variant<ImportResult, AssetError> TextureImporter::Import(const ImportContext& context) const
    {
        if (!context.SourceID.IsValid() || !context.SourceFile.is_absolute() || !context.StagingDirectory.is_absolute())
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid Texture import context"};
        auto settings = ParseTextureImportSettings(context.Settings);
        if (const auto* error = std::get_if<AssetError>(&settings))
            return *error;
        auto allocated = AllocateLocalIDs(context.PreviousLocalIDs, {"texture:root"});
        if (const auto* error = std::get_if<AssetError>(&allocated))
            return *error;
        ImportResult result;
        result.LocalIDs      = std::get<LocalIDMap>(std::move(allocated));
        const uint64_t local = result.LocalIDs.at("texture:root");
        result.Products.push_back({local, AssetType::Texture, std::to_string(local) + ".ktex", {}});
        std::error_code error;
        const auto      status = std::filesystem::symlink_status(context.StagingDirectory, error);
        if (error || !std::filesystem::is_directory(status) || std::filesystem::is_symlink(status) ||
            !std::filesystem::is_empty(context.StagingDirectory, error) || error)
            return AssetError {AssetErrorCode::InvalidArgument, "Texture staging must be an empty exclusive directory"};
        const auto& configuration = std::get<TextureImportSettings>(settings);
        int         channels      = 0;
        auto        parsed        = ParseTextureSource(context.SourceFile, configuration, &result.Warnings, &channels);
        if (auto* picture = std::get_if<TextureData>(&parsed);
            picture && (configuration.Sprites.Mode != SpriteMode::None || !context.SpriteRecords.empty()))
        {
            auto sprites = ImportSprites(context, *picture, configuration.Sprites, result);
            if (auto* failure = std::get_if<AssetError>(&sprites))
                return *failure;
        }
        auto encoded = BuildTextureBytes(std::move(parsed), configuration, channels);
        if (const auto* failure = std::get_if<AssetError>(&encoded))
            return *failure;
        const auto written = WriteProductFile(context.StagingDirectory / result.Products[0].StagedFile,
                                              std::get<std::vector<std::byte>>(encoded));
        if (const auto* failure = std::get_if<AssetError>(&written))
            return *failure;
        return result;
    }

    std::variant<std::vector<std::byte>, AssetError> BuildTextureBytes(std::variant<TextureData, AssetError> parsed,
        const TextureImportSettings& configuration, int channels)
    {
        if (const auto* failure = std::get_if<AssetError>(&parsed))
            return *failure;
        auto& texture = std::get<TextureData>(parsed);
        if (TextureCompressionEnabled() && configuration.Compression != TextureCompression::None)
        {
            if (texture.Kind == TextureKind::Texture2D && texture.Format == TexturePixelFormat::RGBA8)
            {
                const auto format     = CompressionFormat(configuration.Compression, texture, channels);
                const auto compressed = EncodeTextureBlocks(texture, format, configuration.BC7Quality);
                if (const auto* failure = std::get_if<AssetError>(&compressed))
                    return *failure;
            }
            else if (!IsBlockCompressed(texture.Format) && configuration.Compression != TextureCompression::Auto)
                return AssetError {AssetErrorCode::InvalidArgument, "Forced compression requires an 8-bit 2D texture"};
        }
        texture.Readable = configuration.Readable;
        return EncodeTextureProduct(texture);
    }
} // namespace Kans
