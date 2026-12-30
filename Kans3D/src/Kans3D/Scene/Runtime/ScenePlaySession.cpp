#include "kspch.h"
#include "ScenePlaySession.h"
#include <algorithm>
#include <condition_variable>
#include <future>
#include <mutex>
#include <thread>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Core/Debug/ErrorBoundary.h"
#include "Kans3D/Core/Debug/FatalError.h"
#include "Kans3D/Physics/PhysicsSettings.h"
#include "Kans3D/Physics/PhysicsWorld.h"
#include "Kans3D/Physics/TwoD/PhysicsWorld2D.h"
#include "Kans3D/Renderer/Drawing/DebugDraw.h"
#include "Kans3D/Renderer/RayTracing/RayTracingScene.h"
#include "Kans3D/Renderer/RenderStatistics.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "Kans3D/Script/Bindings/ScriptInput.h"
#include "Kans3D/Script/Bindings/ScriptTimeline.h"
#include "Kans3D/UI/UIInstance.h"
#include "Kans3D/VFX/VfxWorld.h"
#include "Kans3D/Scene/Components/ComponentRegistry.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"

namespace Kans
{
    void ScenePlaySession::ReleaseInput(UIInputState& input)
    {
        ScriptInput::AllowCursorCapture(false);
        input.NextFrame();
        input.KeyUp.swap(input.Keys);
        input.ButtonUp = input.Buttons;
        input.Buttons.fill(false);
        input.Control = input.Shift = input.Alt = input.Super = false;
        input.GameFocused = false;
        input.PointerInside = false;
    }

    void ScenePlaySession::Play(Scene& scene) { Start(scene, false); }

    void ScenePlaySession::PlayLoaded(Scene& scene) { Start(scene, false, true); }

    void ScenePlaySession::Simulate(Scene& scene) { Start(scene, true); }

    void ScenePlaySession::Start(Scene& scene, bool simulate, bool loaded)
    {
        if (IsActive())
        {
            if (m_Scene == &scene && m_State == State::Paused)
            {
                m_StepRequested = false;
                m_State = State::Playing;
                scene.OnRuntimeResume();
            }
            return;
        }

        m_UpdateError.clear();
        auto snapshot = scene.Capture();
        if (auto error = loaded && scene.GetLoadState().IsReady() ? std::optional<AssetError>{}
                                                                  : scene.LoadAll(m_LoadTimeout))
        {
            m_UpdateError = std::move(error->Message);
            if (Log::GetCoreLogger())
                CORE_ERROR("{}", m_UpdateError);
            return;
        }

        m_Snapshot      = std::move(snapshot);
        m_Scene = &scene;
        m_PlayTime = 0.0f;
        m_DeliveredInputs = 0;
        m_FrameCount = 0;
        m_StepRequested = false;
        m_State = State::Playing;
        m_Simulating    = simulate;
        m_LoadedScene.clear();
        m_LoadError.clear();
        m_SceneLoads = 0;
        m_Times      = {};
        m_LastPointer.reset();
        SetUILocale({});
        ScriptInput::Reset();
        scene.UI().Reset();
        SceneRuntimeOptions options;
        options.RunScripts = !simulate;
        scene.RuntimePath =
            (m_InitialScene.is_absolute() ? m_InitialScene.lexically_relative(m_ProjectRoot) : m_InitialScene)
                .generic_u8string();
        scene.BeginRuntime(options);
        scene.FlushScreens();
    }

    void ScenePlaySession::Pause()
    {
        if (m_State == State::Playing)
        {
            m_State = State::Paused;
            m_Scene->UI().Suspend();
            ScriptInput::Suspend();
            m_UIInput.NextFrame();
            m_Scene->OnRuntimePause();
        }
    }

    void ScenePlaySession::Step()
    {
        if (m_State == State::Paused)
            m_StepRequested = true;
    }

    void ScenePlaySession::Stop(Scene& scene)
    {
        if (!IsActive() || m_Scene != &scene)
            return;
        m_Load.reset();
        scene.OnRuntimeStop();
        scene.Restore(*m_Snapshot);
        Reset();
    }

    void ScenePlaySession::Discard(Scene& scene)
    {
        if (!IsActive() || m_Scene != &scene)
            return;
        scene.OnRuntimeStop();
        Reset();
    }

