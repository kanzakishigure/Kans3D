#pragma once

#include <cstdint>

namespace Kans
{
    struct TextureStreamingSettings
    {
        uint32_t PoolMiB   = 0;
        uint32_t UploadKiB = 4096;
    };

    struct TextureStreamingStats
    {
        uint64_t ResidentBytes = 0, PendingBytes = 0, RetiringBytes = 0, BudgetBytes = 0, UploadedBytes = 0;
        uint32_t PendingUploads = 0, EvictionsPerSecond = 0;
        uint32_t TextureCount = 0, EstimatedSampledMips = 0, TotalMips = 0;
        double   UploadMilliseconds = 0;
    };
} // namespace Kans
