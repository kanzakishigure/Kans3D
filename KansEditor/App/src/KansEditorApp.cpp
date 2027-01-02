#include <iostream>
#include "Kans3D/Core/Engine.h"
#include <Kans3D.h>
#include <Kans3D/Core/FileSystem/FileSystem.h>
#include <Kans3D/RHI/Backend.h>
#include <Kans3D/Project/ProjectSelection.h>
#include <Kans3D/Script/ScriptEngine.h>

#include <algorithm>
#include <memory>

#include <imgui.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include "Kans3D/ImGui/EditorTheme.h"
#include "Debug/DebugLayer.h"
#include "EditorLayer.h"
#include "KansEditorCore/Agent/HeadlessSession.h"
#include "KansEditorCore/Launcher/EditorProcess.h"
#include "KansEditorCore/Launcher/LauncherModel.h"
#include "KansEditorCore/Launcher/WindowPlacementFlow.h"
#include "KansEditorCore/Profiling/BenchmarkProgress.h"
#include "KansEditorCore/Profiling/BenchmarkRun.h"
#include "Launcher/BenchmarkWindow.h"
#include "Launcher/ProjectBrowser.h"
#include "UI/Windows/Titlebar.h"

#include "CaptureRunner.inl"
#ifdef _WIN32
#include <GLFW/glfw3.h>
#include "Launcher/StartupWindow.h"
#endif

namespace
{
    bool RedirectedLaunch()
    {
#ifdef _WIN32
        auto type = GetFileType(GetStdHandle(STD_OUTPUT_HANDLE));
        return type == FILE_TYPE_PIPE || type == FILE_TYPE_DISK;
#else
        return false;
#endif
    }

    void StartupError(const std::string& reason, void* owner = nullptr)
    {
        CORE_ERROR("{}", reason);
        Kans::Log::Flush();
#ifdef _WIN32
        if (RedirectedLaunch())
            return;
        auto text = std::filesystem::u8path(reason).wstring() + L"\n\nLog: " + Kans::Log::GetFilePath().wstring();
        MessageBoxW(static_cast<HWND>(owner), text.c_str(), L"Kans3D Editor", MB_ICONERROR | MB_SETFOREGROUND | MB_TASKMODAL);
#endif
    }

