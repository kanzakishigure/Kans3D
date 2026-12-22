#include <chrono>
#include <fstream>
#include "Kans3D/Core/Debug/FatalError.h"
#include "Kans3D/ImGui/OffscreenSession.h"
#include "Kans3D/RHI/Backend.h"
#include "Kans3D/Renderer/RayTracing/RayTracingScene.h"
#include "Kans3D/Renderer/RenderWorld.h"
#include "Kans3D/Renderer/Resource/RenderAssetCache.h"
#include "CaptureControls.h"
#include "CaptureScript.h"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../../Kans3D/vendor/GLFW/deps/stb_image_write.h"

namespace Kans::RenderHardware
{
    Handle<Texture> GetVulkanImGuiOffscreenTarget(ImGuiRenderer&);
}

namespace Kans
{
    struct CaptureRunner
    {
        using Json = Capture::Json;
        using Path = std::filesystem::path;
        OffscreenSession       session;
        OffscreenSession::Pump pump;
        EditorLayer*           editor = nullptr;
        Path                   original, scratch, output;
        float                  delta = 1.f / 60;
        size_t                 index = 0;

        void Frame(int count = 1)
        {
            while (count-- > 0)
            {
                pump(delta);
                if (editor->m_Startup.Failed())
                    throw std::runtime_error(editor->m_Startup.Error());
                if (auto& view = editor->m_Viewport)
                    if (auto message = view->GetRenderError().Message(); !message.empty())
                        throw std::runtime_error(message);
            }
        }

        Entity Find(const std::string& key)
        {
            auto                                     scene = editor->m_ActiveScene;
            Entity                                   result;
            std::function<void(Entity, std::string)> visit = [&](Entity e, std::string prefix) {
                auto name = e.GetComponent<TagComponent>().Tag;
                auto path = prefix + name;
                if (key == name || key == path || key == "/" + path)
                {
                    if (result)
                        throw std::runtime_error("ambiguous entity " + key);
                    result = e;
                }
                for (auto child : scene->GetChildren(e))
                    visit(child, path + "/");
            };
            for (auto root : scene->GetRootEntities())
                visit(root, "");
            if (!result)
                throw std::runtime_error("entity not found " + key);
            return result;
        }

        PanelManager::Panel& Panel(std::string name)
        {
            if (name == "Inspector")
                name = "Properties";
            for (auto& panel : editor->m_Panels.m_Panels)
                if (panel.Spec.Title == name || panel.Spec.ID == name)
                    return panel;
            throw std::runtime_error("panel not found " + name);
        }

        void Save(const Json& s)
        {
            using namespace RenderHardware;
            auto file = std::filesystem::u8path(s.at("file").get<std::string>()).lexically_normal();
            if (file.has_root_path() || *file.begin() == ".." || file.extension() != ".png")
                throw std::runtime_error("expected relative PNG file");
            int w = session.Width, h = session.Height;
            int x = 0, y = 0, width = w, height = h;
            if (s.contains("crop"))
            {
                auto& c = s["crop"];
                if (c.contains("panel"))
                {
                    auto& panels = editor->m_Panels;
                    auto& p      = Panel(c["panel"]);
                    auto  name   = panels.WindowName(p);
                    if (panels.OpenDrawer() == p.Spec.ID)
                        name = panels.DrawerWindowName(p.Spec.ID);
                    else if (panels.IsInSidebar(p.Spec.ID))
                        name = panels.SidebarWindowName(p.Spec.ID);
                    auto* window = ImGui::FindWindowByName(name.c_str());
                    if (!window || !window->Active || window->Hidden)
                        throw std::runtime_error("panel not visible " + p.Spec.Title);
                    x      = int(window->Pos.x);
                    y      = int(window->Pos.y);
                    width  = int(window->Size.x);
                    height = int(window->Size.y);
                }
                else
                {
                    x      = c["x"];
                    y      = c["y"];
                    width  = c["width"];
                    height = c["height"];
                }
            }
            if (x < 0 || y < 0 || width <= 0 || height <= 0 || x + width > w || y + height > h)
                throw std::runtime_error("crop outside canvas");
            auto device   = GetSharedDevice();
            auto target   = GetVulkanImGuiOffscreenTarget(*session.UI);
            auto bytes    = session.Width * session.Height * 4;
            auto buffer   = device->CreateBuffer({bytes, BufferUsage::CopyDestination, MemoryUsage::Readback});
            auto commands = device->CreateCommandList();
            commands->CopyTextureToBuffer(target, {}, buffer);
            device->Submit(commands);
            device->WaitIdle();
            auto pixels = buffer->Read(0, bytes);
            std::filesystem::create_directories((output / file).parent_path());
            std::ofstream png(output / file, std::ios::binary);
            auto          write = [](void* out, void* data, int n) {
                static_cast<std::ofstream*>(out)->write(static_cast<char*>(data), n);
            };
            if (!stbi_write_png_to_func(write, &png, width, height, 4, pixels.data() + 4 * (y * w + x), 4 * w) ||
                !png.flush())
                throw std::runtime_error("cannot write " + file.u8string());
            CORE_INFO("Captured {} rect {} {} {} {}", file.u8string(), x, y, width, height);
        }

