#pragma once
#include "Kans3D/Asset/Runtime/MaterialShaderInterface.h"
#include "Kans3D/RHI/RHI.h"

namespace Kans
{
    // Group zero uses one dynamic offset per buffer, in layout slot order.
    inline void MaterialOffsets(const RenderHardware::BindGroupLayoutDesc& layout,
                                size_t frame, size_t object, std::vector<uint32_t>& offsets)
    {
        using RenderHardware::BindingType;
        offsets.clear();
        if (layout.Group != EngineDescriptorSet || frame > UINT32_MAX || object > UINT32_MAX)
            throw std::invalid_argument("Invalid material engine group or dynamic offset");
        for (const auto& entry : layout.Entries)
        {
            if (entry.Type == BindingType::UniformBuffer)
                offsets.push_back(entry.Slot == uint32_t(EngineBinding::Frame) ? uint32_t(frame) :
                                  entry.Slot == uint32_t(EngineBinding::Object) ? uint32_t(object) : 0u);
            else if (entry.Type == BindingType::ReadOnlyStorageBuffer || entry.Type == BindingType::StorageBuffer)
                offsets.push_back(0);
        }
    }
}
