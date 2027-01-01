#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <chrono>
#include <future>
#include <map>
#include <optional>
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
            Path                             File, Assembly, Core, Record, Assets;
            std::optional<std::vector<Path>> KnownAssets;
        };
        struct Hooks
        {
            std::function<std::future<Result>(Cancellation&)>  Build;
            std::function<std::string()>                       Load;
            std::function<void(const Result&)>                 Report;
            std::function<Time()>                              Now       = std::chrono::steady_clock::now;
            std::function<std::future<Inputs>(const Project&)> StartScan = [](const Project& project) {
                return std::async(std::launch::async, ScriptSession::Scan, project);
            };
            std::function<bool()>       Paused = [] { return false; };
            std::function<void(size_t)> Dropped;
            std::function<uint64_t()>   AssetGeneration = [] { return uint64_t(0); };
        };
        void AfterLoad(std::function<bool()> attach) { m_Pending.push_back(std::move(attach)); }
        void OnAssemblyLoaded() { m_AttachReady = !m_Pending.empty(); }
        ~ScriptSession() { Close(); }
        KANS_EDITOR_API void Open(Project project, Hooks hooks, bool automatic = true, bool capture = false);
        KANS_EDITOR_API void Close();
        KANS_EDITOR_API void Rebuild();
        // True when a pending Play request can start on this frame.
        KANS_EDITOR_API bool            Tick(bool playing, bool automatic);
        KANS_EDITOR_API bool            RequestPlay();
        bool                            Enabled() const { return m_Enabled; }
        bool                            WaitingForPlay() const { return m_Wait; }
        bool                            Building() const { return m_Work.valid(); }
        KANS_EDITOR_API std::string     Status() const;
        std::string                     FirstError;
        static KANS_EDITOR_API Inputs   Scan(const Project& project);
        static bool                     Outdated(const Project& project, const Inputs& inputs);
        static KANS_EDITOR_API bool     Launch(const std::string&                                   editor,
                                               const std::string&                                   custom,
                                               const Path&                                          file,
                                               int                                                  line,
                                               int                                                  column,
                                               const Path&                                          root,
                                               const std::function<bool(std::vector<std::string>)>& launcher);
        static KANS_EDITOR_API std::vector<std::string> Command(const std::string& editor,
                                                                const std::string& custom,
                                                                const Path&        file,
                                                                int                line,
                                                                int                column,
                                                                const Path&        root);

    private:
        std::vector<std::function<bool()>> m_Pending;
        void                               Load();
        bool                               CollectScan(Time now);
        Project                            m_Project;
        Hooks                              m_Hooks;
        Inputs                             m_Inputs;
        std::unique_ptr<Cancellation>      m_Cancel;
        std::future<Result>                m_Work;
        std::future<Inputs>                m_Scan;
        bool                               m_FinalScan = false;
        Time                               m_NextScan {}, m_Due {};
        bool     m_Enabled = false, m_Auto = false, m_Dirty = false, m_Wait = false, m_Reload = false;
        bool     m_AttachReady = false, m_DebugWait = false;
        uint64_t m_AssetGeneration = 0;
        void     RememberAssets(const Inputs& inputs);
        unsigned m_Errors = 0;
    };
} // namespace Kans
