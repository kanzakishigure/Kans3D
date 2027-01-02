#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Fog.h"

namespace Kans
{
    class ViewTarget;
    KANS_API bool         PathOmitsBeams(const ViewTarget& target);
    std::vector<uint32_t> SelectVisibleSpotBeams(const RenderFrame& frame);
}
