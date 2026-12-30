#include <iostream>
#include "Kans3D/Core/Engine.h"
#include <Kans3D.h>
#include <Kans3D/Core/FileSystem/FileSystem.h>
#include <Kans3D/RHI/Backend.h>
#include <Kans3D/Script/ScriptEngine.h>

#include <algorithm>
#include <memory>

#include <imgui.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include "Kans3D/ImGui/EditorTheme.h"
#include "Debug/DebugLayer.h"
#include "EditorLayer.h"
#include "KansEditorCore/HeadlessSession.h"
#include "KansEditorCore/Launcher/EditorProcess.h"
#include "KansEditorCore/Launcher/LauncherModel.h"
#include "KansEditorCore/Launcher/WindowPlacementFlow.h"
#include "KansEditorCore/Profiling/BenchmarkProgress.h"
#include "KansEditorCore/Profiling/BenchmarkRun.h"
#include "Launcher/LauncherLayer.h"
#include "CaptureRunner.inl"

namespace
{
    std::optional<int> RunBenchmarkIfRequested(int argc, char** argv)
    {
        using namespace Kans;
        namespace fs    = std::filesystem;
        const auto utf8 = EditorProcess::Arguments(argc, argv);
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
            return std::nullopt;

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
            HeadlessSession           session(args.Project);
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

#define KANS_ENTRY_HOOK RunBenchmarkIfRequested
#include <Kans3D/Core/EntryPoint.h>
#undef KANS_ENTRY_HOOK

// Without a valid --project the process is the project Hub, which starts an editor process
// for the chosen project and closes; with one it is the editor.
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
        // The Hub has no layout to keep; the editor layer loads the project's own.
        ImGui::GetIO().IniFilename = nullptr;
        // The window was created at this setup's size: this only places (or maximizes) it.
        Kans::Launcher::ApplyWindowSetup(GetWindow(), setup);
        if (!project.empty())
            PushEditor(project);
        else
            PushHub(request);
        PushLayer(new Kans::DebugLayer());
    }
    ~KansEditor() {}

private:
    void PushEditor(const std::filesystem::path& project)
    {
        PushLayer(new Kans::EditorLayer(project, m_Placements, [this](Kans::Layer* editor) { ReturnToHub(editor); }));
    }

    void PushHub(const std::filesystem::path& request)
    {
        // Under a debugger the Hub becomes the editor in this process, as `--project` would.
        auto openInProcess = [this](const std::filesystem::path& chosen) -> std::optional<std::string> {
            auto  selection = Kans::Launcher::ResolveSelection(chosen);
            auto* file      = std::get_if<std::filesystem::path>(&selection);
            if (!file)
                return "Not a project: " + chosen.u8string();
            Kans::Launcher::ApplyWindowSetup(GetWindow(), m_Placements->Start(true));
            PushEditor(*file);
            return std::nullopt;
        };
        auto* hub = new Kans::LauncherLayer(m_EditorRoot / "Templates",
                                            m_Placements,
                                            &Kans::EditorProcess::LaunchWithProject,
                                            std::move(openInProcess));
        PushLayer(hub);
        if (!request.empty())
            hub->Request(request);
    }

    // A project that failed to open in this process: its editor layer makes way for the Hub.
    // Runs after the frame, as layer changes must.
    void ReturnToHub(Kans::Layer* editor)
    {
        PopLayer(editor);
        // The editor had entered the project folder.
        std::error_code ec;
        std::filesystem::current_path(m_EditorRoot, ec);
        ImGui::GetIO().IniFilename = nullptr;
        Kans::Launcher::ApplyWindowSetup(GetWindow(), m_Placements->Start(false));
        PushHub({});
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
        CORE_ERROR(
            "Editor root not found: required Resources/ and KansEditor.ini. Searched '{}' and '{}' and its parents.",
            executableDir.u8string(),
            currentDir.u8string());
        std::exit(EXIT_FAILURE);
    }
    const auto arguments = Launcher::ParseLaunchArguments(int(utf8.size()), pointers.data());
    if (!arguments.Error.empty())
    {
        CORE_ERROR("{}", arguments.Error);
        std::exit(2);
    }
    // A valid project opens straight away; anything else goes to the launcher,
    // which explains the problem or offers to create the missing project file.
    std::filesystem::path project, request = arguments.Project;
    if (!request.empty())
    {
        auto selection = Launcher::ResolveSelection(request);
        if (auto* file = std::get_if<std::filesystem::path>(&selection))
            project = *file;
        else if (const auto* error = std::get_if<AssetError>(&selection))
            CORE_ERROR("{}", error->Message);
    }
    if (project.empty() && std::find(utf8.begin(), utf8.end(), "--project") != utf8.end())
    {
        CORE_ERROR("Cannot open project {}", request.u8string());
        std::exit(2);
    }
    const auto absoluteEditorRoot = std::filesystem::absolute(*editorRoot);
    std::filesystem::current_path(absoluteEditorRoot);

    // Each process reopens where it was last left: the Hub at the "Launcher" placement, the
    // editor at the "Editor" one, and creates its window at that size.
    auto placements = std::make_shared<Launcher::WindowPlacementFlow>(Launcher::WindowPlacementStore::DefaultStorageFile(),
                                                                      EditorTheme::Scale());
    const auto setup = placements->Start(!project.empty());
    const auto size  = Launcher::InitialWindowSize(setup);

    ApplicationSpecification spec;
    spec.Name         = "Kans3D-Editor";
    spec.ConfigPath   = (absoluteEditorRoot / "KansEditor.ini").u8string();
    spec.Width        = uint32_t(std::max(size.Width, 1));
    spec.Height       = uint32_t(std::max(size.Height, 1));
    spec.Fullscreen   = false;
    // Windows: the Hub and the editor draw a Kans3D titlebar; elsewhere the native one stays.
    spec.Titlebar     = TitlebarMode::Custom;

    return new KansEditor(spec, absoluteEditorRoot, project, request, placements, setup);
}
