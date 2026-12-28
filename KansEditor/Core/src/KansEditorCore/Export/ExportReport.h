#pragma once
#ifdef _WIN32
#include <chrono>
#include "ExportService.h"
namespace Kans
{
    class ExportReport
    {
        using Clock                                           = std::chrono::steady_clock;
        Clock::time_point                             m_Start = Clock::now(), m_Last = m_Start;
        std::string                                   m_Phase;
        std::map<std::string, uint64_t>               m_Times;
        std::vector<std::pair<std::string, uint64_t>> m_Rows;
        uint64_t                                      m_Content = 0;

    public:
        nlohmann::json           Data;
        std::vector<std::string> Errors;
        std::vector<std::string> WarningStages;
        void                     Scripts(const PublishedScripts& scripts, ExportResult& result);
        void                     Phase(const std::string& name);
        void                     Stored(const std::string& name, uint64_t size);
        void                     Installed(const std::map<std::string, uint64_t>& files);
        void                     Finish(ExportResult& result);
    };
} // namespace Kans
#endif
