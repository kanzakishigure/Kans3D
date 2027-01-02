#include <imgui.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <thread>
#include <GLFW/glfw3.h>
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Asset/Runtime/EngineShaderEnvironment.h"
#include "Kans3D/Asset/Runtime/ShaderCompileCounter.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Asset/Storage/ExportKeys.h"
#include "Kans3D/Audio/AudioEngine.h"
#include "Kans3D/Audio/AudioSystem.h"
#include "Kans3D/Core/Application.h"
#include "Kans3D/Core/Base/RuntimeState.h"
#include "Kans3D/Core/Debug/FatalError.h"
#include "Kans3D/Core/Debug/Profiler.h"
#include "Kans3D/Core/Engine.h"
#include "Kans3D/Core/Events/KeyEvent.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/FileSystem/UserCache.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Core/WindowStartup.h"
#include "Kans3D/ImGui/OffscreenSession.h"
#include "Kans3D/Project/GamePackage.h"
#include "Kans3D/Project/PlayerAssets.h"
#include "Kans3D/Project/PlayerSettings.h"
#include "Kans3D/RHI/Backend.h"
#include "Kans3D/RHI/LoadCounters.h"
#include "Kans3D/RHI/Vulkan/VulkanDevice.h"
#include "Kans3D/Renderer/Camera/GameView.h"
#include "Kans3D/Renderer/Resource/RenderAssetCache.h"
#include "Kans3D/Renderer/Shading/Library/ShaderCook.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFault.h"
#include "Kans3D/Renderer/Shading/Library/ShaderLibrary.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Renderer/View/ViewTarget.h"
#include "Kans3D/Scene/Runtime/ScenePlaySession.h"
#include "Kans3D/Scene/Runtime/ScriptedInput.h"
#include "Kans3D/Scene/Serialization/SceneAssetReferences.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "Startup/StartupLighting.h"
#ifdef _WIN32
#include <shellapi.h>
#include <windows.h>
#include "FileTrace.h"
#include "Kans3D/Plugin/PluginBinary.h"
#include "Startup/StartupWindow.h"
#else
#include "Startup/RendererLogo.h"
#endif

namespace Kans::Player
{
    namespace fs = std::filesystem;
    using Clock  = std::chrono::steady_clock;
    void ApplyMode(GLFWwindow* Handle, WindowState& Window, bool toggle)
    {
        int  count    = 0;
        auto monitors = glfwGetMonitors(&count);
        if (!count)
        {
            // A disconnected Windows session can still have a usable native window.
            CORE_WARN("No monitor detected. Keeping the current window placement.");
            return;
        }
        unsigned                primary = 0;
        std::vector<glm::ivec4> displays;
        for (int i = 0; i < count; ++i)
        {
            if (monitors[i] == glfwGetPrimaryMonitor())
                primary = unsigned(i);
            int x, y;
            glfwGetMonitorPos(monitors[i], &x, &y);
            auto* mode = glfwGetVideoMode(monitors[i]);
            if (!mode)
                throw std::runtime_error("Cannot read display size");
            displays.emplace_back(x, y, mode->width, mode->height);
        }
        if (toggle)
        {
            glm::ivec4 rect;
            glfwGetWindowPos(Handle, &rect.x, &rect.y);
            glfwGetWindowSize(Handle, &rect.z, &rect.w);
            Window.Toggle(SelectMonitor(rect, displays, primary));
        }
        if (Window.Current.Monitor >= displays.size())
            Window.Current.Monitor = primary;
        const auto display = displays[Window.Current.Monitor];
        if (!toggle)
            Window.Position =
                glm::ivec2(display) + (glm::ivec2(display.z, display.w) - glm::ivec2(Window.Current.Size)) / 2;
        if (Window.Current.Mode == GameWindowMode::Windowed)
        {
            glfwSetWindowAttrib(Handle, GLFW_DECORATED, GLFW_TRUE);
            if (!toggle)
            {
                glm::ivec4 work {}, frame {};
                glfwGetMonitorWorkarea(monitors[Window.Current.Monitor], &work.x, &work.y, &work.z, &work.w);
                glfwGetWindowFrameSize(Handle, &frame.x, &frame.y, &frame.z, &frame.w);
                Window.Fit(work, frame);
            }
            glfwSetWindowSize(Handle, int(Window.Current.Size.x), int(Window.Current.Size.y));
            glfwSetWindowPos(Handle, Window.Position.x, Window.Position.y);
            if (Window.Maximized)
                glfwMaximizeWindow(Handle);
            return;
        }
        if (Window.Maximized)
            glfwRestoreWindow(Handle);
        glfwSetWindowAttrib(Handle, GLFW_DECORATED, GLFW_FALSE);
        glfwSetWindowPos(Handle, display.x, display.y);
        glfwSetWindowSize(Handle, display.z, display.w);
    }

    class Game final : public Layer
    {
    public:
        Game(ProjectConfig     config,
             fs::path          scene,
             WindowState       settings,
             bool              background,
             unsigned          frames,
             Clock::time_point start) :
            Layer("Game"), Config(std::move(config)), Path(std::move(scene)), Window(settings), Background(background),
            Limit(frames), Start(start)
        {}

        nlohmann::json      Scripted;
        bool                ReportFrames = false;
        std::vector<double> Intervals;
        uint64_t            PlayingPipelines = 0;
        bool        Done = false;
        std::string Failure;
        Settings    CurrentSettings() const { return Window.Stored; }

#ifdef _WIN32
        std::optional<StartupEvents> StartupPump;
        StartupWindow*               Startup           = nullptr;
#else
        std::optional<RendererLogo> Logo;
#endif
        StartupTask<Ref<Scene>>           SceneRead;
        StartupTask<EnvironmentPixels>    EnvironmentRead;
        bool                              WaitingForMinimum = false;
        std::shared_ptr<const YAML::Node> Document;
        std::shared_ptr<PipelineLibrary>  Pipelines;

        void Prepare()
        {
            auto startPlugins = [this](const PluginResolution& resolution, bool packaged = false) {
                const std::atomic<bool>* closed = nullptr;
#ifdef _WIN32
                if (Startup)
                    closed = &Startup->Closed;
                if (closed && closed->load())
                    throw OpeningCancelled {};
#endif
                auto error = Plugins.Start(resolution, CompiledRuntimePluginModules(), false, closed, true);
#ifdef _WIN32
                if (error && error->Code == AssetErrorCode::Cancelled)
                    throw OpeningCancelled {};
#endif
                if (error && packaged)
                    throw std::runtime_error(error->Message);
                if (error)
                    CORE_ERROR("{}", error->Message);
            };
#ifdef _WIN32
            if (auto game = GamePackage::Active())
            {
                Pipelines = game->LoadShaders();
                startPlugins(game->Plugins, true);
                auto source = [game, root = Config.RootDirectory](const fs::path& path) {
                    return game->Reader.Read(path.lexically_normal().lexically_relative(root).generic_u8string(),
                                             PackageKind::Scene);
                };
                Document = Require(SceneSerializer::ReadBytesChecked(Path, source(Path)), Path);
                Session.SetSceneSource(source);
                AssetManagerSpecification spec;
                spec.Target = "vulkan12";
                Assets      = CreateScope<AssetManager>(
                    CreateRef<PackageAssetProvider>(game->Reader), game->Reader.Registry(), spec);
                Assets->IndexModels(game->Models);
                Assets->IndexPaths(game->ScriptPaths);
                return;
            }
#endif
            auto resolution =
                DiscoverPlugins(EnginePluginDirectory(), Config.RootDirectory / "Plugins", Config.Plugins);
            startPlugins(resolution);
            Document           = Require(SceneSerializer::ReadChecked(Path), Path);
            static const ModuleIndex modules {
#include "ModuleIndex.inc"
            };
            Assets = OpenAssets(Config, CollectSceneAssetReferences(*Document), &Plugins, &resolution, &modules);
            const auto scripts = Config.RootDirectory / "Scripts";
            if (fs::exists(scripts / "GameScripts.csproj"))
            {
#ifdef _WIN32
                if (_wgetenv(L"KANS_PLAYER_NATIVE_SCRIPTS"))
                    return;
#endif
                Assembly = scripts / "bin/Debug/net10.0/GameScripts.dll";
                if (!fs::is_regular_file(Assembly))
                    throw std::runtime_error("Build the game scripts in the editor. " + Assembly.u8string());
            }
        }

