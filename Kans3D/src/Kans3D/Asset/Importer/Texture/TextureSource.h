#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <filesystem>
#include "Kans3D/Asset/Importer/Model/SourceInventory.h"
#include "TextureImportSettings.h"

namespace Kans
{
    [[nodiscard]] std::variant<SourceInventory, AssetError> InspectTextureSource(const std::filesystem::path& file);
    KANS_API std::variant<TextureData, AssetError>   ParseTextureBytes(const std::filesystem::path&  file,
                                                                       const std::vector<std::byte>& owned,
                                                                       const TextureImportSettings&  settings,
                                                                       std::vector<std::string>*     warnings = nullptr,
                                                                       int* sourceChannels = nullptr);
    std::variant<std::vector<std::byte>, AssetError> BuildTextureBytes(std::variant<TextureData, AssetError> parsed,
        const TextureImportSettings& configuration, int channels);
    [[nodiscard]] KANS_API                           std::variant<std::vector<std::byte>, AssetError>
                                                     ReadTextureSourceBytes(const std::filesystem::path& file);
    // Owned CPU decoding. Never modifies the legacy renderer's stb configuration.
    [[nodiscard]] KANS_API std::variant<TextureData, AssetError>
                           ParseTextureSource(const std::filesystem::path& file,
                                              const TextureImportSettings& settings       = {},
                                              std::vector<std::string>*    warnings       = nullptr,
                                              int*                         sourceChannels = nullptr);
} // namespace Kans