        bool Ready(const Json& s)
        {
            auto& e         = *editor;
            auto& world     = e.m_ActiveScene->GetRenderWorld();
            auto  condition = s.at("condition");
            if (condition == "assetsLoaded")
            {
                auto snapshot = e.m_AssetImports->GetSnapshot();
                if (auto* error = std::get_if<AssetError>(&snapshot))
                    throw std::runtime_error(error->Message);
                auto state = std::get<EditorAssetImportSnapshot>(snapshot).State;
                if (state == EditorAssetImportState::Failed)
                    throw std::runtime_error("asset build failed");
                auto stats = e.m_Viewport->GetAssetCache()->GetTextureStreamingStats();
                return e.m_Viewport->GetLastResult().Complete && state != EditorAssetImportState::Building &&
                       e.m_SceneAssetImports.Empty() && !stats.PendingBytes && !stats.PendingUploads;
            }
            if (!e.m_Viewport->GetLastResult().Complete || session.Compiling ||
                (world.RayMaterials && world.RayMaterials->Pending) ||
                (world.RayTracing && world.RayTracing->Compiling()) ||
                (world.ReferenceScene && world.ReferenceScene->Compiling()))
                return false;
            if (condition == "pathTracerSamples")
                return e.m_Viewport->PathSamples() >= s.at("n").get<unsigned>();
            if (condition == "hitGroupsReady")
                return world.RayTracing || world.ReferenceScene || world.RayMaterials;
            return true;
        }

