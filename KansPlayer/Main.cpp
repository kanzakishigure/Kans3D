#include <imgui.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <GLFW/glfw3.h>
#include "Kans3D/Asset/Storage/ExportKeys.h"
#include "Kans3D/Audio/AudioEngine.h"
#include "Kans3D/Audio/AudioSystem.h"
#include "Kans3D/Core/Application.h"
#include "Kans3D/Core/Debug/FatalError.h"
#include "Kans3D/Core/Debug/Profiler.h"
#include "Kans3D/Core/Events/KeyEvent.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/ImGui/OffscreenSession.h"
#include "Kans3D/Project/GamePackage.h"
#include "Kans3D/Project/PlayerAssets.h"
#include "Kans3D/Project/PlayerSettings.h"
#include "Kans3D/Renderer/Shading/ShaderLibrary.h"
#include "Kans3D/Renderer/Shading/ShaderFault.h"
#include "Kans3D/RHI/LoadCounters.h"
#include "Kans3D/Renderer/GameView.h"
#include "Kans3D/Renderer/RenderWorld.h"
#include "Kans3D/Renderer/Resource/RenderAssetCache.h"
#include "Kans3D/Renderer/ViewTarget.h"
#include "Kans3D/Scene/SceneAssetReferences.h"
#include "Kans3D/Scene/ScenePlaySession.h"
#include "Kans3D/Scene/SceneSerializer.h"
#include "Kans3D/Script/ScriptEngine.h"
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

namespace Kans::Player
{
    namespace fs = std::filesystem;
    using Clock  = std::chrono::steady_clock;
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

        bool        Done = false;
        std::string Failure;
        Settings    CurrentSettings() const { return Window.Stored; }

        std::shared_ptr<const YAML::Node> Document;

        void Prepare()
        {
#ifdef _WIN32
            if (auto game = GamePackage::Active())
            {
                if (auto error = Plugins.Start(game->Plugins, CompiledRuntimePluginModules(), false))
                    throw std::runtime_error(error->Message);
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
            if (auto error = Plugins.Start(resolution, CompiledRuntimePluginModules(), false))
                throw std::runtime_error(error->Message);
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
                ApplyMode(false);
            }
            KansFileSystem::SetProject(Config);
        }

