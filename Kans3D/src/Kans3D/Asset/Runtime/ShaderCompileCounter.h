#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <atomic>
#include <cstdint>

namespace Kans
{
    extern KANS_API std::atomic<uint64_t> ShaderCompilerCalls;
} // namespace Kans