    std::optional<int> RunSpecialMode(int argc, char** argv)
    {
        using namespace Kans;
        namespace fs    = std::filesystem;
        const auto utf8 = EditorProcess::Arguments(argc, argv);
        if (RedirectedLaunch() || std::any_of(utf8.begin(), utf8.end(), [](const auto& arg) {
                return arg == "--capture-script" || arg.rfind("--benchmark", 0) == 0;
            }))
            FatalError::SetShowDialog(false);
        if (utf8.size() == 2 && utf8[1] == "--version")
        {
            std::cout << EngineLabel() << std::endl;
            return 0;
        }
        if (utf8.size() == 2 && utf8[1] == "--help")
        {
            std::cout << "KansEditor --project PATH   Open a .kproj or its folder.\n"
                         "Exit codes: 0 closed, 1 open failed, 2 invalid arguments or path, 3 cancelled.\n";
            return 0;
        }
        if (std::find(utf8.begin(), utf8.end(), "--capture-script") != utf8.end())
            return CaptureRunner::Run(utf8);
        if (std::none_of(
                utf8.begin() + 1, utf8.end(), [](const auto& arg) { return arg.rfind("--benchmark", 0) == 0; }))
        {
            std::vector<const char*> pointers;
            for (const auto& arg : utf8)
                pointers.push_back(arg.c_str());
            auto args = Launcher::ParseLaunchArguments(int(pointers.size()), pointers.data());
            if (args.Project.empty() && args.Error.empty())
            {
                auto hub = EditorProcess::HubExecutable(KansFileSystem::GetExecutableDirectory());
                if (!hub.empty())
                {
                    if (auto error = EditorProcess::SpawnEditor(hub, std::nullopt))
                        CORE_ERROR("Cannot open Kans Hub: {}", *error);
                    else
                        return 0;
                }
            }
            return std::nullopt;
        }

        try
        {
            std::vector<const char*> pointers;
            pointers.reserve(utf8.size());
            for (const auto& arg : utf8)
                pointers.push_back(arg.c_str());
            const auto args = Launcher::ParseLaunchArguments(int(pointers.size()), pointers.data());
            if (!args.Error.empty())
                throw std::invalid_argument(args.Error);
            const auto& options     = *args.Benchmark;
            HeadlessSession session(args.Project);
            if (const auto& problem = session.GetProject().PluginStartupError(); !problem.empty())
                throw std::runtime_error(problem);
            Benchmark::ProgressWriter progress(options.Progress);
            progress.Report(Benchmark::Phase::Loading, 0, 0);
            const auto&     device = session.Device(options.FramesInFlight);
            YAML::Node report;
            if (options.Scene == Benchmark::ComplexScene)
                report = Benchmark::RunComplex(options, device);
            else
            {
                auto scene = fs::u8path(options.Scene);
                if (scene.is_relative())
                {
                    const auto projectScene = session.GetProject().GetConfig().RootDirectory / scene;
                    scene                   = fs::exists(projectScene) ? projectScene : fs::absolute(scene);
                }
                report = Benchmark::RunProjectScene(session.GetProject(), scene.lexically_normal(), options, device);
            }
            progress.Report(Benchmark::Phase::Writing, 0, 0);
            const int code = Benchmark::Finish(options, report);
            progress.Report(Benchmark::Phase::Done, 0, 0);
            return code;
        }
        catch (const std::exception& error)
        {
            CORE_ERROR("Benchmark failed: {}", error.what());
            return 1;
        }
    }
} // namespace

#define KANS_ENTRY_HOOK RunSpecialMode
#include <Kans3D/Core/EntryPoint.h>
#undef KANS_ENTRY_HOOK

namespace Kans
{
    // A benchmark child needs the project lock. Run the editor's benchmark
    // window after closing the project and return to it when the window closes.
    class BenchmarkLayer final : public Layer
    {
    public:
        BenchmarkLayer(const std::filesystem::path& file, std::function<void()> reopen) :
            Layer("Benchmark"), m_Window(KansFileSystem::GetExecutablePath()), m_Reopen(std::move(reopen))
        {
            m_Window.Open(file);
        }
        void OnAttach() override
        {
            auto& window = Application::Get().GetWindow();
            window.SetTitle("Kans3D - Benchmark");
            m_Titlebar.Attach(window);
        }
        void OnDetach() override
        {
            m_Window.Close();
            m_Titlebar.Detach();
            Application::Get().SetEventWait(std::nullopt);
        }
        void OnImGuiRender() override
        {
            auto&       app    = Application::Get();
            auto&       window = app.GetWindow();
            const auto* view   = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(view->WorkPos);
            ImGui::SetNextWindowSize(view->WorkSize);
            ImGui::Begin("##Benchmark",
                         nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                             ImGuiWindowFlags_NoSavedSettings);
            if (m_Titlebar.IsCustom())
                RunTitlebarButton(DrawWindowTitlebar(
                    m_Titlebar, "Kans3D - Benchmark", window.IsMaximized(), window.GetTitlebarButtonState()));
            m_Window.Draw();
            ImGui::End();
            if (m_Window.IsRunning() != app.IsWaitingForEvents())
            {
                if (m_Window.IsRunning())
                    app.SetEventWait(EventWait {0.1, [this] { return m_Window.Poll(); }});
                else
                    app.SetEventWait(std::nullopt);
            }
            if (!m_Window.IsOpen())
                app.SubmitPostFrame([this, reopen = m_Reopen] {
                    Application::Get().PopLayer(this);
                    reopen();
                });
        }

    private:
        BenchmarkWindow       m_Window;
        Titlebar              m_Titlebar;
        std::function<void()> m_Reopen;
    };

