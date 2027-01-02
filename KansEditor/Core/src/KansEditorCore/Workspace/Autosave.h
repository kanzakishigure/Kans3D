#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <string>
#include <vector>

namespace Kans
{
    // Capture owns the values. Only Encode runs on the writer thread.
    struct AutosaveSource
    {
        std::filesystem::path        File;
        std::string                  Kind;
        std::function<std::string()> Encode;
        size_t                       Depth = 0;
    };
    using AutosaveBatch = std::vector<AutosaveSource>;

    struct AutosaveCopy
    {
        std::filesystem::path File, Path;
        std::string           Kind, Error, Digest, Session;
        int64_t               Time    = 0;
        size_t                Depth   = 0;
        bool                  Changed = false, Missing = false, Selected = true;
        KANS_EDITOR_API std::string Read() const;
    };

    class Autosave
    {
    public:
        using Clock  = std::chrono::steady_clock;
        using Writer = std::function<void(const std::filesystem::path&, const std::string&)>;
        explicit KANS_EDITOR_API Autosave(std::filesystem::path              root,
                                          std::function<Clock::time_point()> now = Clock::now);
        KANS_EDITOR_API ~Autosave();
        KANS_EDITOR_API void      Tick(bool busy, bool force, const std::function<AutosaveBatch()>& capture);
        void                      Wait();
        KANS_EDITOR_API std::vector<AutosaveCopy> List() const;
        KANS_EDITOR_API std::vector<AutosaveCopy> BeginSession();
        KANS_EDITOR_API std::vector<AutosaveCopy> PendingRecovery();
        KANS_EDITOR_API void                      BeginRecovery();
        KANS_EDITOR_API void                      KeepRecovered(const AutosaveCopy& copy);
        KANS_EDITOR_API void                      FinishRecovery();
        KANS_EDITOR_API void                      EndSession();
        KANS_EDITOR_API void      FileMoved(const std::filesystem::path& from, const std::filesystem::path& to);
        KANS_EDITOR_API void      SceneSaved(const std::filesystem::path& file);
        bool                      Interrupted = false;
        Writer                    Write;
        std::function<std::chrono::system_clock::time_point()> Timestamp = std::chrono::system_clock::now;
        bool                                                   Enabled   = true;
        int                                                    Every = 5, Copies = 10;
        std::string                                            Error;
        Clock::time_point                                      LastSaved {};

    private:
        std::filesystem::path              m_Root, m_Folder;
        std::function<Clock::time_point()> m_Now;
        Clock::time_point                  m_Last;
        bool                               m_Pending   = false;
        bool                               m_NeedsMark = false;
        int64_t                            m_LastTime  = 0;
        std::string                        m_Session;
        std::string                        m_PreviousSession;
        std::string                        m_PreviousState;
        bool                               m_Editing = false;
        void                               Mark(const std::string& session, bool recovering);
        struct Result
        {
            std::string Error;
            bool        Saved  = false;
            bool        Marked = false;
        };
        Result Save(AutosaveBatch batch, int copies, const Writer& write);
        struct Change
        {
            std::filesystem::path From, To;
        };
        std::vector<Change> m_Changes;
        void                StartChanges();
        void                Collect();
        Result              UpdateCopies(std::vector<Change> changes, const Writer& write);
        // Each active document has one content digest and one last good filename.
        struct Previous
        {
            std::string Digest, Name;
        };
        std::map<std::string, Previous> m_Previous;
        std::future<Result>             m_Worker;
    };
} // namespace Kans
