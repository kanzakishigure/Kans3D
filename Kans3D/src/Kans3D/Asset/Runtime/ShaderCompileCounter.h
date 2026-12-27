#pragma once
#include <atomic>
#include <cstdint>

namespace Kans
{
    inline std::atomic<uint64_t> ShaderCompilerCalls {0};
} // namespace Kans
