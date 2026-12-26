#pragma once
#include "Kans3D/RHI/RHI.h"
#include <vector>

namespace Kans
{
    // Several views can submit work before the device advances its serial.
    template<class Slot>
    size_t AcquireFrameUpload(RenderHardware::Device& device, std::vector<Slot>& slots)
    {
        const auto [serial, completed] = device.GetFrameSerials();
        size_t index = 0;
        while (index < slots.size() && slots[index].Serial > completed)
            ++index;
        if (index == slots.size())
            slots.emplace_back();
        slots[index].Serial = serial;
        return index;
    }
}