    bool ScenePlaySession::Update(Scene& scene, TimeStep ts)
    {
        ErrorBoundary error;
        bool          updated = false;
        if (!error.Try("Play session update", [&] { updated = UpdateSession(scene, ts); }))
        {
            m_UpdateError = error.Message();
            try
            {
                Stop(scene);
            }
            catch (...)
            {
                FatalError::ReportException(std::current_exception(), "Restoring edit scene after Play failure");
            }
        }
        return updated;
    }

    bool ScenePlaySession::UpdateSession(Scene& scene, TimeStep ts)
    {
        KANS_PROFILE_SCOPE("Play session update");
        if (!IsActive() || m_Scene != &scene || (m_State == State::Paused && !m_StepRequested))
            return false;

        const auto began = std::chrono::steady_clock::now();
        const double seconds =
            m_State == State::Paused ? scene.GetPhysicsSettings().FixedTimeStep : double(ts.GetSeconds());
        const TimeStep step {float(seconds)};
        m_StepRequested = false;
        const bool simulated = !m_Device.Owner.expired();
        if (simulated)
        {
            PollDevice();
            auto view = m_UIViewport;
            view.Size = view.Pixels();
            view.Scale = glm::vec2(1);
            view.Origin = glm::vec2(0);
            ScriptInput::Prepare(m_Device.Input, &m_Device.Pad);
            scene.UpdateUI(m_Device.Input, view, step.GetSeconds());
        }
        else
        {
            ScriptInput::Prepare(m_UIInput);
            scene.UpdateUI(m_UIInput, m_UIViewport, step.GetSeconds());
        }
        ScriptInput::Route(scene.UI());
        FeedScriptMouse(simulated);
        if (simulated)
        {
            m_Device.Input.NextFrame();
            if (m_Device.Events.empty() && m_Device.Input.Keys.empty() && !m_Device.Pad.Buttons &&
                m_Device.Pad.Left == glm::vec2(0) && m_Device.Pad.Right == glm::vec2(0) &&
                m_Device.Pad.Triggers == glm::vec2(0) &&
                std::none_of(m_Device.Input.Buttons.begin(), m_Device.Input.Buttons.end(), [](bool b) { return b; }))
                m_Device = {};
        }
        m_UIInput.NextFrame();
        if (m_State == State::Paused)
            scene.OnRuntimeSingleStep();
        else
            scene.OnUpdate(step);
        scene.FlushScreens();
        // The frame has ended: a scene a script asked for replaces the running one now.
        LoadRequestedScene(scene, step.GetSeconds());
        m_PlayTime += seconds;
        ++m_FrameCount;
        Sample sample {};
        sample.Time     = GetPlayTime();
        sample.UpdateMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
        m_Samples.push_back(std::move(sample));
        if (m_Samples.size() > 1800)
            m_Samples.pop_front();
        return true;
    }

    void ScenePlaySession::RunOfflineExport(const std::function<void()>& renderAndPublish)
    {
        if (!IsActive())
            throw std::logic_error("Offline export requires Play");
        auto&      scene    = *m_Scene;
        const auto snapshot = scene.Capture();
        const auto state    = m_State;
        const auto frame    = m_FrameCount;
        const auto seconds  = m_PlayTime;
        const auto path     = scene.RuntimePath;
        const auto loaded   = m_LoadedScene;
        const auto loads    = m_SceneLoads;
        const auto clock    = scene.Clock;
        const auto input    = m_Device;
        const auto samples  = m_Samples;
        try
        {
            renderAndPublish();
        }
        catch (...)
        {
            // The output is opened before stepping. A late write or publish
            // failure can still occur after a script has switched scenes.
            if (IsActive() && m_FrameCount != frame)
            {
                m_Load.reset();
                scene.OnRuntimeStop();
                scene.Restore(snapshot);
                m_FrameCount      = frame;
                m_PlayTime        = seconds;
                m_State           = state;
                m_LoadedScene     = loaded;
                m_SceneLoads      = loads;
                m_Device          = input;
                m_Samples         = samples;
                scene.RuntimePath = path;
                SceneRuntimeOptions options;
                options.RunScripts = !m_Simulating;
                scene.BeginRuntime(options);
                scene.Clock = clock;
                if (state == State::Paused)
                    scene.OnRuntimePause();
            }
            throw;
        }
    }

