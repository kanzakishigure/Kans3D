#pragma once
#include <cstddef>
#include <cstdint>

namespace Kans
{
    // Active on the thread pulling offline audio only. The device callback never calls the observer.
    struct OfflineBusCapture
    {
        virtual ~OfflineBusCapture() = default;
        static double ChannelWeight(uint8_t speaker);
        virtual void  Samples(size_t bus, const float* data, uint32_t frames, uint32_t channels) noexcept = 0;
        inline static thread_local OfflineBusCapture* Active                                              = nullptr;
    };
} // namespace Kans
