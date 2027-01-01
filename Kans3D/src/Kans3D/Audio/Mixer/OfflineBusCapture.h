#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <cstddef>
#include <cstdint>

namespace Kans
{
    // Active on the thread pulling offline audio only. The device callback never calls the observer.
    struct OfflineBusCapture
    {
        virtual ~OfflineBusCapture() = default;
        static KANS_API double ChannelWeight(uint8_t speaker);
        virtual void  Samples(size_t bus, const float* data, uint32_t frames, uint32_t channels) noexcept = 0;
        static KANS_API OfflineBusCapture*& Active();
    };
} // namespace Kans
