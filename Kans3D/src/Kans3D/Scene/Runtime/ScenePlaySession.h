#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "Kans3D/Asset/Asset.h"
#include "Kans3D/Core/TimeStep.h"
#include "Kans3D/Script/Bindings/ScriptInput.h"
#include "Kans3D/UI/UIInput.h"
#include "Kans3D/Scene/Serialization/SceneSnapshot.h"

namespace Kans
{
    class Scene;
    struct FrameStatistics;

    // Call Stop or Discard before destroying the scene or this session. While
    // active, operations on a different scene are ignored.
    class ScenePlaySession
    {
    public:
        enum class State
        {
            Edit,
            Playing,
            Paused
        };

        ScenePlaySession() = default;
        explicit ScenePlaySession(std::chrono::steady_clock::duration loadTimeout) : m_LoadTimeout(loadTimeout) {}
        ScenePlaySession(const ScenePlaySession&) = delete;
        ScenePlaySession& operator=(const ScenePlaySession&) = delete;

        State GetState() const { return m_State; }
        bool IsActive() const { return m_State != State::Edit; }
        static KANS_API void ShutdownReader();
        KANS_API void        Play(Scene& scene);
        // Start after BeginLoad and PumpLoad have reached a ready state.
        KANS_API void PlayLoaded(Scene& scene);
        // Like Play, but without scripts: physics (with animation, timelines and audio) runs from
        // the edit state, and Stop restores it. Resumes a paused session of either kind.
        KANS_API void        Simulate(Scene& scene);
        bool IsSimulating() const { return IsActive() && m_Simulating; }
        KANS_API void        Pause();
        KANS_API void        Step();
        static KANS_API void ReleaseInput(UIInputState& input);
        KANS_API void        Stop(Scene& scene);
        KANS_API void        Discard(Scene& scene);
        KANS_API bool        Update(Scene& scene, TimeStep ts);
        const std::string& GetLastUpdateError() const { return m_UpdateError; }
        // Feed once per application frame. Pointer is in application coordinates; viewport maps to pixels.
        void FeedUIInput(UIInputState input, UIViewport viewport)
        {
            m_UIInput    = std::move(input);
            m_UIViewport = viewport;
        }
        bool Update(Scene& scene, TimeStep ts, UIInputState input, UIViewport viewport)
        {
            FeedUIInput(std::move(input), viewport);
            return Update(scene, ts);
        }

        // Requests switch at frame end. Stop restores the snapshot taken before Play.
        void SetInitialScene(std::filesystem::path path) { m_InitialScene = std::move(path); }
        struct SwitchTimes
        {
            double Remove = 0, Install = 0, Physics = 0, Scripts = 0, Total = 0;
        };
        SwitchTimes                  GetSwitchTimes() const { return m_Times; }
        using PollPreparation = std::function<bool(bool wait)>;
        using PrepareScene    = std::function<std::future<PollPreparation>(const std::filesystem::path&)>;
        void SetScenePreparation(PrepareScene prepare) { m_PrepareScene = std::move(prepare); }
        using SceneSource = std::function<std::vector<std::byte>(const std::filesystem::path&)>;
        void                         SetSceneSource(SceneSource source) { m_SceneSource = std::move(source); }
        void SetProjectRoot(std::filesystem::path root) { m_ProjectRoot = std::move(root); }
        const std::filesystem::path& GetProjectRoot() const { return m_ProjectRoot; }
        // Imports what a requested scene needs and the project has not imported yet. Called every frame with the assets
        // still missing, until there are none or an Error ends the switch. Without it (an exported game) a missing
        // asset fails the switch at once.
        struct ImportState
        {
            float       Item = 0; // How much of the current import is done, 0 to 1.
            std::string Error;
        };
        using AssetImport = std::function<ImportState(const std::vector<AssetID>& missing)>;
        void SetAssetImport(AssetImport import) { m_AssetImport = std::move(import); }
        // The scene loaded last during this session (project-relative; empty: still the edited one).
        const std::string& GetLoadedScene() const { return m_LoadedScene; }
        Scene*             ActiveScene() const { return m_Scene; }
        uint64_t           GetSceneLoadCount() const { return m_SceneLoads; }
        const std::string& GetLastLoadError() const { return m_LoadError; }

        // Counters reset on a new Play and when returning to Edit.
        float    GetPlayTime() const { return float(m_PlayTime); }
        double   GetElapsedSeconds() const { return m_PlayTime; }
        KANS_API void RunOfflineExport(const std::function<void()>& renderAndPublish);
        uint64_t GetFrameCount() const { return m_FrameCount; }
        struct Sample
        {
            float Time;
            double UpdateMs;
            std::optional<double> GpuMs;
            std::optional<uint64_t> Draws, DeviceBytes;
            std::vector<std::pair<std::string, double>> Passes;
        };
        KANS_API void             RecordRender(const FrameStatistics& frame);
        const std::deque<Sample>& Samples() const { return m_Samples; }
        struct DeviceEvent
        {
            enum class Kind { Key, Button, Pointer, Wheel, PadButton, Axis };
            Kind Device;
            float Time;
            int Code;
            glm::vec2 Value;
            bool GeneratedRelease = false;
        };
        size_t DeliveredInputs() const { return m_DeliveredInputs; }
        KANS_API void          QueueInput(std::shared_ptr<void> owner, std::vector<DeviceEvent> events);
        static constexpr float FixedStep = 1.0f / 60.0f;

    private:
        struct Pending;
        std::shared_ptr<Pending>            m_Load;
        SwitchTimes                         m_Times;
        std::filesystem::path               m_InitialScene;
        AssetImport                         m_AssetImport;
        void Reset();
        bool         UpdateSession(Scene& scene, TimeStep ts);
        void FeedScriptMouse(bool simulated);
        struct DeviceState
        {
            std::weak_ptr<void> Owner;
            std::vector<DeviceEvent> Events;
            UIInputState Input;
            ScriptInput::Pad Pad;
        };
        DeviceState m_Device;
        size_t m_DeliveredInputs = 0;
        std::deque<Sample> m_Samples;
        uint64_t m_RenderFrame = 0, m_GpuFrame = 0;
        void PollDevice();
        void                                LoadRequestedScene(Scene& scene, double seconds);
        void                                Start(Scene& scene, bool simulate, bool loaded = false);
        std::chrono::steady_clock::duration m_LoadTimeout = std::chrono::seconds(120);
        UIInputState m_UIInput;
        UIViewport   m_UIViewport;

        State                       m_State = State::Edit;
        Scene*                      m_Scene = nullptr;
        std::optional<SceneSnapshot> m_Snapshot;
        bool                        m_StepRequested = false;
        bool                         m_Simulating    = false;
        double                       m_PlayTime      = 0;
        uint64_t                    m_FrameCount = 0;
        std::filesystem::path       m_ProjectRoot;
        PrepareScene                 m_PrepareScene;
        SceneSource                  m_SceneSource;
        std::string                 m_LoadedScene, m_LoadError;
        std::string                  m_UpdateError;
        uint64_t                    m_SceneLoads = 0;
        std::optional<glm::vec2>    m_LastPointer; // Game-view pixels, for the script mouse delta.
    };
} // namespace Kans
