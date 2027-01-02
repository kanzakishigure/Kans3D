#pragma once
#include <cstdint>
#include <string_view>
#include "Api.h"

namespace Kans
{
    // EnTT caches the index per type. Assign it by name across all modules, even after unload.
    KANS_API uint32_t ComponentTypeIndex(std::string_view name);
} // namespace Kans