        void Step(const Json& s)
        {
            namespace fs = std::filesystem;
            auto& e      = *editor;
            auto& vp     = e.m_ViewportPanel;
            auto& panels = e.m_Panels;
            auto  type   = s.at("type").get<std::string>();
            if (type == "openProject")
            {
                if (index)
                    throw std::runtime_error("openProject must be first");
                while (!e.m_Startup.Finished())
                    Frame();
                if (auto* error = std::get_if<AssetError>(&e.m_StartupAssets))
                    throw std::runtime_error(error->Message);
                Frame(2);
                return;
            }
            if (type == "openScene" || type == "selectAsset" || type == "openAssetEditor")
            {
                auto path = fs::u8path(s.at("path").get<std::string>());
                if (path.is_absolute())
                    path = path.lexically_relative(original);
                path = path.lexically_normal();
                if (path.empty() || path.has_root_path() || *path.begin() == "..")
                    throw std::runtime_error("invalid project path");
                path = scratch / path;
                if (!fs::is_regular_file(path))
                    throw std::runtime_error("missing asset " + path.u8string());
                if (type == "openScene")
                {
                    CaptureControls::CameraID = 0;
                    auto result               = e.OpenScene(path);
                    if (auto* error = std::get_if<AssetError>(&result))
                        throw std::runtime_error(error->Message);
                    e.QueueMissingSceneAssets();
                }
                else if (type == "selectAsset")
                {
                    panels.Open(PanelID::ContentBrowser);
                    e.m_ContentBrowserPanel.Reveal(path);
                    if (e.m_ContentBrowserPanel.GetSelectedFiles() != std::vector<Path> {path})
                        throw std::runtime_error("asset outside browser roots");
                }
                else if (s.value("editor", "") == "importSettings")
                    e.OpenImporter(path);
                else if (path.extension() == ".timeline")
                {
                    auto& timeline = e.m_TimelinePanel;
                    auto  owner    = e.m_HierarchyPanel.GetSelected();
                    bool  found    = false;
                    for (auto& choice : timeline.m_Choices)
                        if (choice.Type == AssetType::Timeline && choice.SourcePath == path)
                        {
                            if (!owner || !owner.HasComponent<TimelinePlayerComponent>() ||
                                owner.GetComponent<TimelinePlayerComponent>().Timeline != choice.ID)
                            {
                                owner                             = {};
                                std::function<void(Entity)> visit = [&](Entity entity) {
                                    if (entity.HasComponent<TimelinePlayerComponent>() &&
                                        entity.GetComponent<TimelinePlayerComponent>().Timeline == choice.ID)
                                    {
                                        if (owner)
                                            throw std::runtime_error("select one of the matching timeline players");
                                        owner = entity;
                                    }
                                    for (auto child : e.m_ActiveScene->GetChildren(entity))
                                        visit(child);
                                };
                                for (auto root : e.m_ActiveScene->GetRootEntities())
                                    visit(root);
                                if (!owner)
                                    throw std::runtime_error("no timeline player for " + path.filename().u8string());
                                e.m_HierarchyPanel.SetSelected(owner);
                            }
                            timeline.Open(owner);
                            found = timeline.m_Loaded;
                            break;
                        }
                    if (!found)
                        throw std::runtime_error("timeline unavailable");
                    panels.Open(PanelID::Timeline);
                }
                else if (path.extension() == ".material")
                    e.OpenMaterial(path);
                else if (path.extension() == ".animcontroller")
                    e.m_Controllers.Open(path);
                else
                    throw std::runtime_error("unsupported asset editor");
            }
            else if (type == "layout")
            {
                if (s.contains("path"))
                {
                    std::ifstream input(original / fs::u8path(s.at("path").get<std::string>()), std::ios::binary);
                    if (!input)
                        throw std::runtime_error("missing layout");
                    std::string ini((std::istreambuf_iterator<char>(input)), {});
                    ImGui::LoadIniSettingsFromMemory(ini.data(), ini.size());
                }
                else if (s.at("preset") == "default")
                    panels.ResetLayout();
                else
                    throw std::runtime_error("unknown layout");
            }
            else if (type == "theme")
            {
                if (s.at("name") != "dark")
                    throw std::runtime_error("only dark theme supported");
            }
            else if (type == "scale")
                EditorTheme::Apply(s.at("value"));
            else if (type == "windowSize" || type == "captureSize")
            {
                session.Width  = s.at("width");
                session.Height = s.at("height");
            }
            else if (type == "setViewportSize")
            {
                CaptureControls::Width  = s.at("width");
                CaptureControls::Height = s.at("height");
            }
            else if (type == "selectEntity")
                e.m_HierarchyPanel.SetSelected(Find(s.at(s.contains("path") ? "path" : "name")));
            else if (type == "openPanel" || type == "focusPanel" || type == "closePanel")
            {
                auto& p = Panel(s.at("name"));
                if (type == "closePanel")
                {
                    if (!p.Spec.Closable)
                        throw std::runtime_error("cannot close " + p.Spec.Title);
                    panels.Close(p.Spec.ID);
                }
                else
                    panels.Open(p.Spec.ID);
            }
            else if (type == "expandGroup" || type == "collapseGroup")
            {
                CaptureControls::Expand = type == "expandGroup";
                CaptureControls::Found  = false;
                CaptureControls::Group  = s.at("label");
                Frame();
                CaptureControls::Group.clear();
                if (!CaptureControls::Found)
                    throw std::runtime_error("group not found " + s.at("label").get<std::string>());
            }
            else if (type == "setViewMode")
            {
                const std::vector<std::string> modes {"Lit",
                                                      "Base color",
                                                      "Normals",
                                                      "Wireframe",
                                                      "Cascades",
                                                      "Ray traced instances",
                                                      "Reflection probe weights",
                                                      "Indirect diffuse",
                                                      "Ray traced shadow mask",
                                                      "Path traced"};
                auto                           mode = s.at("mode").get<std::string>();
                if (mode == "Path traced (reference)")
                    mode = "Path traced";
                auto it = std::find(modes.begin(), modes.end(), mode);
                if (it == modes.end())
                    throw std::runtime_error("unknown view mode " + mode);
                vp.m_ViewMode = SceneViewMode(it - modes.begin());
            }
            else if (type == "setCamera")
            {
                glm::mat4 transform;
                if (s.contains("entity"))
                {
                    auto camera = Find(s.at("entity"));
                    if (!camera.HasComponent<CameraComponent>())
                        throw std::runtime_error("entity has no camera");
                    CaptureControls::CameraID = camera.GetUUID();
                    transform                 = e.m_ActiveScene->GetWorldTransform(camera);
                }
                else
                {
                    CaptureControls::CameraID = 0;
                    vp.GetCamera().SetOrthographic(false);
                    auto size                 = vp.GetRenderSize();
                    if (size.x && size.y)
                    {
                        vp.GetCamera().SetViewportSize(1, 1);
                        vp.GetCamera().SetViewportSize(size.x, size.y);
                    }
                    auto vector = [&](const char* key) {
                        auto v = s.at(key).get<std::vector<float>>();
                        return glm::vec3(v[0], v[1], v[2]);
                    };
                    transform = glm::translate(glm::mat4(1), vector("position")) *
                                glm::mat4_cast(glm::quat(glm::radians(vector("rotation"))));
                }
                vp.GetCamera().SetViewMatrix(glm::inverse(transform));
            }
            else if (type == "setTime")
            {
                if (!e.m_TimelinePanel.m_Loaded)
                    throw std::runtime_error("no timeline open");
                e.m_TimelinePanel.SetPlayhead(s.at("seconds"));
                e.m_TimelinePanel.SetPreview(true);
            }
            else if (type == "play")
            {
                e.StartPlay();
                if (!e.m_Play.IsActive())
                    throw std::runtime_error("play failed " + e.m_Play.GetLastUpdateError());
            }
            else if (type == "pause")
            {
                if (!e.m_Play.IsActive())
                    throw std::runtime_error("pause requires play");
                e.m_Play.Pause();
            }
            else if (type == "waitFrames" || type == "stepFrames")
            {
                if (type == "stepFrames" && !e.m_Play.IsActive())
                    throw std::runtime_error("stepFrames requires play");
                for (int n = s.at("n"); n > 0; --n)
                {
                    if (type == "stepFrames")
                    {
                        e.m_Play.Pause();
                        e.m_Play.Step();
                    }
                    Frame();
                }
                return;
            }
            else if (type == "waitUntil")
            {
                using namespace std::chrono;
                auto deadline = steady_clock::now() + milliseconds(s.value("timeoutMs", 60000));
                int  stable   = 0;
                while (stable < 2)
                {
                    Frame();
                    stable = Ready(s) ? stable + 1 : 0;
                    if (steady_clock::now() >= deadline)
                        throw std::runtime_error("timeout waiting for " + s.at("condition").get<std::string>());
                }
                return;
            }
            else if (type == "capture")
            {
                CaptureControls::HideOverlays  = s.value("hideOverlays", false);
                ImGui::GetIO().MouseDrawCursor = !s.value("hideCursor", true);
                const bool gameView            = vp.m_GameView;
                vp.m_GameView |= CaptureControls::HideOverlays;
                Frame();
                vp.m_GameView = gameView;
                Save(s);
                CaptureControls::HideOverlays = false;
                return;
            }
            else
                throw std::runtime_error("unknown step " + type);
            Frame();
        }

