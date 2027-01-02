#pragma once
#include <chrono>
#include <ostream>
#include "Engines/Hub.h"

namespace Kans::Hub
{
    class CliProgress
    {
    public:
        void Write(std::ostream& output, bool json, const Progress& info)
        {
            auto now = Clock::now();
            if (info.Stage != m_LastStage || now - m_Last >= std::chrono::milliseconds(200))
            {
                m_LastStage = info.Stage;
                m_Last      = now;
                if (json)
                    output << Json {{"stage", info.Stage},
                                    {"file", info.File},
                                    {"bytes", info.Bytes},
                                    {"total", info.Total},
                                    {"bytesPerSecond", info.BytesPerSecond}}
                                  .dump()
                           << '\n';
                else
                    output << info.Stage << " " << info.File << " " << info.Bytes << "/" << info.Total << " "
                           << info.BytesPerSecond << " B/s\n";
            }
        }

    private:
        using Clock = std::chrono::steady_clock;
        std::string       m_LastStage;
        Clock::time_point m_Last = Clock::now();
    };
} // namespace Kans::Hub