        void OnAttach() override
        {
            auto& window = Application::Get().GetWindow();
            Handle       = static_cast<GLFWwindow*>(window.GetNativeWindow());
            if (!Limit)
            {
                window.SetVSync(Window.Current.VSync);
#ifdef _WIN32
                if (!Startup)
#endif
                {
                    ApplyMode(Handle, Window, false);
                    glfwShowWindow(Handle);
                }
                CORE_INFO("Game window in {} ms", std::chrono::duration<double, std::milli>(Clock::now() - Start).count());
                Log::Flush();
            }
            KansFileSystem::SetProject(Config);
        }

        void OnDetach() override
        {
#ifdef _WIN32
            StartupPump.reset();
            if (Startup)
                Startup->Splash.Image = {};
#else
            Logo.reset();
            // At most one read is in flight. Join it before releasing scripts and assets.
            try
            {
                if (SceneRead.Pending())
                    SceneRead.Finish();
                if (EnvironmentRead.Pending())
                {
                    auto pixels = EnvironmentRead.Finish();
                    if (pixels.Error)
                        CORE_WARN("{}", *pixels.Error);
                }
            }
            catch (const std::exception& error)
            {
                CORE_WARN("Startup failed during close. {}", error.what());
            }
#endif
            Cancelled->store(true);
            if (Cooking.valid())
                Cooking.wait();
            if (Session.IsActive())
                Session.Discard(*World);
            if (Graphics)
                Graphics->GetDevice()->WaitIdle();
        }

        void OnMinimized() override
        {
            Release();
            if (Suspended)
                return;
            Suspended = true;
            Session.Pause();
            if (auto* audio = AudioSystem::Get())
                audio->SuspendOutput(true);
        }

        void OnEvent(Event& event) override
        {
            if (event.GetEventType() == EventType::KeyPressed || event.GetEventType() == EventType::KeyReleased)
            {
                const auto& key = static_cast<KeyEvent&>(event);
                if (key.GetKeyCode() == KeyCode::Enter &&
                    (ShortcutHeld ||
                     (event.GetEventType() == EventType::KeyPressed &&
                      (glfwGetKey(Handle, GLFW_KEY_LEFT_ALT) || glfwGetKey(Handle, GLFW_KEY_RIGHT_ALT)))))
                {
                    if (!ShortcutHeld)
                        ToggleRequested = true;
                    ShortcutHeld  = event.GetEventType() == EventType::KeyPressed;
                    event.Handled = true;
                    return;
                }
            }
            // GLFW can deliver the activating click before the next update samples focus.
            if (Ready && (event.IsInCategory(EventCategoryKeyboard) || event.IsInCategory(EventCategoryMouse)) &&
                (Limit || glfwGetWindowAttrib(Handle, GLFW_FOCUSED)))
            {
                if (!Input.GameFocused && event.GetEventType() == EventType::MouseButtonPressed)
                {
                    double x, y;
                    glfwGetCursorPos(Handle, &x, &y);
                    Input.Pointer = {float(x), float(y)};
                }
                if (!ScriptInput::CursorLocked() || event.GetEventType() != EventType::MouseMoved)
                    Input.Feed(event);
                event.Handled = true;
            }
        }

        void OnUpdate(TimeStep delta) override
        {
            try
            {
                Tick(delta);
            }
            catch (const std::exception& error)
            {
#ifdef _WIN32
                if (Startup && Startup->Closed)
                {
                    Finish();
                    return;
                }
#endif
                Failure = error.what();
                Finish();
            }
        }

        void OnImGuiRender() override
        {
            auto*      list   = ImGui::GetBackgroundDrawList();
            const auto extent = ImGui::GetIO().DisplaySize;
            if (Ready || PendingFrame)
            {
                if (Black)
                {
                    list->AddRectFilled({0, 0}, extent, IM_COL32_BLACK);
                    return;
                }
                list->AddImage(static_cast<ImTextureID>(Target->GetOutput(0)), {0, 0}, extent, {0, 1}, {1, 0});
                if (HasSplash())
                {
                    const float elapsed = First == Clock::time_point {} ?
                                              0.f :
                                              std::chrono::duration<float>(Clock::now() - First).count();
                    if (elapsed < .3f)
                        DrawSplash(1.f - elapsed / .3f);
                    else
                    {
#ifdef _WIN32
                        Startup->Finish();
                        Startup = nullptr;
#else
                        Logo.reset();
#endif
                        CORE_INFO("Splash finished");
                        Log::Flush();
                    }
                }
                if (First == Clock::time_point {})
                    Application::Get().SubmitPostFrame([this] {
                        StartupEvents::Poll();
                        // An out-of-date swapchain can drop this image. Retry on the next draw.
                        if (!Limit && !RenderHardware::VulkanWindowPresented(Application::Get().GetWindow()))
                        {
                            PendingFrame.reset();
                            return;
                        }
#ifdef _WIN32
                        if (Startup && (Startup->Closed || ToggleRequested ||
                                        !Advance(glfwGetWindowAttrib(Handle, GLFW_ICONIFIED),
                                                 glfwGetWindowAttrib(Handle, GLFW_FOCUSED),
                                                 Background)))
                        {
                            PendingFrame.reset();
                            return;
                        }
                        if (Startup)
                            Startup->Presented();
                        StartupPump.reset();
#endif
                        First = Clock::now();
                        CORE_INFO("First picture in {} ms",
                                  std::chrono::duration<double, std::milli>(First - Start).count());
                        if (PendingFrame)
                        {
                            try
                            {
                                BeginPlay(*PendingFrame);
                                PendingFrame.reset();
                            }
                            catch (const std::exception& error)
                            {
                                Failure = error.what();
                                Finish();
                                return;
                            }
                        }
                        if (Staged && Later.Records().empty())
                            DrainGraphics = RenderHardware::StartBackgroundGraphics(*Graphics->GetDevice());
                        if (ReportFrames || !Limit)
                        {
                            CORE_INFO("Export ready {}", R"({"firstFrame":true})");
                            Log::Flush();
                        }
                        if (ReportFrames)
                            PreviousFrame = First;
                        else if (Limit)
                            CountFrame();
                    });
#ifndef KS_DIST
#ifdef _WIN32
                if (auto game = GamePackage::Active())
                {
                    if (!game->Development)
                        return;
                    auto status = std::to_string(int(ImGui::GetIO().Framerate)) + " FPS";
                    list->AddText({12, 32}, IM_COL32_WHITE, status.c_str());
                    if (auto entries = Log::Since(LogPosition); !entries.empty())
                    {
                        LogPosition = entries.back().Position;
                        LastMessage = entries.back().Text;
                    }
                    list->AddText({12, 52}, IM_COL32_WHITE, LastMessage.c_str());
                }
#endif
                if (const auto message = ShaderFaultMessage(); !message.empty())
                    list->AddText({12, 12}, IM_COL32(255, 176, 72, 255), message.c_str());
#endif
                return;
            }
#ifdef _WIN32
            if (Startup && (Startup->Closed || Startup->Animating()))
            {
                RenderHardware::DeferVulkanWindowPresentation(Application::Get().GetWindow());
                Shown = true;
                return;
            }
#endif
            if (HasSplash())
            {
                DrawSplash(1.f);
                Application::Get().SubmitPostFrame([this] {
                    if (!RenderHardware::VulkanWindowPresented(Application::Get().GetWindow()))
                        return;
#ifdef _WIN32
                    Startup->Presented();
#else
                    if (Logo)
                        Logo->Presented();
#endif
                });
            }
            else
                list->AddRectFilled({0, 0}, extent, IM_COL32_BLACK);
            Shown = true;
        }

