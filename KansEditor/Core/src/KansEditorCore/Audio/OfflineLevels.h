#pragma once
#include <nlohmann/json.hpp>
#include "Kans3D/Audio/AudioEngine.h"
#include "Kans3D/Audio/Mixer/OfflineBusCapture.h"

namespace Kans
{
    class OfflineLevels final : public OfflineBusCapture
    {
    public:
        explicit OfflineLevels(const AudioEngine&);
        uint64_t       Render(AudioEngine&, float*, uint64_t frames);
        nlohmann::json Report() const;

    private:
        struct Filter
        {
            double B0 = 1, B1 = 0, B2 = 0, A1 = 0, A2 = 0, State1 = 0, State2 = 0;
            double Process(double sample);
        };
        struct Channel
        {
            Filter Shelf, HighPass;
            double Weight = 1;
        };
        struct Meter
        {
            std::string          Name;
            std::vector<Channel> Channels;
            std::vector<double>  Energy;
            uint64_t             Frames = 0;
            double               Peak = 0, Squares = 0;
        };
        void               Samples(size_t, const float*, uint32_t, uint32_t) noexcept override;
        std::vector<Meter> m_Buses;
        uint32_t           m_Hop;
        bool               m_Changed = false;
    };
} // namespace Kans
