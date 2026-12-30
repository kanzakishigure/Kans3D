#pragma once
#include <array>
#include <cstdint>
#include <string>
namespace Kans
{
    // Slot numbers are persistent. Display order is independent of mask bits.
    struct RenderLayerSettings
    {
        std::array<std::string, 32> Names {"Default"};
        std::array<unsigned, 32>    Order {};
        RenderLayerSettings()
        {
            for (unsigned i = 0; i < Order.size(); ++i)
                Order[i] = i;
        }
        uint32_t Find(const std::string& name) const
        {
            if (!name.empty())
                for (unsigned i = 0; i < Names.size(); ++i)
                    if (Names[i] == name)
                        return 1u << i;
            return 0;
        }
        uint32_t Known() const
        {
            uint32_t result = 0;
            for (unsigned i = 0; i < Names.size(); ++i)
                if (!Names[i].empty())
                    result |= 1u << i;
            return result;
        }
    };
} // namespace Kans