    private:
        bool HasSplash() const
        {
#ifdef _WIN32
            return Startup != nullptr;
#else
            return Logo.has_value();
#endif
        }

        void DrawSplash(float opacity)
        {
#ifdef _WIN32
            Startup->Resize();
            Startup->Splash.Draw({}, opacity);
#else
            try
            {
                Logo->Draw(opacity);
            }
            catch (const std::exception& error)
            {
                CORE_WARN("Cannot draw the engine logo. {}", error.what());
                Logo.reset();
            }
#endif
        }

        bool MinimumElapsed()
        {
#ifdef _WIN32
            return !Startup || Startup->MinimumElapsed();
#else
            return !Logo || Logo->Finished();
#endif
        }

        void Finish()
        {
            Done = true;
            Application::Get().Close();
        }

        void Release()
        {
            if (!Input.GameFocused)
                return;
            ScenePlaySession::ReleaseInput(Input);
            ScriptInput::Frame(Input, {}, false);
            Input.NextFrame();
        }

        std::shared_ptr<std::atomic<bool>>   Cancelled = std::make_shared<std::atomic<bool>>(false);
        std::future<ShaderCook>              Cooking;
        std::shared_ptr<const ShaderLibrary> Programs;
        std::vector<std::future<void>>       Jobs;
        bool                                 Staged = false;
        Clock::time_point                    NextProgress {};
        std::vector<std::string>             Selected;
        PipelineLibrary                      Later;
        ScenePipelineJobs                    LaterJobs;
        std::function<void()>                DrainGraphics;
        const char*                          Phase     = "Opening game";
        size_t                               Completed = 0, Total = 1;
        uint64_t                             AtPlay = 0;
        Clock::time_point                    Began;
        bool                                 Prepared = false;

#ifndef KANS_COOKED_PLAYER
        ShaderCook CookFolder(const fs::path& file)
        {
            ExportPlan plan;
            plan.Registry = Assets->GetRegistry();
            plan.Picture  = Config.Picture;
            plan.Sorting  = Config.Sorting.Mode;
            ShaderCookingScope scope;
            const bool pluginSprites = Plugins.HasRenderFeatures();
            std::set<AssetID>  pending;
            std::string        identity =
                GetEngineShaderDigest() + (pluginSprites ? "player-16-plugins" : "player-16") +
                std::to_string(unsigned(Config.Sorting.Mode)) +
                std::to_string(unsigned(Config.Picture.Mode)) +
                std::to_string(unsigned(Config.Picture.Filter)) + std::to_string(Config.Picture.SnapCamera);
            {
                if (Cancelled->load())
                    throw std::runtime_error("Shader preparation cancelled");
                auto bytes = ReadProductFile(file, UINT64_MAX);
                if (auto error = std::get_if<AssetError>(&bytes))
                {
                    throw std::runtime_error(file.u8string() + ": " + error->Message);
                }
                auto document = SceneSerializer::ReadBytesChecked(file, std::get<0>(bytes));
                if (auto error = std::get_if<AssetError>(&document))
                {
                    throw std::runtime_error(file.u8string() + ": " + error->Message);
                }
                const auto& node = *std::get<0>(document);
                for (const YAML::Node row : node["Entities"])
                    if (row["PrefabInstanceComponent"])
                    {
                        auto scene    = Require(SceneSerializer::DeserializeNodeChecked(node), file);
                        auto provider = Require(
                            LooseFileAssetProvider::Open(Config.RootDirectory / Config.CacheDirectory / "Products"),
                            file);
                        AssetManagerSpecification spec;
                        spec.Target = "vulkan12";
                        AssetManager local(provider, plan.Registry, spec);
                        plan.Instances[file] = ResolveSceneRequirements(*scene, local);
                        break;
                    }
                const auto roots = CollectSceneAssetReferences(node);
                pending.insert(roots.begin(), roots.end());
                identity += ComputeContentDigest(std::get<0>(bytes));
                plan.Entries.push_back({"Scene", file.u8string(), {}, 0, {}, file});
            }
            std::set<AssetID> visited;
            while (!pending.empty())
            {
                const auto id = *pending.begin();
                pending.erase(pending.begin());
                if (!visited.insert(id).second || IsBuiltinAsset(id))
                    continue;
                if (auto product = plan.Registry->Find(id, "vulkan12"))
                {
                    identity += id.ToString() + product->Location.ContentDigest;
                    plan.Entries.push_back({"Product", product->Location.RelativeFile.ToString(), {}, 0, id});
                    const auto& deps = product->Metadata.Dependencies;
                    pending.insert(deps.begin(), deps.end());
                }
            }
            const auto directory    = UserDirectory(Config.Name) / "Cache";
            const auto key          = ComputeContentDigest(identity.data(), identity.size());
            const auto libraryFile  = directory / (key + ".shaders");
            const auto pipelineFile = directory / (key + ".pipelines");
            if (auto modules = ReadUserCacheEntry(libraryFile, SIZE_MAX))
                if (auto records = ReadUserCacheEntry(pipelineFile, SIZE_MAX))
                    try
                    {
                        ShaderCook cached;
                        cached.Library   = ShaderLibrary::Decode(*modules);
                        cached.Pipelines = PipelineLibrary::Decode(*records, cached.Library);
                        return cached;
                    }
                    catch (const std::invalid_argument& error)
                    {
                        CORE_WARN("Rebuilding shader cache: {}", error.what());
                    }
            auto root = Config.RootDirectory / Config.CacheDirectory / "Products";
            if (!fs::exists(root))
                root = Config.RootDirectory;
            ShaderCook cook;
            cook.PluginSprites = pluginSprites;
            cook.Cancel = [this] { return Cancelled->load(); };
            cook.Game(plan, *Require(LooseFileAssetProvider::Open(root), root));
            for (const auto& warning : cook.Warnings)
                CORE_WARN("{}", warning);
            cook.Cancel = {};
            if (!Cancelled->load() && (!WriteUserCacheEntry(libraryFile, cook.Library.Encode()) ||
                                       !WriteUserCacheEntry(pipelineFile, cook.Pipelines.Encode())))
                CORE_WARN("Cannot save shaders in {}", directory.u8string());
            return cook;
        }
#endif
        void SetPhase(const char* phase)
        {
            if (std::string_view(Phase) == phase)
                return;
            Phase = phase;
            CORE_INFO("{}", Phase);
            if (ReportFrames)
                CORE_INFO("Export phase {}", Phase);
            Log::Flush();
        }

