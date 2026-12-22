#pragma once
#include <chrono>
#include <future>
#include <map>
#include "Kans3D/Script/ScriptBuild.h"
namespace Kans
{
    class ScriptSession
    {
    public:
        using Path         = std::filesystem::path;
        using Time         = std::chrono::steady_clock::time_point;
        using Inputs       = std::map<Path, std::filesystem::file_time_type>;
        using Result       = ScriptBuild::Result;
        using Cancellation = ScriptBuild::Cancellation;
        struct Project
        {
            Path File, Assembly, Core, Record;
        };
        struct Hooks
        {
            std::function<std::future<Result>(Cancellation&)> Build;
            std::function<std::string()>                      Load;
            std::function<void(const Result&)>                Report;
            std::function<Time()>                             Now = std::chrono::steady_clock::now;
            std::function<std::future<Inputs>(const Project&)> StartScan = [](const Project& project) {
                return std::async(std::launch::async, ScriptSession::Scan, project);
            };
        };
        ~ScriptSession() { Close(); }
        void                            Open(Project project, Hooks hooks, bool automatic = true, bool capture = false);
        void                            Close();
        void                            Rebuild();
        // True when a pending Play request can start on this frame.
        bool                            Tick(bool playing, bool automatic);
        bool                            RequestPlay();
        bool                            Enabled() const { return m_Enabled; }
        bool                            WaitingForPlay() const { return m_Wait; }
        bool                            Building() const { return m_Work.valid(); }
        std::string                     Status() const;
        std::string                     FirstError;
        static Inputs                   Scan(const Project& project);
        static bool                     Outdated(const Project& project, const Inputs& inputs);
        static std::vector<std::string> Command(const std::string& editor,
                                                const std::string& custom,
                                                const Path&        file,
                                                int                line,
                                                int                column,
                                                const Path&        root);

    private:
        void                          Load();
        bool                          CollectScan(Time now);
        Project                       m_Project;
        Hooks                         m_Hooks;
        Inputs                        m_Inputs;
        std::unique_ptr<Cancellation> m_Cancel;
        std::future<Result>           m_Work;
        std::future<Inputs>           m_Scan;
        bool                          m_FinalScan = false;
        Time                          m_NextScan {}, m_Due {};
        bool     m_Enabled = false, m_Auto = false, m_Dirty = false, m_Wait = false, m_Reload = false;
        unsigned m_Errors = 0;
    };
} // namespace Kans