    class PortableProjects final : public Layer
    {
    public:
        PortableProjects(const std::filesystem::path&                      templates,
                         const std::filesystem::path&                      request,
                         std::shared_ptr<Launcher::WindowPlacementFlow>    placements,
                         std::function<void(const std::filesystem::path&)> open) :
            Layer("Portable projects"), m_Chooser(templates), m_Placements(std::move(placements)),
            m_Open(std::move(open))
        {
            if (!request.empty())
                m_Chooser.Request(request);
        }
        void OnAttach() override
        {
            auto& window = Application::Get().GetWindow();
            window.SetTitle("Kans3D - Open or create a project");
            m_Titlebar.Attach(window);
        }
        void OnDetach() override
        {
            m_Titlebar.Detach();
            if (!m_Opening)
                m_Placements->Remember(Application::Get().GetWindow().GetPlacement());
        }
        void OnImGuiRender() override
        {
            auto& app    = Application::Get();
            auto& window = app.GetWindow();
            auto* view   = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(view->WorkPos);
            ImGui::SetNextWindowSize(view->WorkSize);
            ImGui::SetNextWindowViewport(view->ID);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
            ImGui::Begin("##Portable",
                         nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                             ImGuiWindowFlags_NoSavedSettings);
            ImGui::PopStyleVar();
            if (m_Titlebar.IsCustom())
                RunTitlebarButton(
                    DrawWindowTitlebar(m_Titlebar, "Kans3D", window.IsMaximized(), window.GetTitlebarButtonState()));
            auto file = m_Chooser.Draw(true);
            ImGui::End();
            if (!file || m_Opening)
                return;
            if (EditorProcess::OpensInProcess())
            {
                m_Opening = true;
                m_Placements->Remember(window.GetPlacement());
                app.SubmitPostFrame([this, open = m_Open, chosen = *file] {
                    Application::Get().PopLayer(this);
                    open(chosen);
                });
            }
            else
            {
                auto result = Launcher::LaunchFromHub(
                    *m_Placements, *file, window.GetPlacement(), EditorProcess::LaunchWithProject);
                if (result.Close)
                {
                    m_Opening = true;
                    app.Close();
                }
                else
                    m_Chooser.SetError(result.Error);
            }
        }

    private:
        ProjectBrowser                                    m_Chooser;
        Titlebar                                          m_Titlebar;
        std::shared_ptr<Launcher::WindowPlacementFlow>    m_Placements;
        std::function<void(const std::filesystem::path&)> m_Open;
        bool                                              m_Opening = false;
    };
} // namespace Kans