    void ScenePlaySession::RecordRender(const FrameStatistics& frame)
    {
        if (m_Samples.empty() || m_RenderFrame == frame.Frame)
            return;
        m_RenderFrame = frame.Frame;
        auto& sample = m_Samples.back();
        if (frame.Draws)
            sample.Draws = frame.Draws->DrawCalls;
        if (frame.DeviceTextureBytes && frame.DeviceBufferBytes)
            sample.DeviceBytes = *frame.DeviceTextureBytes + *frame.DeviceBufferBytes;
        if (frame.Gpu && frame.Gpu->SourceFrame != m_GpuFrame)
        {
            m_GpuFrame = frame.Gpu->SourceFrame;
            sample.GpuMs = frame.Gpu->FrameMilliseconds.value_or(frame.Gpu->PassMilliseconds);
            for (const auto& pass : frame.Gpu->Passes)
                sample.Passes.emplace_back(pass.Name, pass.EndMilliseconds - pass.BeginMilliseconds);
            if (sample.Passes.size() > 8)
            {
                std::partial_sort(sample.Passes.begin(), sample.Passes.begin() + 8, sample.Passes.end(),
                                  [](const auto& a, const auto& b) { return a.second > b.second; });
                sample.Passes.resize(8);
            }
        }
    }

    void ScenePlaySession::QueueInput(std::shared_ptr<void> owner, std::vector<DeviceEvent> events)
    {
        if (auto active = m_Device.Owner.lock())
        {
            if (owner != active)
                throw std::runtime_error("Game input belongs to another client");
        }
        else
            m_Device = {};
        if (events.size() + m_Device.Events.size() > 1024)
            throw std::runtime_error("Too many input events. Queue at most 1024");
        m_Device.Owner = owner;
        auto& queue = m_Device.Events;
        queue.insert(queue.end(), events.begin(), events.end());
        std::stable_sort(queue.begin(), queue.end(), [](const auto& a, const auto& b) { return a.Time < b.Time; });
    }

    void ScenePlaySession::PollDevice()
    {
        using Kind = DeviceEvent::Kind;
        auto& input = m_Device.Input;
        auto& pad = m_Device.Pad;
        pad.Down = pad.Up = 0;
        auto& queue = m_Device.Events;
        auto it = queue.begin();
        for (; it != queue.end() && it->Time <= m_PlayTime + 0.00001f; ++it)
        {
            if (!it->GeneratedRelease)
                ++m_DeliveredInputs;
            const bool down = it->Value.x != 0;
            const int code = it->Code;
            switch (it->Device)
            {
                case Kind::Key:
                    if (down)
                    {
                        input.Keys.insert(KeyCode(code));
                        input.KeyDown.insert(KeyCode(code));
                    }
                    else
                    {
                        input.Keys.erase(KeyCode(code));
                        input.KeyUp.insert(KeyCode(code));
                    }
                    break;
                case Kind::Button:
                    input.Buttons.at(code) = down;
                    (down ? input.ButtonDown : input.ButtonUp).at(code) = true;
                    break;
                case Kind::Pointer: input.Pointer = it->Value; break;
                case Kind::Wheel: input.Scroll += it->Value; break;
                case Kind::PadButton:
                    pad.Connected = true;
                    if (down != bool(pad.Buttons & (1u << code)))
                        (down ? pad.Down : pad.Up) |= uint16_t(1u << code);
                    if (down)
                        pad.Buttons |= uint16_t(1u << code);
                    else
                        pad.Buttons &= uint16_t(~(1u << code));
                    break;
                case Kind::Axis:
                    pad.Connected = true;
                    (code < 2 ? pad.Left : code < 4 ? pad.Right : pad.Triggers)[code % 2] = it->Value.x;
                    break;
            }
        }
        input.Modifiers();
        input.Shift |= input.KeyDown.count(KeyCode::LeftShift) || input.KeyDown.count(KeyCode::RightShift);
        queue.erase(queue.begin(), it);
    }

    void ScenePlaySession::FeedScriptMouse(bool simulated)
    {
        if (simulated)
        {
            ScriptMouseFrame state;
            state.Position = m_Device.Input.Pointer;
            state.Delta = m_LastPointer ? state.Position - *m_LastPointer : glm::vec2(0);
            state.Scroll = m_Device.Input.Scroll;
            state.Buttons = m_Device.Input.Buttons;
            m_LastPointer = state.Position;
            ScriptInput::GameFrame(m_Device.Input, state, m_Scene->UI().IsPointerOverUI(), m_Device.Pad);
            return;
        }
        ScriptMouseFrame mouse;
        mouse.Position = m_UIViewport.Map(m_UIInput.Pointer);
        mouse.Delta    = m_LastPointer ? mouse.Position - *m_LastPointer : glm::vec2(0);
        mouse.Scroll   = m_UIInput.Scroll;
        mouse.Buttons  = m_UIInput.Buttons;
        m_LastPointer  = mouse.Position;
        ScriptInput::Frame(m_UIInput, mouse, m_Scene->UI().IsPointerOverUI());
        if (!m_UIInput.GameFocused) m_LastPointer.reset();
    }

