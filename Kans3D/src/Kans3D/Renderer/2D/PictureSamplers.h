#pragma once
#include "Kans3D/RHI/RHI.h"
#include <tuple>

namespace Kans
{
    class PictureSamplers
    {
        using Description = RenderHardware::SamplerDesc;
        using Handle = RenderHardware::Handle<RenderHardware::Sampler>;
        std::vector<std::pair<Description, Handle>> m_Items;

        static auto Key(const Description& d)
        {
            return std::tie(d.Min, d.Mag, d.Mip, d.U, d.V, d.W, d.MinLod, d.MaxLod, d.CompareEnabled, d.Compare, d.MipLodBias);
        }

    public:
        Handle Get(RenderHardware::Device& device, const Description& description)
        {
            for (const auto& item : m_Items)
                if (Key(item.first) == Key(description))
                    return item.second;
            return m_Items.emplace_back(description, device.CreateSampler(description)).second;
        }
        size_t Count() const { return m_Items.size(); }
    };
}