class KansEditor : public Kans::Application
{
public:
    KansEditor(Kans::ApplicationSpecification                       spec,
               const std::filesystem::path&                         editorRoot,
               const std::filesystem::path&                         project,
               const std::filesystem::path&                         request,
               std::shared_ptr<Kans::Launcher::WindowPlacementFlow> placements,
               const Kans::Launcher::WindowSetup&                   setup) :
        Application(spec, Kans::ScriptInitOptions::Editor()), m_EditorRoot(editorRoot),
        m_Placements(std::move(placements))
    {
        // The portable chooser has no layout to keep; the editor layer loads the project's own.
        ImGui::GetIO().IniFilename = nullptr;
        // The window was created at this setup's size: this only places (or maximizes) it.
        if (!spec.InitiallyHidden)
            Kans::Launcher::ApplyWindowSetup(GetWindow(), setup);
        if (!project.empty())
        {
            m_Starting = PushEditor(project);
#ifdef _WIN32
            m_Starting->WaitForStartupScene();
#endif
        }
        else
            PushChooser(request);
        PushLayer(new Kans::DebugLayer());
    }
#ifdef _WIN32
    void ShowWhenReady(std::shared_ptr<Kans::StartupWindow> progress, Kans::Launcher::WindowSetup setup)
    {
        if (progress->Cancelled())
        {
            SetExitCode(3);
            Close();
            return;
        }
        if (m_Starting && m_Starting->StartupQuestion())
        {
            if (!m_Asking)
            {
                m_Asking = true;
                Kans::Launcher::ApplyWindowSetup(GetWindow(), setup);
                auto window = static_cast<GLFWwindow*>(GetWindow().GetNativeWindow());
                glfwShowWindow(window);
                glfwFocusWindow(window);
                ShowWindowAsync(progress->Handle(), SW_HIDE);
            }
            SubmitPostFrame([this, progress, setup] { ShowWhenReady(progress, setup); });
            return;
        }
        if (m_Asking && m_Starting->Loading())
        {
            m_Asking = false;
            ShowWindow(progress->Handle(), SW_SHOW);
            glfwHideWindow(static_cast<GLFWwindow*>(GetWindow().GetNativeWindow()));
        }
        if (const auto* startup = m_Starting ? m_Starting->Loading() : nullptr)
        {
            progress->Update(startup->CurrentLabel(), startup->Progress() * startup->StageCount() /
                                                       (startup->StageCount() + 2));
            SubmitPostFrame([this, progress, setup] { ShowWhenReady(progress, setup); });
            return;
        }
        std::string label;
        float fraction = 0;
        if (m_Starting && !progress->OpenNow() && m_Starting->StartupScenePending(label, fraction))
        {
            progress->Update(label, fraction, true);
            SubmitPostFrame([this, progress, setup] { ShowWhenReady(progress, setup); });
            return;
        }
        if (m_Starting && !progress->OpenNow() && m_Starting->StartupProblem().empty())
            progress->Update("Loading the scene", 1.f);
        if (m_Starting && !m_Starting->StartupProblem().empty())
        {
            StartupError(m_Starting->StartupProblem(), progress->Handle());
            if (RedirectedLaunch())
            {
                SetExitCode(1);
                Close();
                return;
            }
        }
        // Present the first full frame (or the startup error) before handing over.
        SubmitPostFrame([this, progress, setup] {
            if (progress->Cancelled())
            {
                SetExitCode(3);
                Close();
                return;
            }
            Kans::Launcher::ApplyWindowSetup(GetWindow(), setup);
            auto window = static_cast<GLFWwindow*>(GetWindow().GetNativeWindow());
            glfwShowWindow(window);
            glfwFocusWindow(window);
            if (m_Starting)
            {
                m_Starting->WindowShown();
                CORE_INFO("Editor window shown");
                Kans::Log::Flush();
            }
            m_Starting = nullptr;
        });
    }
#endif

private:
    Kans::EditorLayer* m_Starting = nullptr;
    bool m_Asking = false;
    Kans::EditorLayer* PushEditor(const std::filesystem::path& project)
    {
        auto* editor =
            new Kans::EditorLayer(project, m_Placements, [this, project](Kans::Layer* editor, bool benchmark) {
                ReturnToChooser(editor, benchmark ? project : std::filesystem::path());
            });
        PushLayer(editor);
        return editor;
    }

    void PushChooser(const std::filesystem::path& request)
    {
        PushLayer(new Kans::PortableProjects(
            m_EditorRoot / "Templates", request, m_Placements, [this](const std::filesystem::path& chosen) {
                Kans::Launcher::ApplyWindowSetup(GetWindow(), m_Placements->Start(true));
                PushEditor(chosen);
            }));
    }

    // Release the project before showing the portable chooser or running benchmarks.
    // Runs after the frame, as layer changes must.
    void ReturnToChooser(Kans::Layer* editor, std::filesystem::path benchmark)
    {
        PopLayer(editor);
        // The editor had entered the project folder.
        std::error_code ec;
        std::filesystem::current_path(m_EditorRoot, ec);
        ImGui::GetIO().IniFilename = nullptr;
        if (!benchmark.empty())
        {
            PushLayer(new Kans::BenchmarkLayer(benchmark, [this, benchmark] { PushEditor(benchmark); }));
            return;
        }
        Kans::Launcher::ApplyWindowSetup(GetWindow(), m_Placements->Start(false));
        PushChooser({});
    }

