#pragma once
#include <charconv>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

namespace Kans::ExportCheck
{
    // File logger format is [date time] [logger] [level] message.
    inline std::string_view LogRecord(const std::string& line)
    {
        auto end = line.find("] [", 1);
        if (end == std::string::npos || line.front() != '[')
            return {};
        end = line.find("] [", end + 3);
        return end == std::string::npos ? std::string_view {} : std::string_view(line).substr(end + 1);
    }
    struct Progress
    {
        using Clock             = std::chrono::steady_clock;
        std::string       Phase = "Opening game";
        Clock::time_point LastProgress {};
        std::streamoff    Offset    = 0;
        uint64_t          Validated = 0;

        bool TimedOut(Clock::duration budget) const
        {
            return LastProgress != Clock::time_point {} && Clock::now() - LastProgress >= budget;
        }

        void Observe(std::string_view record, bool print)
        {
            constexpr std::string_view phase    = " [info] Export phase ";
            constexpr std::string_view progress = " [info] Export progress ";
            if (record == R"( [info] Export ready {"firstFrame":true})")
            {
                Phase = "Play";
                if (LastProgress == Clock::time_point {})
                    LastProgress = Clock::now();
            }
            else if (record.find(phase) == 0)
                Phase = record.substr(phase.size());
            else if (record.find(progress) == 0)
            {
                const auto detail = record.substr(progress.size());
                // The final frame can be followed by minutes of cold driver compilation.
                // Only a strictly increasing completion count proves the player is advancing.
                constexpr std::string_view validation = "Checking pipelines ";
                if (LastProgress != Clock::time_point {} && detail.find(validation) == 0)
                {
                    uint64_t   count  = 0;
                    const auto end    = detail.data() + detail.size();
                    auto       parsed = std::from_chars(detail.data() + validation.size(), end, count);
                    if (parsed.ec == std::errc {} && parsed.ptr == end && count > Validated)
                    {
                        Validated    = count;
                        LastProgress = Clock::now();
                    }
                }
                if (print)
                    std::cerr << detail << std::endl;
                return;
            }
            else if (record == " [info] Preparing graphics" || record == " [info] Loading scene")
                Phase = record.substr(8);
            else
                return;
            if (print)
                std::cerr << Phase << std::endl;
        }

        void Poll(const std::filesystem::path& path, bool print = true)
        {
            std::ifstream input(path, std::ios::binary);
            input.seekg(Offset);
            for (std::string line; std::getline(input, line) && !input.eof();)
            {
                Offset = input.tellg();
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                Observe(LogRecord(line), print);
            }
        }
    };
} // namespace Kans::ExportCheck