        static int Run(const std::vector<std::string>& args)
        {
            namespace fs = std::filesystem;
            CaptureRunner runner;
            auto          cwd = fs::current_path();
            struct Restore
            {
                Path           cwd;
                CaptureRunner& runner;
                ~Restore()
                {
                    OffscreenSession::Current = nullptr;
                    std::error_code ec;
                    fs::current_path(cwd, ec);
                    if (!runner.scratch.empty())
                        fs::remove_all(runner.scratch, ec);
                }
            } restore {cwd, runner};
            FatalError::SetShowDialog(false);
            try
            {
                Path script;
                runner.output = cwd;
                for (size_t i = 1; i < args.size(); i += 2)
                {
                    if (i + 1 == args.size())
                        throw std::runtime_error("missing argument for " + args[i]);
                    auto path = fs::absolute(fs::u8path(args[i + 1]));
                    if (args[i] == "--capture-script")
                        script = path;
                    else if (args[i] == "--capture-out")
                        runner.output = path;
                    else
                        throw std::runtime_error("unknown option " + args[i]);
                }
                std::ifstream input(script);
                if (!input)
                    throw std::runtime_error("cannot read " + script.u8string());
                // Parsing diagnoses its own step index before an application exists.
                auto doc     = Capture::Parse(input);
                runner.delta = doc.value("fixedDeltaTime", runner.delta);
                auto& steps  = doc["steps"];
                if (steps[0]["type"] != "openProject")
                    throw std::runtime_error("step 0 expected openProject first");
                auto project = fs::canonical(script.parent_path() / fs::u8path(steps[0]["path"].get<std::string>()));
                if (project.extension() != ".kproj")
                    throw std::runtime_error("expected .kproj");
                runner.original = project.parent_path();
                // Never let output files become part of the project, even via an existing junction.
                for (size_t n = 0; n < steps.size(); ++n)
                {
                    runner.index = n;
                    if (steps[n]["type"] != "capture")
                        continue;
                    auto file = fs::weakly_canonical(runner.output / fs::u8path(steps[n]["file"].get<std::string>()));
                    auto relative = file.lexically_relative(runner.original);
                    if (!relative.empty() && *relative.begin() != "..")
                        throw std::runtime_error("step " + std::to_string(n) + " output inside project");
                }
                runner.index = 0;
                auto root    = KansFileSystem::FindEditorRoot(KansFileSystem::GetExecutableDirectory(), cwd);
                if (!root)
                    throw std::runtime_error("editor root not found");
                auto temp =
                    fs::temp_directory_path() /
                    ("kans-capture-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
                if (!fs::create_directory(temp))
                    throw std::runtime_error("cannot create temporary project");
                runner.scratch = temp;
                for (auto& entry : fs::directory_iterator(runner.original))
                {
                    auto relative = temp.lexically_relative(entry.path());
                    if ((!relative.empty() && *relative.begin() != "..") || entry.path().filename() == ".git")
                        continue;
                    fs::copy(entry.path(),
                             temp / entry.path().filename(),
                             fs::copy_options::recursive | fs::copy_options::skip_symlinks);
                }
                fs::current_path(*root);
                OffscreenSession::Current = &runner.session;
                ApplicationSpecification spec;
                spec.Name                 = "KansEditor Capture";
                spec.ConfigPath           = (fs::current_path() / "KansEditor.ini").string();
                spec.Width                = 320;
                spec.Height               = 200;
                spec.ShowFatalErrorDialog = false;
                Application app(spec);
                runner.editor = new EditorLayer(temp / project.filename());
                app.PushLayer(runner.editor);
                runner.session.Run = [&](OffscreenSession::Pump pump) {
                    runner.pump = std::move(pump);
                    for (auto& step : steps)
                    {
                        runner.Step(step);
                        ++runner.index;
                    }
                };
                app.run();
                return 0;
            }
            catch (const std::exception& error)
            {
                if (!runner.editor)
                {
                    CORE_ERROR("Capture startup failed: {}", error.what());
                    std::fprintf(stderr, "Capture startup failed: %s\n", error.what());
                    return EXIT_FAILURE;
                }
                CORE_ERROR("Capture step {} failed: {}", runner.index, error.what());
                std::fprintf(stderr, "Capture step %zu failed: %s\n", runner.index, error.what());
                return 1;
            }
        }
    };
} // namespace Kans