    std::filesystem::path                                m_EditorRoot;
    std::shared_ptr<Kans::Launcher::WindowPlacementFlow> m_Placements;
};
Kans::Application* Kans::createApplication(int argc, char** argv)
{
    auto               utf8 = EditorProcess::Arguments(argc, argv);
    std::vector<char*> pointers;
    for (auto& argument : utf8)
        pointers.push_back(argument.data());
    RenderHardware::SetStartupArguments(int(pointers.size()), pointers.data());
    const auto executableDir = KansFileSystem::GetExecutableDirectory();
    const auto currentDir = std::filesystem::current_path();
    const auto editorRoot = KansFileSystem::FindEditorRoot(executableDir, currentDir);
    if (!editorRoot)
    {
        StartupError("Missing Resources/ or KansEditor.ini in " + executableDir.u8string() + " or " +
                     currentDir.u8string() + " and its parents.");
        std::exit(EXIT_FAILURE);
    }
    const auto arguments = Launcher::ParseLaunchArguments(int(utf8.size()), pointers.data());
    if (!arguments.Error.empty())
    {
        StartupError(arguments.Error);
        std::exit(2);
    }
    // A valid project opens straight away; a missing project goes to the chooser,
    // which explains the problem or offers to create the missing project file.
    std::filesystem::path project, request = arguments.Project;
    std::string selectionError;
    if (!request.empty())
    {
        auto selection = Launcher::ResolveSelection(request);
        if (auto* file = std::get_if<std::filesystem::path>(&selection))
            project = *file;
        else if (const auto* error = std::get_if<AssetError>(&selection))
            selectionError = error->Message;
    }
    if (project.empty() && (!request.empty() && RedirectedLaunch() ||
                            std::find(utf8.begin(), utf8.end(), "--project") != utf8.end()))
    {
        StartupError("Cannot open project " + request.u8string() + (selectionError.empty() ? "" : "\n" + selectionError));
        std::exit(2);
    }
    if (!selectionError.empty())
        StartupError(selectionError);
    const auto absoluteEditorRoot = std::filesystem::absolute(*editorRoot);
    std::filesystem::current_path(absoluteEditorRoot);

    // Each process reopens where it was last left: the chooser at the "Launcher" placement, the
    // editor at the "Editor" one, and creates its window at that size.
    auto placements = std::make_shared<Launcher::WindowPlacementFlow>(Launcher::WindowPlacementStore::DefaultStorageFile(),
                                                                      EditorTheme::Scale());
    const auto setup = placements->Start(!project.empty());
    const auto size  = Launcher::InitialWindowSize(setup);
#ifdef _WIN32
    std::wstring name = L"Kans3D Editor";
    if (!project.empty())
    {
        auto details = ReadProject(project, ProjectRead::Summary);
        const auto* file = std::get_if<ProjectFile>(&details);
        name = file && !file->Name.empty() ? std::filesystem::u8path(file->Name).wstring() : project.stem().wstring();
    }
    auto progress = std::make_shared<StartupWindow>(std::move(name), setup.Restore);
#endif

    ApplicationSpecification spec;
    spec.Name       = "Kans3D-Editor";
    spec.ConfigPath = (absoluteEditorRoot / "KansEditor.ini").u8string();
    spec.Width      = uint32_t(std::max(size.Width, 1));
    spec.Height     = uint32_t(std::max(size.Height, 1));
    spec.Fullscreen = false;
    // Windows: the chooser and the editor draw a Kans3D titlebar; elsewhere the native one stays.
    spec.Titlebar = TitlebarMode::Custom;
#ifdef _WIN32
    spec.InitiallyHidden = true;
    spec.ShowFatalErrorDialog = !RedirectedLaunch();
#endif
    auto* editor = new KansEditor(spec, absoluteEditorRoot, project, request, placements, setup);
#ifdef _WIN32
    editor->ShowWhenReady(progress, setup);
#endif
    return editor;
}