        void PrepareGraphics()
        {
            if (!Graphics)
            {
                Began    = Clock::now();
                Graphics = Renderer::Acquire();
                RenderHardware::RetainPlayerPipelines(*Graphics->GetDevice());
                Programs = GetShaderLibrary();
#ifndef KANS_COOKED_PLAYER
                if (!Programs)
                {
                    SetPhase("Preparing shaders");
                    Cooking = std::async(std::launch::async, [this] { return CookFolder(Path); });
                    return;
                }
#endif
            }
#ifndef KANS_COOKED_PLAYER
            if (Cooking.valid())
            {
                if (Cooking.wait_for(std::chrono::milliseconds(5)) != std::future_status::ready)
                    return;
                auto cooked = Cooking.get();
                Programs    = std::make_shared<ShaderLibrary>(std::move(cooked.Library));
                SetShaderLibrary(Programs);
                Session.SetScenePreparation([this](const fs::path& file) {
                    auto previous = GetShaderLibrary();
                    return std::async(
                        std::launch::async, [this, previous, file]() -> ScenePlaySession::PollPreparation {
                            auto next    = std::make_shared<ShaderCook>(CookFolder(file));
                            auto library = std::make_shared<ShaderLibrary>(std::move(next->Library));
                            library->Include(*previous);
                            // The ticket invokes this continuation on the device owner.
                            auto jobs = std::make_shared<std::vector<std::future<void>>>();
                            return [this, next, library, jobs](bool wait) mutable {
                                if (next)
                                {
                                    *jobs = next->Pipelines.Prepare(*Graphics->GetDevice(), library, Cancelled);
                                    next.reset();
                                }
                                for (auto& job : *jobs)
                                    if (job.valid())
                                    {
                                        if (!wait && job.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                                            return false;
                                        job.get();
                                    }
                                SetShaderLibrary(library);
                                return true;
                            };
                        });
                });
                Pipelines = std::make_shared<PipelineLibrary>(std::move(cooked.Pipelines));
            }
#endif
            auto& device = *Graphics->GetDevice();
            if (Pipelines)
            {
#ifdef _WIN32
                if (GamePackage::Active())
                {
                    CORE_INFO("Package inventory {} recipes", Pipelines->Records().size());
                    Later  = Pipelines->TakeLater();
                    Staged = true;
                }
#endif
                Jobs = Pipelines->Prepare(device, Programs, Cancelled, Staged ? &Selected : nullptr, Staged);
                Pipelines.reset();
                SetPhase("Preparing graphics");
                Total = Jobs.size();
                CORE_INFO("Selected {} startup recipes", Staged ? Selected.size() : Total);
                // GLFW enumerates controllers on the first query. Let that overlap compilation
                // instead of blocking the first gameplay update. No input state is consumed.
                StartupEvents::Poll();
                const auto scan = Clock::now();
                glfwJoystickPresent(GLFW_JOYSTICK_1);
                if (ReportFrames || LoadingWindow())
                {
                    CORE_INFO("Controller discovery in {} ms",
                              std::chrono::duration<double, std::milli>(Clock::now() - scan).count());
                    Log::Flush();
                }
            }
            // Bound the total wait per loading frame, including when VSync is off.
            const auto pollUntil = Clock::now() + std::chrono::milliseconds(5);
            for (auto& job : Jobs)
                if (job.valid() && job.wait_until(pollUntil) == std::future_status::ready)
                {
                    job.get();
                    ++Completed;
                }
            if (Completed < Jobs.size())
                return;
            if (!Staged)
                RenderHardware::FlushVulkanPipelineCache(device);
            CORE_INFO("Prepared {} pipelines in {} ms",
                      RenderHardware::RetainedPlayerPipelineCount(device),
                      std::chrono::duration<double, std::milli>(Clock::now() - Began).count());
            SetPhase("Loading scene");
            Completed     = 0;
            Total         = 100;
            AtPlay        = RenderHardware::RetainedPlayerPipelineCount(device);
            CompilerCalls = ShaderCompilerCalls.load();
#ifdef _WIN32
            if (GamePackage::Active())
                CheckPackagedPipelines();
#endif
            Prepared = true;
            Programs.reset();
        }

        Kans::Window* LoadingWindow() const { return HasSplash() ? &Application::Get().GetWindow() : nullptr; }

        bool DrawWhileLoading() const
        {
#ifdef _WIN32
            return false; // The native painter already runs independently.
#else
            return Logo.has_value();
#endif
        }

        void Load()
        {
            if (!SceneRead.Pending())
                AudioSystem::LoadProjectBusLayout(Config, *Assets);
            auto read = [this] {
#ifdef _WIN32
                if (auto game = GamePackage::Active();
                    game && game->Backend != ScriptBackend::Disabled &&
                    (!ScriptEngine::IsInitialized() || (game->Backend == ScriptBackend::CoreCLR &&
                                                        !ScriptEngine::LoadAppAssemblyBytes(game->Assemblies))))
                    throw std::runtime_error(ScriptEngine::GetLastError());
                if (!GamePackage::Active() && _wgetenv(L"KANS_PLAYER_NATIVE_SCRIPTS") && !ScriptEngine::IsInitialized())
                    throw std::runtime_error(ScriptEngine::GetLastError());
#endif
                if (!Assembly.empty() && (!ScriptEngine::IsInitialized() || !ScriptEngine::LoadAppAssembly(Assembly)))
                    throw std::runtime_error(Assembly.u8string() + ": " + ScriptEngine::GetLastError());
                return Require(SceneSerializer::DeserializeNodeChecked(*Document), Path);
            };
            if (DrawWhileLoading() || SceneRead.Pending())
            {
                if (!SceneRead.Poll(read, World))
                    return;
            }
            else
                World = RunStartupWork(LoadingWindow(), read);
            Document.reset();
#ifdef _WIN32
            if (Startup && Startup->Closed)
                return;
#endif
            Target   = std::make_unique<ViewTarget>(Graphics->GetDevice());
#ifdef _WIN32
            if (GamePackage::Active())
                Plugins.InstallPlayerPipelines(Features, Startup ? &Startup->Closed : nullptr);
#endif
            RegisterGameFeatures(Features);
            Plugins.InstallRenderFeatures(Features);
            Cache = Graphics->AcquireAssetCache(*Assets);
            if (Staged)
            {
                Cache->SetAsyncMaterialPipelines(true);
                // Optional Standard specializations can run after the first picture.
                Cache->ForceStandardUber = true;
            }
            World->SetAudioEngine(AudioSystem::Get());
            World->SetPrefabAssetManager(Assets.get());
            auto& world = World->GetRenderWorld();
            world.SetAssetManager(Assets.get());
            world.EnvironmentRoot = Config.RootDirectory;
            world.EnvironmentPath = KansFileSystem::GetResoucesFolder() / "Environment/sea_of_clouds_2k.hdr";
            World->BeginLoad(Graphics->GetDevice());
            Session.SetProjectRoot(Config.RootDirectory);
            Session.SetInitialScene(Path);
        }

        void Observe(const SceneLoadState& state)
        {
            using RenderHardware::LoadCounters;
            const auto finished  = LoadCounters::Finished.load();
            const auto compiling = LoadCounters::Queued.load() - finished;
            const auto stats     = Cache->GetTextureStreamingStats();
            const auto uploaded  = LoadCounters::Uploaded.load();
            const auto resident  = Assets->GetResidentCount();
            const auto message   = fmt::format("{} {}{}{}; {} pipelines open ({} compiled), {} uploads open "
                                               "({} bytes pending, {} resources submitted, {} assets ready)",
                                             Path.u8string(),
                                             Lighting ? "first render" : "scene load",
                                             state.Describe(),
                                             state.PreparingRayMaterials ? " preparing ray materials" : "",
                                             compiling,
                                             finished,
                                             stats.PendingUploads,
                                             stats.PendingBytes,
                                             uploaded,
                                             resident);
            Completed            = size_t(100 * Watch.Observe(Clock::now(),
                                                              message,
                                                              state.PendingCount() + compiling + stats.PendingUploads,
                                                              finished + uploaded + resident));
        }

        void BeginPlay(const FrameStatistics& stats)
        {
            Plugins.FinishPlayerPipelines(Features);
            if (Staged)
            {
                Cache->ForceStandardUber = false;
            }

            Session.PlayLoaded(*World);
            if (!Session.IsActive())
                throw std::runtime_error(Session.GetLastUpdateError() + ImportHint);
#ifdef _WIN32
            // Offscreen captures have no window event pump. Use the same device as editor play tests.
            if (Limit && !ReportFrames && _wgetenv(L"KANS_PLAYER_TEST_SPACE"))
            {
                using InputEvent = ScenePlaySession::DeviceEvent;
                TestDevice       = std::make_shared<int>(0);
                Session.QueueInput(TestDevice,
                                   {{InputEvent::Kind::Key, .03f, int(KeyCode::Space), {1, 0}},
                                    { InputEvent::Kind::Key,
                                      .08f,
                                      int(KeyCode::Space),
                                      {0, 0} }});
            }
#endif
            if (!Scripted.is_null())
            {
                TestDevice = std::make_shared<int>(0);
                QueueScriptedInput(Session, Scripted, TestDevice);
                CORE_INFO("Queued {} input events", Scripted.size());
            }
            PlayingPipelines = MissingPipelineCount();
            Ready            = true;
            Session.RecordRender(stats);
        }

        void Tick(TimeStep delta)
        {
            if (!Shown)
                return;
#ifdef _WIN32
            if (Startup && Startup->Closed)
            {
                Finish();
                return;
            }
#endif
            const bool focused = Limit || glfwGetWindowAttrib(Handle, GLFW_FOCUSED);
            if (!focused)
                Release();
            if (!Advance(glfwGetWindowAttrib(Handle, GLFW_ICONIFIED), focused, Background))
            {
                OnMinimized();
                return;
            }

            int w, h, px, py;
            glfwGetWindowSize(Handle, &w, &h);
            glfwGetFramebufferSize(Handle, &px, &py);
            if (w <= 0 || h <= 0 || px <= 0 || py <= 0)
            {
                OnMinimized();
                return;
            }
            if (Window.Current.Mode == GameWindowMode::Windowed)
            {
                Window.Maximized = glfwGetWindowAttrib(Handle, GLFW_MAXIMIZED) != 0;
                if (!Window.Maximized)
                {
                    Window.Resize({w, h});
                    glfwGetWindowPos(Handle, &Window.Position.x, &Window.Position.y);
                }
            }
            if (Suspended)
            {
                Suspended = false;
                Watch.Restart(Clock::now());
                if (auto* audio = AudioSystem::Get())
                    audio->SuspendOutput(false);
            }
            if (ToggleRequested)
            {
                ToggleRequested = false;
                ApplyMode(Handle, Window, true);
                return;
            }

            if (ReportFrames && !Ready && Clock::now() >= NextProgress)
            {
                if (NextProgress == Clock::time_point {})
                    CORE_INFO("Export phase {}", Phase);
                CORE_INFO("Export progress {} {}/{}", Phase, Completed, Total);
                Log::Flush();
                NextProgress = Clock::now() + std::chrono::seconds(2);
            }
            if (!Prepared)
            {
                PrepareGraphics();
                return;
            }
            if (!World)
            {
                Load();
                return;
            }
            auto& world = World->GetRenderWorld();
            if (!Lighting)
            {
                if (!EnvironmentRead.Pending())
                {
                    World->PumpLoad(Clock::now() + std::chrono::milliseconds(4));
                    const auto load = World->GetLoadState();
                    if (load.HasFailures())
                        throw std::runtime_error(Path.u8string() + ": " + load.Describe() + ImportHint);
                    if (!load.IsReady())
                    {
                        Observe(load);
                        return;
                    }
                    if (LoadingWindow())
                        SetPhase("Preparing lighting");
                }
                auto* task = DrawWhileLoading() || EnvironmentRead.Pending() ? &EnvironmentRead : nullptr;
                Lighting   = PrepareStartupLighting(world, *Graphics, LightingPath, LoadingWindow(), task);
                if (EnvironmentRead.Pending())
                    return;
                if (!Lighting)
                    throw std::runtime_error("Cannot prepare " + LightingPath.u8string());
                Watch    = {};
                return;
            }
            if (WaitingForMinimum && !MinimumElapsed())
            {
#ifdef _WIN32
                // There is no swapchain wait while the native painter owns this frame.
                if (Startup->Animating())
                    Application::Get().GetWindow().WaitEvents(.008);
#endif
                return;
            }
            const glm::uvec2 size(px, py);
            World->OnViewportResize(size.x, size.y);
            const glm::vec2  logical(w, h);
            const UIViewport viewport {{0, 0}, logical, glm::vec2(size) / logical, Handle};
            if (Ready)
            {
                if (First != Clock::time_point {} && !Later.Records().empty())
                {
                    LaterJobs = Later.PrepareScenes(*Graphics->GetDevice(), GetShaderLibrary(), Cancelled);
                    Selected.insert(Selected.end(), LaterJobs.Selected.begin(), LaterJobs.Selected.end());
                    std::sort(Selected.begin(), Selected.end());
                    Selected.erase(std::unique(Selected.begin(), Selected.end()), Selected.end());
                    CORE_INFO("Selected {} distinct recipes across scenes", Selected.size());
                    Later = {};
                    Session.SetScenePreparation([this](const fs::path& file) {
                        const auto path = file.lexically_relative(Config.RootDirectory).generic_u8string();
                        std::promise<ScenePlaySession::PollPreparation> ticket;
                        // Keep rendering the current world until the requested scene alone is ready.
                        ticket.set_value([this, path](bool) { return LaterJobs.Ready(path); });
                        return ticket.get_future();
                    });
                }
                Input.GameFocused = focused;
                ScriptInput::AllowCursorCapture(focused);
                Input.PointerInside = focused && !ScriptInput::CursorLocked() && viewport.Contains(Input.Pointer);
                // The preceding application frame includes work done before the splash began fading.
                if (!Limit && !ReportedPlay && First != Clock::time_point {})
                    delta = TimeStep(
                        glm::min(delta.GetSeconds(), std::chrono::duration<float>(Clock::now() - First).count()));
                Session.Update(*World, Resume(Session, *World, delta), Input, viewport);
                Input.NextFrame();
                if (ScriptInput::TakeQuit())
                    Finish();
                if (!Session.IsActive())
                    throw std::runtime_error(Session.GetLastUpdateError());
            }
            if (!Ready)
                SetPhase("Rendering first picture");
            if (!Ready)
                StartupEvents::Poll();
            auto view = PlayerView(*World, size, Session.GetPlayTime(), Cache, Features, *Lighting, LightingPath);
            if (!view)
            {
                if (!Ready)
                    throw std::runtime_error(Path.u8string() + ": The scene needs an active primary camera");
                if (!Black)
                    CORE_WARN("No active camera in {}. Showing black.", Path.u8string());
                Black = true;
                CountFrame();
                return;
            }
            if (!Ready)
                StartupEvents::Poll();
            Black       = false;
            auto result = Graphics->Render(world, *view, *Target);
            if (!Ready)
            {
                // A queued emitter can spawn on the first simulation tick. Let its pipeline
                // finish alongside the visible materials before handing control to the player.
                using RenderHardware::LoadCounters;
                if (!result.Complete || (Staged && LoadCounters::Finished.load() != LoadCounters::Queued.load()))
                {
                    if (ReportFrames && MissingShaderCount())
                        throw std::runtime_error(ShaderFaultMessage());
                    auto load = World->GetLoadState();
                    load.Assets.Items.insert(result.MissingAssets.Items.begin(), result.MissingAssets.Items.end());
                    if (load.HasFailures())
                        throw std::runtime_error(Path.u8string() + ": " + load.Describe() + ImportHint);
                    Observe(load);
                    return;
                }
                if (!WaitingForMinimum && !Limit)
                    CORE_INFO("First scene ready");
                WaitingForMinimum = !MinimumElapsed();
                if (WaitingForMinimum)
                    return;
                if (LoadingWindow())
                    SetPhase("Saving pipeline cache");
                StartupEvents::Poll();
                RenderHardware::FlushVulkanPipelineCache(*Graphics->GetDevice());
                const auto count = RenderHardware::RetainedPlayerPipelineCount(*Graphics->GetDevice());
                if (Limit)
                    CORE_INFO("{} pipelines created while loading the scene ({} missing from package)",
                              count - AtPlay, MissingPipelineCount());
                if (HasSplash())
                {
                    PendingFrame = std::move(result.FrameStats);
                    return;
                }
                BeginPlay(result.FrameStats);
                return;
            }
#ifdef _WIN32
            // The packaging trial checks the actual player target. Read back only
            // on explicit request, after loading and outside measured play runs.
            if (Limit && Frames + 1 == Limit && !ReportFrames)
                if (const auto* file = _wgetenv(L"KANS_PLAYER_TEST_RGBA"))
                {
                    namespace RH      = RenderHardware;
                    auto&      device = *Graphics->GetDevice();
                    const auto bytes  = size_t(size.x) * size.y * 4;
                    auto       buffer =
                        device.CreateBuffer({bytes, RH::BufferUsage::CopyDestination, RH::MemoryUsage::Readback});
                    auto commands = device.CreateCommandList();
                    commands->CopyTextureToBuffer(Target->GetColors().at(0), {}, buffer);
                    device.Submit(commands);
                    device.WaitIdle();
                    auto          pixels = buffer->Read(0, bytes);
                    std::ofstream output(fs::path(file), std::ios::binary);
                    if (!output.write(reinterpret_cast<const char*>(pixels.data()), bytes))
                        throw std::runtime_error("Cannot save the player test frame.");
                }
#endif
            Session.RecordRender(result.FrameStats);
            if (!Limit && !ReportedPlay && First != Clock::time_point {})
            {
                ReportedPlay = true;
                CORE_INFO("First playable frame in {} ms",
                          std::chrono::duration<double, std::milli>(Clock::now() - Start).count());
                Log::Flush();
            }
            CountFrame();
        }

        std::optional<FrameStatistics> PendingFrame;
        bool                           ReportedPlay = false;
        Clock::time_point PreviousFrame;
        double            LongestFrame  = 0;
        uint64_t          CompilerCalls = 0;

        void CountFrame()
        {
            if (Limit)
            {
                const auto now = Clock::now();
                if (ReportFrames)
                    Intervals.push_back(std::chrono::duration<double, std::milli>(now - PreviousFrame).count());
                if ((Frames || ReportFrames) && now - First <= std::chrono::seconds(60))
                {
                    const double elapsed = std::chrono::duration<double, std::milli>(now - PreviousFrame).count();
                    if (elapsed > LongestFrame)
                        LongestFrame = elapsed;
                }
                if (Frames == (ReportFrames ? 0u : 1u))
                    CORE_INFO("First playable frame in {} ms",
                              std::chrono::duration<double, std::milli>(now - Start).count());
                PreviousFrame = now;
            }
            if (Limit && (++Frames == Limit || Done))
            {
                if (ReportFrames)
                {
                    // Validate even recipes for scenes the check never entered. Keep this wait outside frame timing.
                    // Drain on the device owner. On failure the promise wakes the reporter before we join it.
                    std::future<void>  reporter;
                    std::promise<void> done;
                    reporter =
                        std::async(std::launch::async,
                                   [stop = done.get_future(), before = RenderHardware::LoadCounters::Finished.load()] {
                                       uint64_t reported = 0;
                                       while (stop.wait_for(std::chrono::seconds(2)) == std::future_status::timeout)
                                       {
                                           const auto completed =
                                               RenderHardware::LoadCounters::Finished.load() - before;
                                           if (completed > reported)
                                           {
                                               reported = completed;
                                               CORE_INFO("Export progress Checking pipelines {}", completed);
                                               Log::Flush();
                                           }
                                       }
                                   });
                    if (DrainGraphics)
                        DrainGraphics();
                    if (LaterJobs.Drain)
                        LaterJobs.Drain();
                    for (const auto& ticket : LaterJobs.All)
                        ticket.wait();
                    while (RenderHardware::LoadCounters::Finished.load() < RenderHardware::LoadCounters::Queued.load())
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    done.set_value();
                    reporter.get();
                    auto stats = nlohmann::json {
                        {"frames", Frames},
                        {"firstFrameMs", std::chrono::duration<double, std::milli>(First - Start).count()},
                        {"frameTimesMs", Intervals},
                        {"missingShaderVariants", MissingShaderCount()},
                        {"queuedInputEvents", Scripted.size()},
                        {"inputEvents", Session.DeliveredInputs()},
                        {"missingPipelines", MissingPipelineCount()},
                        {"failedPipelines", FailedPipelineCount()},
                        {"pipelinesDuringPlay", MissingPipelineCount() - PlayingPipelines},
                        {"shaderCompilerCalls", ShaderCompilerCalls.load() - CompilerCalls}};
                    if (auto counts = UnannouncedPluginPipelines(); !counts.empty())
                        stats["unannouncedPluginPipelines"] = counts;
                    CORE_INFO("Export check {}", stats.dump());
                }
                CORE_INFO("Longest frame in the first minute: {} ms", LongestFrame);
#ifdef _WIN32
                if (auto game = GamePackage::Active())
                    CORE_INFO("Resident shader modules: {} bytes", game->ShaderBytes->load());
#endif
                CORE_INFO("{} shader compiler calls since preparation", ShaderCompilerCalls.load() - CompilerCalls);
                CORE_INFO("{} pipelines created during play", MissingPipelineCount());
                auto& device = *Graphics->GetDevice();
                CORE_INFO("{} background material specializations",
                          RenderHardware::VulkanPipelineCount(device) -
                              RenderHardware::RetainedPlayerPipelineCount(device));
                CORE_INFO("{} frames, {} ms per frame",
                          Frames,
                          std::chrono::duration<double, std::milli>(PreviousFrame - First).count() /
                              (ReportFrames ? Frames : (Frames > 1 ? Frames - 1 : 1)));
                if (!Done)
                    Finish();
            }
        }

        ProjectConfig            Config;
        fs::path                 Path, Assembly, LightingPath;
        WindowState              Window;
        LoadingProgress          Watch;
        bool                     Background;
#if defined(_WIN32) && !defined(KS_DIST)
        uint64_t                 LogPosition = 0;
        std::string              LastMessage;
#endif
        unsigned                 Limit, Frames = 0;
        Clock::time_point        Start, First;
        GLFWwindow*              Handle          = nullptr;
        bool                     ToggleRequested = false, Black = false, Suspended = false;
        bool                     Shown = false, Ready = false, ShortcutHeld = false;
        PluginHost               Plugins;
        Scope<AssetManager>      Assets;
        Ref<Renderer>            Graphics;
        Ref<RenderAssetCache>    Cache;
        Ref<EnvironmentLighting> Lighting;
        Scope<ViewTarget>        Target;
        RenderFeatureSet         Features;
        Ref<Scene>               World;
        ScenePlaySession         Session;
        std::shared_ptr<void>    TestDevice;
        UIInputState             Input;
    };