    namespace
    {
        using Clock = std::chrono::steady_clock;
        double Milliseconds(Clock::time_point begin, Clock::time_point end)
        {
            return std::chrono::duration<double, std::milli>(end - begin).count();
        }

        struct Prepared
        {
            std::shared_ptr<const YAML::Node> PluginDocument;
            Ref<Scene>                        Next;
            std::vector<AssetID>              Roots;
            std::optional<SceneSnapshot>      Snapshot;
            std::string                       Error;
        };

        // The reader receives a path and a progress counter. No project, device or session
        // references. Dropping a ticket never joins a running file read.
        class Reader
        {
            std::mutex                     Mutex;
            std::condition_variable        Wake;
            std::packaged_task<Prepared()> Queued;
            bool                           Closing = false;
            std::thread                    Worker {[this] {
                ComponentRegistry::IsolateReaderThread();
                for (;;)
                {
                    std::unique_lock lock(Mutex);
                    Wake.wait(lock, [this] { return Closing || Queued.valid(); });
                    if (Closing)
                        return;
                    auto task = std::move(Queued);
                    lock.unlock();
                    task();
                }
            }};

        public:
            ~Reader()
            {
                {
                    std::lock_guard lock(Mutex);
                    Closing = true;
                }
                Wake.notify_one();
                Worker.join();
            }
            std::future<Prepared> Submit(const std::filesystem::path&         file,
                                         std::weak_ptr<std::atomic<unsigned>> owner,
                                         ScenePlaySession::SceneSource        source)
            {
                std::lock_guard lock(Mutex);
                Queued = std::packaged_task<Prepared()>([file, owner, source] {
                    Prepared result;
                    if (owner.expired())
                        return result;
                    auto document = source ? SceneSerializer::ReadBytesChecked(file, source(file)) :
                                             SceneSerializer::ReadChecked(file);
                    if (auto* error = std::get_if<AssetError>(&document))
                    {
                        result.Error = error->Message;
                        return result;
                    }
                    if (owner.expired())
                        return result;
                    const auto& root = std::get<std::shared_ptr<const YAML::Node>>(document);
                    if (auto progress = owner.lock())
                        ++*progress;
                    auto usesPlugins = [](auto&& self, const YAML::Node& node) -> bool {
                        if (!node.IsMap())
                            return false;
                        if (node["PluginComponents"])
                            return true;
                        if (const auto fields = node["Components"]; fields && fields.IsMap() && fields["PluginComponents"])
                            return true;
                        const auto prefab = node["PrefabInstanceComponent"];
                        const YAML::Node edits = prefab && prefab.IsMap() ? prefab["Overrides"] : node["Nested"];
                        if (edits && edits.IsSequence())
                            for (const auto& change : edits)
                                if (self(self, change))
                                    return true;
                        return false;
                    };
                    if (root->IsMap() && (*root)["Entities"].IsSequence())
                        for (const auto& node : (*root)["Entities"])
                            if (usesPlugins(usesPlugins, node))
                            {
                                result.PluginDocument = root;
                                return result;
                            }
                    auto decoded = SceneSerializer::DeserializeNodeChecked(*root);
                    if (auto* error = std::get_if<AssetError>(&decoded))
                        result.Error = error->Message;
                    else
                    {
                        result.Next = std::get<Ref<Scene>>(std::move(decoded));
                        if (owner.expired())
                            return result;
                        if (auto progress = owner.lock())
                            ++*progress;
                        result.Roots = result.Next->GetReferencedAssets();
                        if (auto progress = owner.lock())
                            ++*progress;
                        if (owner.expired())
                            return result;
                        auto snapshot = result.Next->Capture();
                        if (std::none_of(snapshot.Entities.begin(), snapshot.Entities.end(), [](const auto& item) {
                                return item.Prefab.has_value();
                            }))
                            result.Snapshot = std::move(snapshot);
                    }
                    return result;
                });
                Wake.notify_one();
                return Queued.get_future();
            }
        };

