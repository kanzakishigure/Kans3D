#include "OfflineLevels.h"
#include <cmath>
#include <stdexcept>

namespace Kans
{
    double OfflineLevels::Filter::Process(double sample)
    {
        double out = B0 * sample + State1;
        State1     = B1 * sample - A1 * out + State2;
        State2     = B2 * sample - A2 * out;
        return out;
    }

    OfflineLevels::OfflineLevels(const AudioEngine& engine) : m_Hop(engine.GetSampleRate() / 10)
    {
        const auto format = engine.GetOutputFormat();
        // BS.1770 K weighting. Derive the shelf and high-pass for the actual output rate.
        auto filter = [&](double frequency, double q, double gain, double middle, bool shelf) {
            const double k = std::tan(3.141592653589793 * frequency / engine.GetSampleRate());
            const double a = 1 + k / q + k * k;
            Filter       f;
            f.A1 = 2 * (k * k - 1) / a;
            f.A2 = (1 - k / q + k * k) / a;
            f.B0 = shelf ? (gain + middle * k / q + k * k) / a : 1;
            f.B1 = shelf ? 2 * (k * k - gain) / a : -2;
            f.B2 = shelf ? (gain - middle * k / q + k * k) / a : 1;
            return f;
        };
        const auto gain = std::pow(10., 3.999843853973347 / 20);
        for (const auto& bus : engine.GetBuses())
        {
            Meter meter;
            meter.Name = bus.Name;
            for (uint32_t i = 0; i < format.Channels; ++i)
            {
                Channel c;
                c.Shelf = filter(1681.974450955533, .7071752369554196, gain, std::pow(gain, .4996667741545416), true);
                c.HighPass = filter(38.13547087602444, .5003270373238773, 1, 1, false);
                c.Weight   = ChannelWeight(format.ChannelMap[i]);
                meter.Channels.push_back(c);
            }
            m_Buses.push_back(std::move(meter));
        }
    }

    uint64_t OfflineLevels::Render(AudioEngine& engine, float* output, uint64_t count)
    {
        for (auto& bus : m_Buses)
            bus.Energy.resize((bus.Frames + count + m_Hop - 1) / m_Hop);
        struct Restore
        {
            OfflineBusCapture* Previous = Active();
            ~Restore() { OfflineBusCapture::Active() = Previous; }
        } restore;
        Active()     = this;
        auto written = engine.Render(output, count);
        if (m_Changed)
            throw std::runtime_error("Audio bus layout changed during export");
        return written;
    }
    void OfflineLevels::Samples(size_t index, const float* data, uint32_t frames, uint32_t channels) noexcept
    {
        if (index >= m_Buses.size() || channels != m_Buses[index].Channels.size() ||
            m_Buses[index].Frames + frames > m_Buses[index].Energy.size() * m_Hop)
        {
            m_Changed = true;
            return;
        }
        auto& meter = m_Buses[index];
        for (uint32_t i = 0; i < frames; ++i, ++meter.Frames)
        {
            double energy = 0;
            for (auto& channel : meter.Channels)
            {
                const double sample = *data++;
                meter.Peak          = std::max(meter.Peak, std::abs(sample));
                meter.Squares += sample * sample;
                const double weighted = channel.HighPass.Process(channel.Shelf.Process(sample));
                energy += channel.Weight * weighted * weighted;
            }
            meter.Energy[meter.Frames / m_Hop] += energy;
        }
    }

    nlohmann::json OfflineLevels::Report() const
    {
        using J  = nlohmann::json;
        J report = J::object();
        for (const auto& meter : m_Buses)
        {
            std::vector<double> blocks;
            // 400 ms blocks with 75% overlap. Pad short exports with silence.
            for (size_t i = 3; i < meter.Frames / m_Hop; ++i)
                blocks.push_back((meter.Energy[i] + meter.Energy[i - 1] + meter.Energy[i - 2] + meter.Energy[i - 3]) /
                                 (4 * m_Hop));
            if (blocks.empty())
            {
                double sum = 0;
                for (double energy : meter.Energy)
                    sum += energy;
                blocks.push_back(sum / (4 * m_Hop));
            }
            auto mean = [&](double gate) {
                size_t count = 0;
                double total = 0;
                for (double block : blocks)
                    if (block > gate)
                        ++count, total += block;
                return count ? total / count : 0.;
            };
            const double absolute = std::pow(10., (-70 + .691) / 10);
            const double gated    = mean(std::max(absolute, .1 * mean(absolute)));
            const auto   rms   = meter.Frames ? std::sqrt(meter.Squares / (meter.Frames * meter.Channels.size())) : 0.;
            report[meter.Name] = {{"peak", meter.Peak},
                                  {"rms", rms},
                                  {"peakDbFS", meter.Peak > 0 ? J(20 * std::log10(meter.Peak)) : J(nullptr)},
                                  {"lufs", gated > 0 ? J(-.691 + 10 * std::log10(gated)) : J(nullptr)}};
        }
        return report;
    }
} // namespace Kans