    int Run(const std::vector<std::string>& args)
    {
        const auto start   = Clock::now();
        const bool testing = std::find(args.begin(), args.end(), "--exit-after-frames") != args.end();
#ifdef _WIN32
        StartupWindow opening;
        bool          trace = false;
#endif
        if (args.size() == 1 && args.front() == "--version")
        {
            std::cout << EngineLabel() << std::endl;
            return 0;
        }
        Log::Init();
        FatalError::SetShowDialog(false);
        fs::path log;
        int      code = 0;
        try
        {
            const auto options = Parse(args);
            std::shared_ptr<PipelineLibrary> descriptions;
            auto                             loadLibrary = [&] {
                if (options.ShaderLibraryFile.empty())
                    return;
                auto library = std::make_shared<ShaderLibrary>(ShaderLibrary::Decode(
                    Require(ReadProductFile(options.ShaderLibraryFile, UINT64_MAX), options.ShaderLibraryFile)));
                auto list    = options.ShaderLibraryFile;
                list.replace_extension(".pipelines");
                if (list != options.ShaderLibraryFile && fs::is_regular_file(list))
                    descriptions = std::make_shared<PipelineLibrary>(
                        PipelineLibrary::Decode(Require(ReadProductFile(list, UINT64_MAX), list), *library));
                SetShaderLibrary(std::move(library));
            };
            if (options.Profile)
            {
#ifdef TRACY_ENABLE
                static ProfilerSession profiler;
#else
                throw std::invalid_argument("This player was built without Tracy profiling");
#endif
            }
            // Destroy the engine workers before the optional profiler.
            static RuntimeWorkerLifetime workers;
            if (!options.LogFile.empty())
                log = fs::absolute(options.LogFile);
            const auto        executable = KansFileSystem::GetExecutableDirectory();
            ScriptInitOptions scripts;
            bool              showLog = true;
            fs::path          file;
            ProjectFile       project;
            ApplicationSpecification spec;
            spec.ConfigPath           = "KansPlayer.ini";
            spec.Titlebar             = TitlebarMode::Native;
            spec.ShowFatalErrorDialog = false;
            spec.Player               = true;
            Scope<Window> initial;
            WindowState   placement {};
            auto          configure = [&](const ProjectFile& metadata) {
                placement.Stored  = Resolve(metadata, UserDirectory(metadata.Name) / "settings.yaml", {});
                placement.Current = placement.Stored.WithOverrides(options);
                spec.Name         = metadata.Name;
                spec.Width        = placement.Current.Size.x;
                spec.Height       = placement.Current.Size.y;
#ifdef _WIN32
                if (!testing)
                {
                    RenderHardware::SetBackend(RenderHardware::ResolveStartupBackend(spec.ConfigPath));
                    initial = Application::OpenWindow(spec);
                    initial->SetEventCallback([](Event&) {});
                    auto handle = static_cast<GLFWwindow*>(initial->GetNativeWindow());
                    ApplyMode(handle, placement, false);
                    opening.Splash.Name = metadata.Name;
                    if (options.TraceFiles)
                    {
                        opening.Splash.Settings.EngineLogo  = false;
                        opening.Splash.Settings.MinimumTime = 0;
                    }
                    opening.Show(handle, start);
                    if (opening.Closed)
                        throw OpeningCancelled {};
                    opening.Prepare(*initial, executable);
                    if (opening.Closed)
                        throw OpeningCancelled {};
                }
#endif
            };
#ifdef _WIN32
            struct ReleasePackage
            {
                ~ReleasePackage() { GamePackage::Activate({}); }
            } releasePackage;
            file = executable / "Game.kpak";
            if (fs::exists(file))
            {
                bool development = false;
                auto key         = ReadPlayerKey(development);
                if (options.TraceFiles)
                {
                    if (!development)
                        throw std::invalid_argument("File tracing requires a Development game");
                    if (!SetEnvironmentVariableW(L"KANS_TRACE_ASSEMBLIES", L"1"))
                        throw std::system_error(
                            GetLastError(), std::system_category(), "Cannot enable assembly reporting");
                    trace = true;
                    FileTrace::Start();
                }
                if (!testing)
                    if (auto metadata = opening.Read())
                        configure(*metadata);
                auto game = RunStartupWork(initial.get(), [&] {
                    loadLibrary();
                    return GamePackage::Open(file, key, development);
                });
                if (opening.Closed)
                    throw OpeningCancelled {};
                FileTrace::Opened(file);
                showLog          = development || options.ExportLog;
                project          = game->Settings;
                scripts.Packaged = true;
                scripts.Backend  = game->Backend;
                if (scripts.Backend == ScriptBackend::NativeAot)
                    scripts.AotLibrary = executable / "KansScripts.dll";
                else if (scripts.Backend == ScriptBackend::CoreCLR)
                {
                    if (trace)
                        CORE_INFO("Managed file trace required");
                    scripts.CoreBytes = std::move(game->Assemblies.at("ScriptCore"));
                    game->Assemblies.erase("ScriptCore");
                    scripts.CoreAssembly = executable / "ScriptCore.dll";
                }
                GamePackage::Activate(game);
            }
            else
#endif
            {
                loadLibrary();
#ifdef KANS_COOKED_PLAYER
                if (!GetShaderLibrary())
                    throw std::invalid_argument("Choose a shader library with --shader-library");
#endif
                if (options.TraceFiles)
                    throw std::invalid_argument("File tracing requires an exported Development game");
                file    = FindProject(options, executable);
                project = Require(LoadProjectFile(file), file);
#ifdef _WIN32
                if (auto library = _wgetenv(L"KANS_PLAYER_NATIVE_SCRIPTS"))
                {
                    scripts.Backend    = ScriptBackend::NativeAot;
                    scripts.AotLibrary = library;
                }
#endif
            }
            const auto data       = UserDirectory(project.Name);
            if (!log.empty())
            {
                const auto relative = fs::weakly_canonical(log).lexically_relative(fs::canonical(file.parent_path()));
                if (!relative.empty() && *relative.begin() != "..")
                {
                    log.clear();
                    throw std::runtime_error("Choose a log file outside the project folder");
                }
            }
#ifdef _WIN32
            showLog |= !opening.Warning.empty();
#endif
            if (showLog && !Log::StartFileLogging(data / "logs", 5, log))
            {
                if (!log.empty())
                    throw std::runtime_error("Cannot open the game log");
                CORE_WARN("Cannot open the game log, continuing with console logging");
            }
#ifdef _WIN32
            if (!opening.Warning.empty())
                CORE_WARN("Cannot load Splash.kpak. {}", opening.Warning);
#endif
            if (!initial)
                configure(project);
            RunStartupWork(initial.get(), [] { FatalError::Install(); });
            const auto& stored   = placement.Stored;
            const auto& settings = placement.Current;
            const auto scene    = options.Scene.empty() ? project.StartupScene : options.Scene;
            if (scene.empty())
                throw std::runtime_error("Choose a startup scene in " + file.u8string());
            fs::current_path(executable);
            OffscreenSession capture;
            struct RestoreSession
            {
                ~RestoreSession() { OffscreenSession::Current = nullptr; }
            } restore;
            if (testing)
            {
                capture.Width             = settings.Size.x;
                capture.Height            = settings.Size.y;
                OffscreenSession::Current = &capture;
            }
#ifdef _WIN32
            constexpr char separator = ';';
#else
            constexpr char separator = ':';
#endif
            const auto* driver = std::getenv("VK_DRIVER_FILES");
            if (driver && *driver && std::string_view(driver).find(separator) == std::string_view::npos &&
                !fs::exists(fs::u8path(driver)))
                throw std::runtime_error(std::string("Missing Vulkan driver manifest: ") + driver);
#ifdef _WIN32
            std::optional<PlayerPluginLibraries> pluginLibraries;
            if (GamePackage::Active())
                pluginLibraries.emplace();
#endif
            auto pending          = std::make_unique<Game>(MakeProjectConfig(file.parent_path(), project),
                                                           file.parent_path() / scene,
                                                           placement,
                                                           project.RunInBackground,
                                                           options.Frames,
                                                           start);
            pending->ReportFrames = options.ExportLog && testing;
            if (!options.InputFile.empty())
            {
                if (!testing)
                    throw std::invalid_argument("Scripted input requires --exit-after-frames");
                auto input = nlohmann::json::parse(std::ifstream(options.InputFile));

                pending->Scripted = input.is_array() ? input : input.at("events");
                if (!pending->Scripted.is_array())
                    throw std::invalid_argument("Expected input events");
            }
            pending->Pipelines = std::move(descriptions);
#ifdef _WIN32
            if (opening.Closed)
                throw OpeningCancelled {};
            if (initial)
                pending->Startup = &opening;
#else
            if (!testing && !options.TraceFiles)
                pending->Logo.emplace();
#endif
            auto identity = RunStartupWork(initial.get(), [&] {
                pending->Prepare();
                return project.Name + GetEngineShaderDigest();
            });
#ifdef _WIN32
            if (auto package = GamePackage::Active())
                identity += package->ShaderIdentity;
            else
#endif
                identity += file.u8string();
            RenderHardware::ConfigurePlayerCache(data / "Cache" / "vulkan", identity);
#ifdef _WIN32
            if (opening.Closed)
                throw OpeningCancelled {};
            if (initial)
            {
                // Device setup and frame-slot waits both happen outside Tick.
                pending->StartupPump.emplace(initial.get());
                CORE_INFO("Starting graphics device");
                Log::Flush();
            }
#endif
            Application app(spec, scripts, std::move(initial));
#ifdef _WIN32
            if (opening.Closed)
                throw OpeningCancelled {};
#endif
            auto*       game = pending.release();
            app.PushLayer(game);
            capture.Run = [game](OffscreenSession::Pump pump) {
                while (!game->Done)
                {
                    pump(1.f / 60.f);
                    if (auto* audio = AudioSystem::Get())
                        audio->Update();
                }
            };
            app.run();
            if (!game->Failure.empty())
                throw std::runtime_error(game->Failure);
            const auto changed = game->CurrentSettings();
            if (!testing && (changed.Size != stored.Size || changed.Mode != stored.Mode ||
                             changed.Monitor != stored.Monitor || changed.VSync != stored.VSync))
                changed.Save(data / "settings.yaml");
        }
#ifdef _WIN32
        catch (const OpeningCancelled&)
        {
            CORE_INFO("Closed while loading");
        }
#endif
        catch (const std::exception& error)
        {
            if (Log::GetFilePath().empty())
            {
                try
                {
                    Log::StartFileLogging(UserDirectory("KansPlayer") / "logs", 5, log);
                }
                catch (const std::exception& loggingError)
                {
                    std::cerr << loggingError.what() << '\n';
                }
            }
            CORE_ERROR("{}", error.what());
            Log::Flush();
            std::string message = std::string(error.what()) + "\nLog: " + Log::GetFilePath().u8string();
#ifdef _WIN32
            if (!testing && !opening.Closed)
                MessageBoxW(nullptr, fs::u8path(message).c_str(), L"KansPlayer", MB_OK | MB_ICONERROR);
#else
            std::cerr << message << '\n';
#endif
            code = 1;
        }
        ScenePlaySession::ShutdownReader();
#ifdef _WIN32
        if (trace)
        {
            if (!Log::GetFilePath().empty())
                FileTrace::Opened(Log::GetFilePath());
            RecordPlayerFiles();
        }
#endif
        FatalError::Shutdown();
        Log::ShutDown();
        return code;
    }
} // namespace Kans::Player

#ifdef _WIN32
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
    // Preserve redirected pipes and files when the parent is a shell or a test runner.
    if (AttachConsole(ATTACH_PARENT_PROCESS))
    {
        for (auto stream : {stdout, stderr})
        {
            const auto handle = GetStdHandle(stream == stdout ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
            if (GetFileType(handle) == FILE_TYPE_CHAR)
            {
                FILE* opened = nullptr;
                if (freopen_s(&opened, "CONOUT$", "w", stream) == 0)
                    setvbuf(opened, nullptr, _IONBF, 0);
            }
        }
    }
    int  count = 0;
    auto argv  = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!argv)
        return 1;
    std::vector<std::string> args;
    for (int i = 1; i < count; ++i)
        args.push_back(std::filesystem::path(argv[i]).u8string());
    LocalFree(argv);
    return Kans::Player::Run(args);
}
#else
int main(int argc, char** argv) { return Kans::Player::Run({argv + 1, argv + argc}); }
#endif
