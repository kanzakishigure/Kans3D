#pragma once
#include "Kans3D/Core/Base/Api.h"

#include <cstddef>
#include <variant>
#include "Kans3D/Asset/AssetError.h"
#include "Kans3D/Asset/Runtime/MeshData.h"

namespace Kans
{
    inline constexpr uint32_t MeshProductVersion = 11;

    struct MeshProductMaterialRange
    {
        size_t Begin = 0, End = 0;
    };

    struct MeshProductAlias
    {
        AssetID                       Geometry;
        std::vector<MeshMaterialSlot> MaterialSlots;
    };

    [[nodiscard]] KANS_API std::variant<std::vector<std::byte>, AssetError>
                           EncodeMeshProduct(const MeshData& mesh, MeshProductMaterialRange* materials = nullptr);
    [[nodiscard]] KANS_API std::variant<MeshData, AssetError> DecodeMeshProduct(const std::byte* bytes, size_t size);
    [[nodiscard]] std::vector<std::byte>             EncodeMeshProductAlias(AssetID                              geometry,
                                                                            const std::vector<MeshMaterialSlot>& slots);
    [[nodiscard]] bool                               IsMeshProductAlias(const std::byte* bytes, size_t size);
    [[nodiscard]] std::variant<MeshProductAlias, AssetError> DecodeMeshProductAlias(const std::byte* bytes,
                                                                                    size_t           size);
} // namespace Kans