        void OnDetach() override
        {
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
                Failure = error.what();
                Finish();
            }
        }

        void OnImGuiRender() override
        {
            auto*      list   = ImGui::GetBackgroundDrawList();
            const auto extent = ImGui::GetIO().DisplaySize;
            if (Ready)
            {
                if (Black)
                {
                    list->AddRectFilled({0, 0}, extent, IM_COL32_BLACK);
                    return;
                }
                list->AddImage(static_cast<ImTextureID>(Target->GetOutput(0)), {0, 0}, extent, {0, 1}, {1, 0});
#ifndef KS_DIST
                if (const auto message = ShaderFaultMessage(); !message.empty())
                    list->AddText({12, 12}, IM_COL32(255, 176, 72, 255), message.c_str());
#endif
                return;
            }
            list->AddRectFilled({0, 0}, extent, IM_COL32(16, 18, 22, 255));
            const float y = extent.y * 0.75f;
            list->AddRectFilled({extent.x * .3f, y}, {extent.x * .7f, y + 4}, IM_COL32(50, 54, 60, 255));
            list->AddRectFilled(
                {extent.x * .3f, y}, {extent.x * (.3f + Progress * .4f), y + 4}, IM_COL32(172, 199, 232, 255));
            if (!Shown)
            {
                Shown = true;
                if (!Limit)
                    Application::Get().SubmitPostFrame([this] { glfwShowWindow(Handle); });
            }
        }

    private:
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

        void ApplyMode(bool toggle)
        {
            int  count    = 0;
            auto monitors = glfwGetMonitors(&count);
            if (!count)
                throw std::runtime_error("No display available");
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

        void Load()
        {
            if (!Document)
                Prepare();
            AudioSystem::LoadProjectBusLayout(Config, *Assets);
#ifdef _WIN32
            if (auto game = GamePackage::Active();
                game && game->Backend != ScriptBackend::Disabled &&
                (!ScriptEngine::IsInitialized() ||
                 (game->Backend == ScriptBackend::CoreCLR && !ScriptEngine::LoadAppAssemblyBytes(game->Assemblies))))
                throw std::runtime_error(ScriptEngine::GetLastError());
            if (!GamePackage::Active() && _wgetenv(L"KANS_PLAYER_NATIVE_SCRIPTS") && !ScriptEngine::IsInitialized())
                throw std::runtime_error(ScriptEngine::GetLastError());
#endif
            if (!Assembly.empty() && (!ScriptEngine::IsInitialized() || !ScriptEngine::LoadAppAssembly(Assembly)))
                throw std::runtime_error(Assembly.u8string() + ": " + ScriptEngine::GetLastError());
            World = Require(SceneSerializer::DeserializeNodeChecked(*Document), Path);
            Document.reset();
            Graphics = Renderer::Acquire();
            Target   = std::make_unique<ViewTarget>(Graphics->GetDevice());
            RegisterGameFeatures(Features);
            Plugins.InstallRenderFeatures(Features);
            Cache = Graphics->AcquireAssetCache(*Assets);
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

        float Observe(const SceneLoadState& state)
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
            return Watch.Observe(Clock::now(),
                                 message,
                                 state.PendingCount() + compiling + stats.PendingUploads,
                                 finished + uploaded + resident);
        }

        void Tick(TimeStep delta)
        {
            if (!Shown)
                return;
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
                ApplyMode(true);
                return;
            }

            if (!World)
            {
                Load();
                Progress = .25f;
                return;
            }
            auto& world = World->GetRenderWorld();
            if (!Lighting)
            {
                World->PumpLoad(Clock::now() + std::chrono::milliseconds(4));
                const auto load = World->GetLoadState();
                if (load.HasFailures())
                    throw std::runtime_error(Path.u8string() + ": " + load.Describe() + ImportHint);
                if (!load.IsReady())
                {
                    Progress = .25f + .45f * Observe(load);
                    return;
                }
                auto sky = world.EnvironmentPath;
#ifdef _WIN32
                if (GamePackage::Active() && World->HasEnvironmentSettings())
                {
                    auto map = World->GetEnvironmentSettings().Map;
                    sky      = map.empty() ? fs::path {} : Config.RootDirectory / map;
                }
#endif
                Lighting     = sky.empty() ? CreateRef<EnvironmentLighting>() : Graphics->PrepareEnvironment(sky);
                LightingPath = sky;
                if (!Lighting)
                    throw std::runtime_error("Cannot prepare " + world.EnvironmentPath.u8string());
                Watch    = {};
                Progress = .8f;
                return;
            }
            const glm::uvec2 size(px, py);
            World->OnViewportResize(size.x, size.y);
            const glm::vec2  logical(w, h);
            const UIViewport viewport {{0, 0}, logical, glm::vec2(size) / logical, Handle};
            if (Ready)
            {
                Input.GameFocused = focused;
                ScriptInput::AllowCursorCapture(focused);
                Input.PointerInside = focused && !ScriptInput::CursorLocked() && viewport.Contains(Input.Pointer);
                Session.Update(*World, Resume(Session, *World, delta), Input, viewport);
                Input.NextFrame();
                if (ScriptInput::TakeQuit())
                    Finish();
                if (!Session.IsActive())
                    throw std::runtime_error(Session.GetLastUpdateError());
            }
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
            Black       = false;
            auto result = Graphics->Render(world, *view, *Target);
            if (!Ready)
            {
                if (!result.Complete)
                {
                    auto load = World->GetLoadState();
                    load.Assets.Items.insert(result.MissingAssets.Items.begin(), result.MissingAssets.Items.end());
                    if (load.HasFailures())
                        throw std::runtime_error(Path.u8string() + ": " + load.Describe() + ImportHint);
                    Progress = .8f + .19f * Observe(load);
                    return;
                }
                Session.PlayLoaded(*World);
                if (!Session.IsActive())
                    throw std::runtime_error(Session.GetLastUpdateError() + ImportHint);
                Ready = true;
                First = Clock::now();
                CORE_INFO("First picture in {} ms", std::chrono::duration<double, std::milli>(First - Start).count());
            }
            Session.RecordRender(result.FrameStats);
            CountFrame();
        }

        void CountFrame()
        {
            if (Limit && ++Frames == Limit)
            {
                CORE_INFO("{} frames, {} ms per frame",
                          Frames,
                          std::chrono::duration<double, std::milli>(Clock::now() - First).count() /
                              (Frames > 1 ? Frames - 1 : 1));
                Finish();
            }
        }

        ProjectConfig            Config;
        fs::path                 Path, Assembly, LightingPath;
        WindowState              Window;
        LoadingProgress          Watch;
        bool                     Background;
        unsigned                 Limit, Frames = 0;
        Clock::time_point        Start, First;
        GLFWwindow*              Handle          = nullptr;
        bool                     ToggleRequested = false, Black = false, Suspended = false;
        bool                     Shown = false, Ready = false, ShortcutHeld = false;
        float                    Progress = .1f;
        PluginHost               Plugins;
        Scope<AssetManager>      Assets;
        Ref<Renderer>            Graphics;
        Ref<RenderAssetCache>    Cache;
        Ref<EnvironmentLighting> Lighting;
        Scope<ViewTarget>        Target;
        RenderFeatureSet         Features;
        Ref<Scene>               World;
        ScenePlaySession         Session;
        UIInputState             Input;
    };

    int Run(const std::vector<std::string>& args)
    {
        const auto start   = Clock::now();
        const bool testing = std::find(args.begin(), args.end(), "--exit-after-frames") != args.end();
        Log::Init();
        FatalError::SetShowDialog(false);
        fs::path log;
        int      code = 0;
        try
        {
            const auto options = Parse(args);
            if (!options.ShaderLibraryFile.empty())
                SetShaderLibrary(std::make_shared<ShaderLibrary>(ShaderLibrary::Decode(
                    Require(ReadProductFile(options.ShaderLibraryFile, UINT64_MAX), options.ShaderLibraryFile))));
#ifdef KANS_COOKED_PLAYER
            else
                throw std::invalid_argument("Choose a shader library with --shader-library");
#endif
            if (options.Profile)
            {
#ifdef TRACY_ENABLE
                // Outlive any function-local static locks created during play.
                static ProfilerSession profiler;
#else
                throw std::invalid_argument("This player was built without Tracy profiling");
#endif
            }
            if (!options.LogFile.empty())
                log = fs::absolute(options.LogFile);
            const auto executable = KansFileSystem::GetExecutableDirectory();
            ScriptInitOptions scripts;
            fs::path          file;
            ProjectFile       project;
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
                auto game        = GamePackage::Open(file, key, development);
                project          = game->Settings;
                scripts.Packaged = true;
                scripts.Backend  = game->Backend;
                if (scripts.Backend == ScriptBackend::NativeAot)
                    scripts.AotLibrary = executable / "KansScripts.dll";
                else if (scripts.Backend == ScriptBackend::CoreCLR)
                {
                    scripts.CoreBytes = std::move(game->Assemblies.at("ScriptCore"));
                    game->Assemblies.erase("ScriptCore");
                    scripts.CoreAssembly = executable / "ScriptCore.dll";
                }
                GamePackage::Activate(game);
            }
            else
#endif
            {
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
            if (!Log::StartFileLogging(data / "logs", 5, log))
                throw std::runtime_error("Cannot open the game log");
            FatalError::Install();
            const auto stored   = Resolve(project, data / "settings.yaml", {});
            const auto settings = stored.WithOverrides(options);
            const auto scene    = options.Scene.empty() ? project.StartupScene : options.Scene;
            if (scene.empty())
                throw std::runtime_error("Choose a startup scene in " + file.u8string());
            ApplicationSpecification spec;
            spec.Name                 = project.Name;
            spec.ConfigPath           = "KansPlayer.ini";
            spec.Titlebar             = TitlebarMode::Native;
            spec.Width                = settings.Size.x;
            spec.Height               = settings.Size.y;
            spec.ShowFatalErrorDialog = false;
            spec.Player               = true;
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
            auto pending = std::make_unique<Game>(MakeProjectConfig(file.parent_path(), project),
                                                  file.parent_path() / scene,
                                                  WindowState {stored, settings},
                                                  project.RunInBackground,
                                                  options.Frames,
                                                  start);
            if (testing)
                pending->Prepare();
            Application app(spec, scripts);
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
            if (!testing)
                MessageBoxW(nullptr, fs::u8path(message).c_str(), L"KansPlayer", MB_OK | MB_ICONERROR);
#else
            std::cerr << message << '\n';
#endif
            code = 1;
        }
        ScenePlaySession::ShutdownReader();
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
