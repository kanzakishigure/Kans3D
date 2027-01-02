#pragma once
#include "Kans3D/Core/Base/Api.h"

#include <condition_variable>

#ifdef TRACY_ENABLE
#include <tracy/Tracy.hpp>

#include <optional>

namespace Kans
{
    struct ProfilerSession
    {
        ProfilerSession() { tracy::StartupProfiler(); }
        ~ProfilerSession() { tracy::ShutdownProfiler(); }
        ProfilerSession(const ProfilerSession&) = delete;
        ProfilerSession& operator=(const ProfilerSession&) = delete;
    };

    // Tracy announces locks at construction, even when disconnected. Keep the same
    // lock for its entire lifetime, including locks created before profiler startup.
    template<class T>
    class ProfiledLock
    {
    public:
        explicit ProfiledLock(const tracy::SourceLocationData* location)
        {
            if (TracyIsStarted)
                m_Profiled.emplace(location);
        }
        void lock() { m_Profiled ? m_Profiled->lock() : m_Plain.lock(); }
        void unlock() { m_Profiled ? m_Profiled->unlock() : m_Plain.unlock(); }
        bool try_lock() { return m_Profiled ? m_Profiled->try_lock() : m_Plain.try_lock(); }

    private:
        T m_Plain;
        std::optional<tracy::Lockable<T>> m_Profiled;
    };
} // namespace Kans

#define KANS_PROFILE_SCOPE(name) SuppressVarShadowWarning(ZoneNamedN(___tracy_scoped_zone, name, TracyIsStarted))
#define KANS_PROFILE_FUNCTION() KANS_PROFILE_SCOPE(nullptr)
#define KANS_PROFILE_EVENT(event) do { if (TracyIsStarted) { event; } } while (false)
#define KANS_PROFILE_TEXT(text, size) KANS_PROFILE_EVENT(ZoneText(text, size))
#define KANS_PROFILE_FRAME() KANS_PROFILE_EVENT(FrameMark)
#define KANS_PROFILE_FRAME_NAMED(name) KANS_PROFILE_EVENT(FrameMarkNamed(name))
#define KANS_PROFILE_THREAD(name) KANS_PROFILE_EVENT(::tracy::SetThreadName(name))
#define KANS_PROFILE_PLOT(name, value) KANS_PROFILE_EVENT(TracyPlot(name, value))
#define KANS_PROFILE_MESSAGE(text) KANS_PROFILE_EVENT(TracyMessageL(text))
#define KANS_PROFILE_LOCKABLE(type, variable, name) \
    ::Kans::ProfiledLock<type> variable { [] { \
        static constexpr tracy::SourceLocationData location {nullptr, name, TracyFile, TracyLine, 0}; \
        return &location; \
    }() }
#define KANS_PROFILE_ALLOC(ptr, size, pool) KANS_PROFILE_EVENT(TracyAllocNS(ptr, size, 0, pool))
#define KANS_PROFILE_FREE(ptr, pool) KANS_PROFILE_EVENT(TracyFreeNS(ptr, 0, pool))
#define KANS_PROFILE_CONNECTED() (TracyIsStarted && TracyIsConnected)
#else
#define KANS_PROFILE_SCOPE(name)
#define KANS_PROFILE_TEXT(text, size)
#define KANS_PROFILE_FUNCTION()
#define KANS_PROFILE_FRAME()
#define KANS_PROFILE_FRAME_NAMED(name)
#define KANS_PROFILE_THREAD(name)
#define KANS_PROFILE_PLOT(name, value)
#define KANS_PROFILE_MESSAGE(text)
#define KANS_PROFILE_LOCKABLE(type, variable, name) type variable
#define KANS_PROFILE_ALLOC(ptr, size, pool)
#define KANS_PROFILE_FREE(ptr, pool)
#define KANS_PROFILE_CONNECTED() false
#endif

// Discard profiling-only operations and their arguments from Dist.
#ifndef KS_DIST
#define KANS_FRAME_STAT(...) __VA_ARGS__
#else
#define KANS_FRAME_STAT(...)
#endif

namespace Kans
{
#ifdef TRACY_ENABLE
    using ProfilerConditionVariable = std::condition_variable_any;
#ifdef KANS_TRACY_MEMORY
    KANS_API bool& ProfilerMemoryPaused();

    // Real-time threads cannot enter Tracy's allocation event queue.
    class ProfilerMemoryPause
    {
    public:
        ProfilerMemoryPause() : m_Previous(ProfilerMemoryPaused()) { ProfilerMemoryPaused() = true; }
        ~ProfilerMemoryPause() { ProfilerMemoryPaused() = m_Previous; }
        ProfilerMemoryPause(const ProfilerMemoryPause&)            = delete;
        ProfilerMemoryPause& operator=(const ProfilerMemoryPause&) = delete;

    private:
        bool m_Previous;
    };
#endif
#else
    using ProfilerConditionVariable = std::condition_variable;
#endif
} // namespace Kans