        std::unique_ptr<Reader> SceneReader;

        void OmitSurvivors(Scene& scene, SceneSnapshot& data)
        {
            // Generated parents are absent from snapshots. Follow attachment
            // edges alongside ordinary children, including attached instances.
            std::unordered_map<UUID, std::vector<UUID>> attachments;
            for (const auto& item : data.Entities)
                if (const auto& link = item.PrefabParent)
                {
                    attachments[link->Instance].push_back(item.ID);
                    for (auto ancestor : link->Ancestors)
                        attachments[ancestor].push_back(item.ID);
                }
            std::unordered_set<UUID> omitted;
            auto                     omit = [&](auto&& self, UUID id) -> void {
                if (!omitted.insert(id).second)
                    return;
                if (auto* item = data.Find(id))
                    for (auto child : item->Relationship.Children)
                        self(self, child);
                if (auto found = attachments.find(id); found != attachments.end())
                    for (auto child : found->second)
                        self(self, child);
            };
            for (auto& item : data.Entities)
                if (scene.IsPersistent(scene.GetEntityByUUID(item.ID)))
                    omit(omit, item.ID);
            if (omitted.empty())
                return;
            auto prune = [&](auto& ids) {
                ids.erase(std::remove_if(ids.begin(), ids.end(), [&](UUID id) { return omitted.count(id); }),
                          ids.end());
            };
            prune(data.RootOrder);
            for (auto& item : data.Entities)
                prune(item.Relationship.Children);
            data.Entities.erase(std::remove_if(data.Entities.begin(),
                                               data.Entities.end(),
                                               [&](const auto& item) { return omitted.count(item.ID); }),
                                data.Entities.end());
        }
    } // namespace

    // A cancelled read can outlive a project, but must finish before process logging stops.
    void ScenePlaySession::ShutdownReader() { SceneReader.reset(); }

    void Scene::AdoptRayMaterials(Scene& candidate)
    {
        auto& current  = GetRenderWorld().RayMaterials;
        auto& prepared = candidate.GetRenderWorld().RayMaterials;
        if (!prepared)
            return;
        // The previous snapshot can still be in use by rendering. Only extend the
        // completed candidate, and only with materials reachable from survivors.
        if (current && current->Device.lock() == prepared->Device.lock() && !current->Pending.load() &&
            !current->Programs.empty() && !m_Continuing.empty())
        {
            auto                  ids = GetReferencedAssets();
            std::set<AssetID>     visited;
            std::set<std::string> sources;
            auto                  registry = m_PrefabAssets ? m_PrefabAssets->GetRegistry() : nullptr;
            while (!ids.empty())
            {
                auto id = ids.back();
                ids.pop_back();
                if (!visited.insert(id).second)
                    continue;
                if (registry)
                {
                    auto product = registry->Find(id, m_PrefabAssets->GetTarget());
                    if (!product)
                        product = registry->Find(id);
                    if (product)
                    {
                        const auto& deps = product->Metadata.Dependencies;
                        ids.insert(ids.end(), deps.begin(), deps.end());
                    }
                }
                if (auto found = current->Programs.find(id); found != current->Programs.end())
                {
                    prepared->Programs.emplace(*found);
                    sources.insert(found->second ? found->second->RaySurfaceSource : std::string());
                }
            }
            for (const auto& entry : current->Groups)
                if (sources.count(std::get<0>(entry.first)))
                    prepared->Groups.emplace(entry);
        }
        current             = std::move(prepared);
        m_QueueRayMaterials.reset();
    }

    bool Scene::AllowScriptCreation()
    {
        if (!m_UnloadCreations || (*m_UnloadCreations)++ < 1024)
            return true;
        if (!m_CreationReported && Log::GetCoreLogger())
            CORE_ERROR("Scene unloading exceeded 1024 entity creation requests. Further creations blocked.");
        m_CreationReported = true;
        return false;
    }

