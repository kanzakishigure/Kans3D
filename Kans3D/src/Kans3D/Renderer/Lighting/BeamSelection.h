#pragma once
#include "Fog.h"

namespace Kans
{
    class ViewTarget;
    bool                  PathOmitsBeams(const ViewTarget& target);
    std::vector<uint32_t> SelectVisibleSpotBeams(const RenderFrame& frame);
}
