#pragma once

#include "Kans3D/Renderer/Resource/RenderAssetCache.h"

namespace Kans
{
    float   ProjectedMeshScreenSize(const Bounds&, const glm::mat4& viewProjection, float scale);
    uint8_t SelectMeshLod(const GpuMesh&, float size, uint8_t previous, uint32_t section);
} // namespace Kans