    void Scene::EndSceneEntities()
    {
        // Each callback can enqueue another destroy or introduce a new root.
        // Finish both queues before a snapshot can reuse any UUID.
        for (;;)
        {
            auto pending = std::move(m_PendingDestroy);
            m_PendingDestroy.clear();
            for (auto id : pending)
                if (auto entity = GetEntityByUUID(id))
                    DestroyEntity(entity);
            const auto roots   = RootOrder();
            bool       removed = false;
            for (auto id : roots)
                if (auto root = GetEntityByUUID(id); root && !IsPersistent(root))
                {
                    DestroyEntity(root);
                    removed = true;
                }
            if (!removed && m_PendingDestroy.empty())
                break;
        }
        m_UnloadCreations.reset();
        // Retire per-entity state while only survivors exist, before the next snapshot reuses IDs.
        ScriptTimeline::RetireSceneEntities(*this);
        if (m_PhysicsWorld)
            m_PhysicsWorld->RetireSceneEntities();
        SynchronizePhysics2D();
        if (m_PhysicsWorld2D)
            m_PhysicsWorld2D->RetireSceneEntities();
        auto prune = [&](auto& history) {
            for (auto it = history.begin(); it != history.end();)
                if (!GetEntityByUUID(it->first))
                    it = history.erase(it);
                else
                    ++it;
        };
        prune(m_ConstraintRotations);
        prune(m_PreviousConstraintRotations);
        prune(m_ConstraintPositions);
        for (auto handle : m_Registry.view<IDComponent>())
            m_Continuing.insert(handle);
    }

    struct ScenePlaySession::Pending
    {
        Clock::time_point                      Started = Clock::now();
        uint64_t                               Ticket  = 0;
        std::string                            Path;
        std::future<Prepared>                  Read;
        std::shared_ptr<std::atomic<unsigned>> Stage     = std::make_shared<std::atomic<unsigned>>(0);
        unsigned                               LastStage = 0;
        Ref<Scene>                             Next;
        std::future<PollPreparation>           Preparation;
        PollPreparation                        Poll;
        bool                                   StartedPreparation = false;
        bool                                   Ready     = false;
        size_t                                 Peak      = 0;
        float                                  Progress  = 0;
        float                                  LoadStart = 0; // Progress when the assets began to load.
        std::vector<AssetID>                   Roots;
        size_t                                 Missing   = 0; // Roots the import had to bring when it began.
        bool                                   Loading   = false;
        size_t                                 Remaining = 0;
        std::chrono::duration<double>          Idle {};
        std::optional<SceneSnapshot>           Snapshot;
    };

