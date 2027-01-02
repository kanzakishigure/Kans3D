#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <algorithm>
#include <chrono>
#include "Kans3D/Project/ProjectFile.h"
#include "Kans3D/Scene/Runtime/ScenePlaySession.h"

namespace Kans::Player
{
    struct Options
    {
        std::filesystem::path         Project, Scene, LogFile, InputFile;
        std::optional<GameWindowMode> Mode;
        std::optional<glm::uvec2>     Resolution;
        unsigned                      Frames = 0;
        bool                          TraceFiles = false;
        bool                          ExportLog  = false;
        bool                          Profile = false;
        std::filesystem::path         ShaderLibraryFile;
    };

    KANS_API Options Parse(const std::vector<std::string>& args);
    KANS_API std::filesystem::path FindProject(const Options&               options,
                                               const std::filesystem::path& executableDirectory);
    KANS_API std::filesystem::path UserDirectory(const std::string& name);

    struct Settings
    {
        GameWindowMode Mode;
        glm::uvec2     Size;
        unsigned       Monitor = 0;
        bool           VSync   = true;
        bool           ExplicitResolution = false;

        Settings WithOverrides(const Options& options) const
        {
            auto result = *this;
            if (options.Mode)
                result.Mode = *options.Mode;
            if (options.Resolution)
            {
                result.Size = *options.Resolution;
                result.ExplicitResolution = true;
            }
            return result;
        }
        void Toggle()
        {
            Mode = Mode == GameWindowMode::Windowed ? GameWindowMode::Fullscreen : GameWindowMode::Windowed;
        }
        KANS_API void Save(const std::filesystem::path& file) const;
    };
    inline TimeStep Resume(ScenePlaySession& session, Scene& scene, TimeStep step)
    {
        if (session.GetState() != ScenePlaySession::State::Paused)
            return step;
        session.Play(scene);
        return TimeStep(1.f / 60.f);
    }

    struct WindowState
    {
        Settings   Stored, Current;
        glm::ivec2 Position {};
        bool       Maximized = false;

        void Fit(glm::ivec4 work, glm::ivec4 frame)
        {
            const glm::ivec2 available(work.z - frame.x - frame.z, work.w - frame.y - frame.w);
            if (available.x <= 0 || available.y <= 0)
                return;
            auto size = glm::ivec2(Current.Size);
            if (!Current.ExplicitResolution && (size.x > available.x || size.y > available.y))
            {
                const double scale = (std::min)(double(available.x) / size.x, double(available.y) / size.y);
                size = glm::max(glm::ivec2(1), glm::ivec2(glm::round(glm::dvec2(size) * scale)));
            }
            Current.Size = size;
            Position = glm::ivec2(work) + glm::ivec2(frame) + glm::max(glm::ivec2(0), available - size) / 2;
        }
        void Resize(glm::uvec2 size)
        {
            if (Current.Mode == GameWindowMode::Windowed && !Maximized && size != Current.Size)
                Stored.Size = Current.Size = size;
        }
        void Toggle(unsigned monitor)
        {
            if (Current.Mode == GameWindowMode::Windowed)
                Stored.Monitor = Current.Monitor = monitor;
            Current.Toggle();
            Stored.Mode = Current.Mode;
        }
    };

    inline unsigned SelectMonitor(glm::ivec4 window, const std::vector<glm::ivec4>& displays, unsigned primary)
    {
        int64_t  largest  = 0;
        unsigned selected = primary;
        for (unsigned i = 0; i < displays.size(); ++i)
        {
            const auto display = displays[i];
            auto       extent  = glm::min(glm::ivec2(window) + glm::ivec2(window.z, window.w),
                                   glm::ivec2(display) + glm::ivec2(display.z, display.w)) -
                          glm::max(glm::ivec2(window), glm::ivec2(display));
            if (extent.x <= 0 || extent.y <= 0)
                continue;
            const auto area = int64_t(extent.x) * extent.y;
            if (area > largest)
            {
                selected = i;
                largest  = area;
            }
        }
        return selected;
    }

    class LoadingProgress
    {
        using Clock = std::chrono::steady_clock;
        Clock::time_point Changed {};
        std::string       Last;
        size_t            Peak     = 0;
        uint64_t          Baseline = 0, Previous = 0;
        size_t            Remaining = 0;
        float             Fraction  = 0;

    public:
        void  Restart(Clock::time_point now) { Changed = now; }
        float Observe(Clock::time_point now, const std::string& outstanding, size_t pending, uint64_t completed = 0)
        {
            if (Last.empty())
                Baseline = completed;
            if (Last != outstanding || Previous != completed || Remaining != pending)
            {
                Previous  = completed;
                Remaining = pending;
                Last      = outstanding;
                Changed   = now;
            }
            else if (now - Changed >= std::chrono::minutes(2))
                throw std::runtime_error("Loading stalled: " + outstanding);
            if (pending > Peak)
                Peak = pending;
            const auto advances = completed > Baseline ? completed - Baseline : 0;
            const auto done     = (std::max)(uint64_t(Peak - pending), uint64_t(advances));
            if (done)
                Fraction = (std::max)(Fraction, float(done) / float(done + pending));
            return Fraction;
        }
    };

    KANS_API Settings Resolve(const ProjectFile& project, const std::filesystem::path& file, const Options& options);
    inline bool Advance(bool minimized, bool focused, bool background) { return !minimized && (focused || background); }
} // namespace Kans::Player