    void ScenePlaySession::LoadRequestedScene(Scene& scene, double seconds)
    {
        if (m_Simulating)
            return;
        auto request = ScriptInput::TakeSceneLoad();
        if (m_Load && m_Load->Ticket != ScriptInput::Ticket())
            m_Load.reset();
        if (!request && !m_Load)
            return;
        auto fail = [&](const std::string& cause) {
            m_LoadError = "SceneManager.Load(" + m_Load->Path + "): " + cause;
            ScriptEngine::SceneEvent(4, m_Load->Ticket, 0, "", m_LoadError.c_str());
            if (Log::GetCoreLogger())
                CORE_ERROR("{}", m_LoadError);
            m_Load.reset();
        };
        try
        {
            if (request)
            {
                m_Load         = std::make_shared<Pending>();
                m_Load->Path   = std::move(*request);
                m_Load->Ticket = ScriptInput::Ticket();
                m_LoadError.clear();
                auto file = (m_ProjectRoot / std::filesystem::u8path(m_Load->Path)).lexically_normal();
                if (m_Load->Ticket)
                {
                    if (!SceneReader)
                        SceneReader = std::make_unique<Reader>();
                    m_Load->Read = SceneReader->Submit(file, m_Load->Stage, m_SceneSource);
                    return;
                }
                auto decoded = [&]() -> std::variant<Ref<Scene>, AssetError> {
                    if (!m_SceneSource)
                        return SceneSerializer::DeserializeChecked(file);
                    auto document = SceneSerializer::ReadBytesChecked(file, m_SceneSource(file));
                    if (auto error = std::get_if<AssetError>(&document))
                        return *error;
                    return SceneSerializer::DeserializeNodeChecked(
                        *std::get<std::shared_ptr<const YAML::Node>>(document));
                }();
                if (auto* error = std::get_if<AssetError>(&decoded))
                    return fail(error->Message);
                m_Load->Next  = std::get<Ref<Scene>>(std::move(decoded));
                m_Load->Roots = m_Load->Next->GetReferencedAssets();
            }
            auto& job = *m_Load;
            if (!job.Ready)
            {
                job.Idle += std::chrono::duration<double>(std::max(0.0, seconds));
                if (!job.Next)
                {
                    if (job.Read.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                    {
                        auto stage = job.Stage->load();
                        if (stage != job.LastStage)
                        {
                            job.LastStage = stage;
                            job.Idle      = {};
                            ScriptEngine::SceneEvent(1, job.Ticket, .05f * stage, "", "");
                        }
                        if (job.Idle >= m_LoadTimeout)
                            return fail("Scene read timed out");
                        return;
                    }
                    auto prepared = job.Read.get();
                    if (!prepared.Error.empty())
                        return fail(prepared.Error);
                    if (prepared.PluginDocument)
                    {
                        auto decoded = SceneSerializer::DeserializeNodeChecked(*prepared.PluginDocument);
                        if (auto* error = std::get_if<AssetError>(&decoded))
                            return fail(error->Message);
                        prepared.Next  = std::get<Ref<Scene>>(std::move(decoded));
                        prepared.Roots = prepared.Next->GetReferencedAssets();
                    }
                    job.Next     = std::move(prepared.Next);
                    job.Snapshot = std::move(prepared.Snapshot);
                    job.Roots    = std::move(prepared.Roots);
                    job.Progress = .15f;
                }
                if (!job.Loading)
                {
                    auto* assets = scene.GetAssetManager();
                    // An editor scene without a manager can introduce new import roots.
                    // Its first activation is what queues the source import.
                    if (assets)
                    {
                        auto                 registry = assets->GetRegistry();
                        std::vector<AssetID> missing;
                        for (auto id : job.Roots)
                            if (!IsBuiltinAsset(id) && !registry->Find(id, assets->GetTarget()))
                                missing.push_back(id);
                        if (!missing.empty())
                        {
                            if (!m_AssetImport)
                                return fail("Missing asset " + missing.front().ToString());
                            const auto state = m_AssetImport(missing);
                            if (!state.Error.empty())
                                return fail(state.Error);
                            // The import reports its own failures; a long one is no stalled load.
                            job.Idle        = {};
                            job.Missing     = std::max(job.Missing, missing.size());
                            const auto done = float(job.Missing - missing.size()) + std::clamp(state.Item, 0.f, 1.f);
                            job.Progress    = std::max(job.Progress, .15f + .35f * done / float(job.Missing));
                            if (job.Ticket)
                                ScriptEngine::SceneEvent(1, job.Ticket, job.Progress, "", "");
                            return;
                        }
                    }
                    if (m_PrepareScene && !job.StartedPreparation)
                    {
                        job.Preparation =
                            m_PrepareScene((m_ProjectRoot / std::filesystem::u8path(job.Path)).lexically_normal());
                        job.StartedPreparation = true;
                    }
                    if (job.Preparation.valid())
                    {
                        if (job.Ticket &&
                            job.Preparation.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                            return;
                        job.Poll = job.Preparation.get();
                    }
                    if (job.Poll && !job.Poll(!job.Ticket))
                        return;
                    job.Poll = {};
                    job.Next->SetPrefabAssetManager(assets);
                    auto& running                        = scene.GetRenderWorld();
                    auto& incoming                       = job.Next->GetRenderWorld();
                    incoming.Settings.RayTracing.Enabled = running.Settings.RayTracing.Enabled;
                    if (m_SceneSource)
                    {
                        incoming.EnvironmentRoot = running.EnvironmentRoot;
                        incoming.EnvironmentPath = running.EnvironmentPath;
                    }
                    auto device = running.RayMaterials ? running.RayMaterials->Device.lock() : nullptr;
                    job.Next->BeginLoad(device, true, &job.Roots);
                    job.Loading = true;
                    job.Peak = job.Remaining = job.Next->GetLoadState().PendingCount();
                    job.Idle                 = {};
                    job.LoadStart = job.Progress = std::max(job.Progress, .2f);
                    if (job.Ticket)
                    {
                        ScriptEngine::SceneEvent(1, job.Ticket, job.Progress, "", "");
                        return;
                    }
                }
                auto last = Clock::now();
                for (;;)
                {
                    job.Next->PumpLoad(Clock::now() + std::chrono::milliseconds(2));
                    auto state = job.Next->GetLoadState();
                    if (state.HasFailures())
                        return fail(state.Describe());
                    if (state.IsReady())
                        break;
                    if (!scene.GetAssetManager())
                        return fail("No asset manager " + state.Describe());
                    auto remaining = state.PendingCount();
                    if (remaining != job.Remaining)
                    {
                        job.Remaining = remaining;
                        job.Idle      = {};
                    }
                    if (job.Idle >= m_LoadTimeout)
                        return fail("Scene load timed out: " + state.Describe());
                    if (job.Ticket)
                    {
                        job.Peak = std::max(job.Peak, remaining);
                        if (job.Peak)
                            job.Progress = std::max(
                                job.Progress, .9f - (.9f - job.LoadStart) * float(remaining) / float(job.Peak));
                        ScriptEngine::SceneEvent(1, job.Ticket, job.Progress, "", "");
                        return;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    auto now = Clock::now();
                    job.Idle += now - last;
                    last = now;
                }

                if (!job.Snapshot)
                    job.Snapshot = job.Next->Capture();
                job.Ready = true;
                if (job.Ticket)
                    ScriptEngine::SceneEvent(1, job.Ticket, 1, "", "");
            }
            if (job.Ticket && !ScriptInput::Activated())
                return;
        }
        catch (const std::exception& ex)
        {
            return fail(ex.what());
        }

        auto       job           = std::move(m_Load);
        auto&      loaded        = *job->Snapshot;
        const auto start         = Clock::now();
        scene.m_CreationReported = false;
        scene.m_UnloadCreations  = 0;
        ScriptEngine::SceneEvent(2, job->Ticket, 1, "", "");
        scene.EndSceneEntities();
        scene.GetRenderWorld().ReleaseScenePictures();
        OmitSurvivors(scene, loaded);
        scene.SetTimeScale(1);
        if (m_State == State::Paused)
            scene.OnRuntimePause();
        else
            scene.OnRuntimeResume();
        scene.m_PhysicsSingleStep = false;
        scene.ScriptLines.clear();
        scene.GetDebugDraw().BeginFrame();
        scene.m_LoadRequests.Items.clear();
        scene.m_QueuedPrefabProducts.clear();
        const auto removed = Clock::now();
        scene.AdoptRayMaterials(*job->Next);
        scene.AppendSnapshot(loaded);
        scene.GetVfxWorld().TransferPrewarmFrom(job->Next->GetVfxWorld());
        scene.UI().Reset();
        ScriptInput::Suspend();
        m_UIInput.NextFrame();
        scene.RuntimePath = job->Path;
        ScriptEngine::SceneEvent(0, job->Ticket, 1, job->Path.c_str(), loaded.Name.c_str());
        const auto installed = Clock::now();
        if (auto* world = scene.GetPhysicsWorld())
            world->SynchronizeChanges();
        const auto physics = Clock::now();
        scene.SynchronizePhysics2D();
        scene.StartRuntimeEntities(true);
        scene.FlushScreens();
        scene.m_Continuing.clear();
        m_LoadedScene = job->Path;
        ++m_SceneLoads;
        ScriptEngine::SceneEvent(3, job->Ticket, 1, job->Path.c_str(), loaded.Name.c_str());
        const auto end = Clock::now();
        m_Times        = {Milliseconds(start, removed),
                          Milliseconds(removed, installed),
                          Milliseconds(installed, physics),
                          Milliseconds(physics, end),
                          Milliseconds(start, end)};
        if (Log::GetCoreLogger())
            CORE_INFO("Loaded {} in {:.2f} ms (switch {:.2f} ms, remove {:.2f}, install {:.2f}, physics {:.2f}, "
                      "scripts/media {:.2f})",
                      job->Path,
                      Milliseconds(job->Started, end),
                      m_Times.Total,
                      m_Times.Remove,
                      m_Times.Install,
                      m_Times.Physics,
                      m_Times.Scripts);
    }

    void ScenePlaySession::Reset()
    {
        if (m_Scene)
            m_Scene->UI().Reset();
        m_Load.reset();
        m_UIInput = {};
        m_Device = {};
        m_Samples.clear();
        m_RenderFrame = m_GpuFrame = 0;
        m_LoadedScene.clear();
        m_LoadError.clear();
        m_SceneLoads = 0;
        m_Times      = {};
        m_LastPointer.reset();
        SetUILocale({});
        ScriptInput::Reset();
        m_State = State::Edit;
        m_Scene = nullptr;
        m_Snapshot.reset();
        m_StepRequested = false;
        m_Simulating    = false;
        m_PlayTime = 0.0f;
        m_DeliveredInputs = 0;
        m_FrameCount = 0;
    }
} // namespace Kans
