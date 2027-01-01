#include <chrono>
#include "Kans3D/Core/FileSystem/ToolPicture.h"
#include "Kans3D/Project/ProjectFile.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "Kans3D/Asset/Importer/ImporterRegistry.h"
#include <fstream>
#include "Kans3D/Core/Debug/FatalError.h"
#include "Kans3D/ImGui/OffscreenSession.h"
#include "Kans3D/RHI/Backend.h"
#include "Kans3D/Renderer/RayTracing/RayTracingScene.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Renderer/Resource/RenderAssetCache.h"
#include "Debug/CaptureControls.h"
#include "Debug/CaptureScript.h"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../../Kans3D/vendor/GLFW/deps/stb_image_write.h"

namespace Kans::RenderHardware
{
    Handle<Texture> GetVulkanImGuiOffscreenTarget(ImGuiRenderer&);
}

namespace Kans
{
    std::filesystem::path EditorLayer::FinishToolCapture()
    {
        std::ifstream input(m_CaptureFile, std::ios::binary);
        std::string   type;
        int           width = 0, height = 0, range = 0;
        input >> type >> width >> height >> range;
        if (type != "P6" || range != 255 || width <= 0 || height <= 0 || width > 16384 || height > 16384 ||
            input.get() != '\n')
            throw std::runtime_error("Invalid window capture");
        int x = int(m_CaptureRegion.Min.x * width), y = int(m_CaptureRegion.Min.y * height);
        int w = int(m_CaptureRegion.Max.x * width) - x, h = int(m_CaptureRegion.Max.y * height) - y;
        if (x < 0 || y < 0 || w <= 0 || h <= 0 || x + w > width || y + h > height)
            throw std::runtime_error("Panel outside main window");
        std::vector<char> pixels(size_t(w) * h * 3);
        auto              start = input.tellg();
        for (int i = 0; i < h; ++i)
        {
            input.seekg(start + std::streamoff(3 * ((y + i) * width + x)));
            if (!input.read(pixels.data() + size_t(i) * w * 3, 3 * w))
                throw std::runtime_error("Incomplete window capture");
        }
        input.close();
        std::filesystem::remove(m_CaptureFile);
        auto file = m_CaptureFile;
        file.replace_extension(".png");
        CheckPngOutput(file, {});
        SavePngOutput(file, stbi_write_png_to_func, w, h, 3, pixels.data(), w * 3);
        return file;
    }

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
        bool                   widgetDrag = false;

        void Frame(int count = 1)
        {
            while (count-- > 0)
            {
                CaptureControls::AssetPending = false;
                pump(delta);
                if (editor->m_Startup.Failed())
                    throw std::runtime_error(editor->m_Startup.Error());
                if (auto& view = editor->m_Viewport)
                    if (auto message = view->GetRenderError().Message(); !message.empty())
                        throw std::runtime_error(message);
            }
        }

        struct Candidates
        {
            std::string Text;
            int         Count = 0;
            void        Add(const std::string& name)
            {
                if (Count < 40)
                    Text += (Count ? ", " : "") + name;
                else if (Count == 40)
                    Text += ", ...";
                ++Count;
            }
        };

        Entity Find(const std::string& key)
        {
            auto                                     scene = editor->m_ActiveScene;
            Candidates                               names;
            Entity                                   result;
            std::function<void(Entity, std::string)> visit = [&](Entity e, std::string prefix) {
                auto name = e.GetComponent<TagComponent>().Tag;
                auto path = prefix + name;
                names.Add(path);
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
                throw std::runtime_error("entity not found '" + key + "'; entities: " + names.Text);
            return result;
        }

        struct PanelRef
        {
            PanelManager*        Manager;
            PanelManager::Panel* Entry;
            ImGuiWindow*         Window;
        };

        PanelRef Panel(std::string name, bool visible = false)
        {
            if (name == "Inspector")
                name = PanelID::Properties;
            // A literal crop can still show the empty Properties hint.
            if (visible && name == PanelID::Properties && !editor->m_Panels.VisiblePanel(name))
                name = editor->CapturePanel(name);
            Candidates names;
            PanelRef   result {};
            auto       consider = [&](const std::string& title, const std::string& id, PanelRef panel) {
                if (visible && (!panel.Window || !panel.Window->Active || panel.Window->Hidden))
                    return;
                names.Add(title == id ? title : title + " (" + id + ")");
                if (name == title || name == id)
                    result = panel;
            };
            auto inspect = [&](PanelManager& manager) {
                for (auto& p : manager.m_Panels)
                {
                    auto window = manager.WindowName(p);
                    if (manager.OpenDrawer() == p.Spec.ID)
                        window = manager.DrawerWindowName(p.Spec.ID);
                    else if (manager.IsInSidebar(p.Spec.ID))
                        window = manager.SidebarWindowName(p.Spec.ID);
                    consider(p.Spec.Title, p.Spec.ID, {&manager, &p, ImGui::FindWindowByName(window.c_str())});
                }
            };
            for (auto* asset : editor->AssetEditors())
            {
                if (asset->Active() || asset->MainActive())
                    inspect(asset->Panels());
                if (visible && asset->HostWindow())
                    consider(
                        asset->GetConfig().Title, asset->GetConfig().Kind, {nullptr, nullptr, asset->HostWindow()});
            }
            inspect(editor->m_Panels);
            if (!result.Entry && !result.Window)
                throw std::runtime_error("panel not found '" + name + "'; panels: " + names.Text);
            return result;
        }

        static std::string Label(std::string text)
        {
            if (auto suffix = text.find("##"); suffix != std::string::npos)
                text.resize(suffix);
            auto pos = text.rfind(" (");
            if (pos != std::string::npos && text.back() == ')' && pos + 3 < text.size() &&
                text.find_first_not_of("0123456789", pos + 2) == text.size() - 1)
                text.resize(pos);
            return text;
        }

        CaptureControls::Item Locate(const Json& s)
        {
            // Before Scene Settings had its own tab, an empty selection exposed its rows in Properties.
            auto scope = editor->CapturePanel(s.value("panel", ""));
            if (scope == PanelID::SceneSettings && !editor->m_Panels.VisiblePanel(scope))
            {
                editor->m_Panels.Open(scope);
                Frame();
            }
            std::vector<CaptureControls::Item> items;
            struct Reset
            {
                ~Reset() { CaptureControls::Items = nullptr; }
            } reset;
            CaptureControls::Items = &items;
            Frame();
            auto*                 panel  = scope.empty() ? nullptr : Panel(scope, true).Window;
            auto                  label  = s.at("label").get<std::string>();
            auto                  key    = Label(label);
            bool                  scroll = s.at("type") == "scrollTo";
            Candidates            names, matches;
            CaptureControls::Item found {};
            for (auto& item : items)
            {
                auto* window = item.Window;
                while (window->Flags & ImGuiWindowFlags_ChildWindow && window->ParentWindow && !window->DockIsActive)
                    window = window->ParentWindow;
                if (panel && window != panel)
                    continue;
                if (window->Hidden || (!scroll && !item.Key) || item.Label.empty())
                    continue;
                names.Add(item.Label);
                if (Label(item.Label) == key)
                {
                    found = item;
                    matches.Add(window->Name);
                }
            }
            std::string kind = scroll ? "label" : "group";
            if (!found.Window)
                throw std::runtime_error(kind + " not found '" + label + "'; " + kind + "s in " +
                                         (scope.empty() ? "visible panels" : scope) + ": " + names.Text);
            if (matches.Count > 1)
                throw std::runtime_error("ambiguous " + kind + " '" + label + "' in " + matches.Text);
            return found;
        }

        void Scroll(const Json& s)
        {
            auto  item    = Locate(s);
            float initial = item.Y;
            auto  align   = s.value("align", "top");
            float ratio   = align == "center" ? 0.5f : align == "bottom" ? 1.f : 0.f;
            // A card is an auto-sized child. Scroll its enclosing list, then any outer scroll regions.
            for (auto* w = item.Window; w; w = w->ParentWindow)
            {
                if (w->ScrollMax.y > 0 && !(w->ChildFlags & ImGuiChildFlags_AutoResizeY))
                {
                    float offset = (w->InnerRect.GetHeight() - item.Height) * ratio;
                    ImGui::SetScrollY(w, w->Scroll.y + item.Y - w->InnerRect.Min.y - offset);
                    item = Locate(s);
                }
                if (!(w->Flags & ImGuiWindowFlags_ChildWindow) || w->DockIsActive)
                    break;
            }
            CORE_INFO("Scrolled {} y {} {} {}", item.Label, initial, item.Y, item.Height);
        }

        void LayoutAsset(const Json& s, const Path& path)
        {
            auto dock = s.value("dock", "");
            if (s.contains("host"))
                dock = s["host"] == "main" ? "tab" : "floating";
            const bool floating = dock == "floating";
            ImGuiWindow* window = nullptr;
            auto& panels = editor->m_Panels;
            auto id = panels.m_LastOpened;
            AssetEditorWindow* asset = nullptr;
            for (auto* candidate : editor->AssetEditors())
                if (candidate->Find(path))
                    asset = candidate;
            if (asset)
            {
                auto host = asset->HostOf(path);
                if (!host)
                    throw std::runtime_error("asset editor did not open");
                auto target = dock.empty() ? *host :
                              floating     ? AssetEditorHost::NewWindow :
                                             AssetEditorHost::MainWindow;
                if (*host != target)
                    asset->Move(asset->Find(path), target);
                asset->ShowLayoutIn(target);
                for (int attempt = 0; attempt < 16; ++attempt)
                {
                    Frame();
                    if (asset->LayoutFrame() == ImGui::GetFrameCount() && asset->LayoutHost() == target)
                        break;
                    if (attempt == 15)
                        throw std::runtime_error("asset editor layout unavailable");
                }
                if (target == AssetEditorHost::NewWindow)
                    window = asset->HostWindow();
            }
            else if (!id.empty())
            {
                if (id == PanelID::AssetImporter && s.value("editor", "") != "importSettings")
                {
                    auto registry = CreateDefaultImporterRegistry();
                    if (!std::holds_alternative<RegisteredImporter>(std::get<ImporterRegistry>(registry).Resolve(path)))
                        throw std::runtime_error("unsupported asset editor " + path.extension().u8string());
                }
                if (id == PanelID::AssetImporter && editor->m_ProductImportPanel.SelectedFile() != path)
                    throw std::runtime_error("importer did not select " + path.u8string());
                if (dock == "tab")
                    panels.DockInLayout(id);
                Frame(2);
                window = Panel(id, true).Window;
                if (floating)
                    ImGui::SetWindowDock(window, 0, ImGuiCond_Always);
                else if (dock == "tab" && (!window->DockNode || window->DockNode->IsFloatingNode()))
                    ImGui::SetWindowDock(window, panels.m_DockSpace, ImGuiCond_Always);
            }
            else if (editor->m_ClothInfo == path)
            {
                Frame(2);
                id = "ClothInfo";
                window = ImGui::FindWindowByName("###ClothInfo");
                if (window && !dock.empty())
                    ImGui::SetWindowDock(window, floating ? 0 : panels.m_DockSpace, ImGuiCond_Always);
            }
            else
                throw std::runtime_error("unsupported asset editor " + path.extension().u8string());
            if (s.contains("width") || s.contains("height"))
            {
                Frame();
                if (!window)
                    throw std::runtime_error("editor window unavailable");
                int width = s.value("width", int(window->Size.x));
                int height = s.value("height", int(window->Size.y));
                if (width > session.Width || height > session.Height)
                    throw std::runtime_error("editor size outside canvas");
                ImGui::SetWindowPos(window, {float((session.Width - width) / 2), float((session.Height - height) / 2)});
                ImGui::SetWindowSize(window, {float(width), float(height)});
            }
            if (s.contains("rect"))
            {
                auto& r = s["rect"];
                int   x = r["x"], y = r["y"], width = r["width"], height = r["height"];
                if (!window || x + width > session.Width || y + height > session.Height)
                    throw std::runtime_error("floating rect outside canvas");
                ImGui::SetWindowPos(window, {float(x), float(y)});
                ImGui::SetWindowSize(window, {float(width), float(height)});
            }
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
            for (int settled = 0; settled < 2;)
            {
                Frame();
                if (std::chrono::steady_clock::now() > deadline)
                    throw std::runtime_error("editor did not finish drawing " + path.u8string());
                bool drawn = window && window->Active && !window->Hidden && !window->Collapsed;
                if (!asset && drawn && !dock.empty())
                {
                    auto* node = window->DockNode;
                    while (node && node->ParentNode)
                        node = node->ParentNode;
                    drawn = floating ? !node || node->IsFloatingNode() : node && node->IsDockSpace();
                }
                if (asset)
                {
                    const auto host = asset->LayoutHost();
                    const auto* active = host == AssetEditorHost::MainWindow ? asset->MainActive() : asset->Active();
                    drawn = asset->LayoutFrame() == ImGui::GetFrameCount() && active == asset->Find(path) &&
                            asset->HostOf(path) == host;
                }
                const bool pending = CaptureControls::AssetPending || session.Compiling ||
                                     editor->m_ContentBrowserPanel.ThumbnailsPending() ||
                                     (editor->m_MaterialThumbnails && editor->m_MaterialThumbnails->Stats().VisiblePending);
                settled = drawn && !pending ? settled + 1 : 0;
            }
            if ((s.contains("width") && window->Size.x != s["width"].get<float>()) ||
                (s.contains("height") && window->Size.y != s["height"].get<float>()))
                throw std::runtime_error("could not size editor window");
            CORE_INFO("Drew asset editor {} for {}", asset ? asset->GetConfig().Kind : id, path.filename().u8string());
            if (s.contains("rect"))
            {
                auto& r = s["rect"];
                if (window->Pos.x != r["x"].get<float>() || window->Pos.y != r["y"].get<float>() ||
                    window->Size.x != r["width"].get<float>() || window->Size.y != r["height"].get<float>())
                    throw std::runtime_error("could not place floating editor at requested rect");
            }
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
                    auto* window = Panel(c["panel"], true).Window;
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
            CheckPngOutput(output / file, {});
            SavePngOutput(
                output / file, stbi_write_png_to_func, width, height, 4, pixels.data() + 4 * (y * w + x), 4 * w);
            CORE_INFO("Captured {} rect {} {} {} {}", file.u8string(), x, y, width, height);
            if (editor->m_Viewport)
            {
                const auto& view = editor->m_Viewport->GetLastResult().View;
                CORE_INFO("Spot shadow budget {} half rate {}", view.MaxShadowedSpotLights, view.HalfRateSpotShadows);
            }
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
                const auto& job = std::get<EditorAssetImportSnapshot>(snapshot);
                auto state = job.State;
                if (state == EditorAssetImportState::Failed || job.SessionError)
                {
                    const auto& error = job.Error ? job.Error : job.SessionError;
                    throw std::runtime_error("Asset build failed for " + job.SourcePath + ": " +
                                             (error ? error->Message : "unknown import failure"));
                }
                if (state != EditorAssetImportState::Building && e.m_SceneAssetImports.Empty())
                    for (const auto& [request, error] : e.m_Viewport->GetLastResult().MissingAssets.Items)
                        if (error)
                            throw std::runtime_error("Asset load failed for " + request.first.ToString() + ": " +
                                                     error->Message);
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
                else
                {
                    panels.m_LastOpened.clear();
                    if (s.value("editor", "") == "importSettings")
                        e.OpenImporter(path);
                    else if (path.extension() == ".cs" || path.extension() == ".kans")
                        throw std::runtime_error("unsupported asset editor " + path.extension().u8string());
                    else
                        e.m_ContentBrowserPanel.OpenSource(path);
                }
                if (type == "openAssetEditor")
                {
                    LayoutAsset(s, path);
                    if (s.contains("animation"))
                    {
                        auto* designer = e.m_UIDesigner.Find(path);
                        const auto name = s.at("animation").get<std::string>();
                        if (!designer || !designer->SelectAnimation(name))
                            throw std::runtime_error("Missing UI animation " + name);
                        designer->SeekAnimation(s.value("seconds", 0.0));
                        Frame(2);
                    }
                    if (s.contains("widgetID"))
                    {
                        auto* designer = e.m_UIDesigner.Find(path);
                        const auto id = s.at("widgetID").get<uint64_t>();
                        const auto contains =
                            [&](auto&& self, const std::vector<UIWidget>& widgets, uint64_t wanted) -> bool {
                            for (const auto& widget : widgets)
                                if (widget.ID == wanted || self(self, widget.Children, wanted))
                                    return true;
                            return false;
                        };
                        if (!designer || !contains(contains, std::as_const(*designer).Data().Widgets, id))
                            throw std::runtime_error("missing UI Designer widget " + std::to_string(id));
                        designer->Select(id);
                        if (s.contains("alsoSelect"))
                            for (auto& other : s.at("alsoSelect"))
                            {
                                auto wanted = other.get<uint64_t>();
                                if (!contains(contains, std::as_const(*designer).Data().Widgets, wanted))
                                    throw std::runtime_error("missing UI Designer widget " + std::to_string(wanted));
                                designer->Select(wanted, true);
                            }
                        if (s.contains("resolution"))
                        {
                            const auto& size = s.at("resolution");
                            designer->SetResolution({size.at(0).get<float>(), size.at(1).get<float>()});
                        }
                        if (s.contains("previewDropdown"))
                            designer->PreviewDropdown(s.at("previewDropdown").get<bool>());
                        if (s.contains("previewTooltip"))
                            designer->PreviewTooltip(s.at("previewTooltip").get<bool>());
                        Frame(2);
                        if (s.contains("dragWidget"))
                        {
                            const auto box = designer->ScreenRect(id);
                            if (!box)
                                throw std::runtime_error("missing drag target");
                            widgetDrag         = true;
                            const auto& motion = s.at("dragWidget");
                            const float x      = box->x + (box->z - box->x) * s.value("grabX", .5f);
                            const float y      = box->y + (box->w - box->y) * s.value("grabY", .5f);
                            const float zoom   = designer->Canvas().Zoom;
                            auto&       io     = ImGui::GetIO();
                            io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
                            io.AddMousePosEvent(x, y);
                            Frame();
                            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
                            Frame();
                            io.AddMousePosEvent(x + motion.at(0).get<float>() * zoom,
                                                y + motion.at(1).get<float>() * zoom);
                            Frame(2);
                        }
                    }
                    return;
                }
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
                if (s.at("name") != "dark" && s.at("name") != "light")
                    throw std::runtime_error("unknown editor theme");
                EditorTheme::PreviewLight(s.at("name") == "light");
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
            else if (type == "serveEditor")
            {
                auto until = EditorLink::Clock::now() + std::chrono::seconds(s.at("seconds").get<int>());
                if (!e.m_Tools)
                    throw std::runtime_error("Enable editor tools for serveEditor");
                std::filesystem::create_directories(output);
                std::ofstream(output / "ready.json") << Json(e.m_ProjectFile.generic_u8string());
                uint64_t last = 0;
                while (!std::filesystem::exists(output / "close"))
                {
                    if (EditorLink::Clock::now() > until)
                        throw std::runtime_error("Timed out waiting for editor test");
                    Frame();
                    if (last != e.m_Question)
                    {
                        last = e.m_Question;
                        std::ofstream(output / "question") << last;
                    }
                }
                e.m_Tools.reset();
                e.m_Question = 0;
            }
            else if (type == "toolCall")
            {
                if (!e.m_Tools)
                    throw std::runtime_error("Editor tools unavailable");
                int    repeat  = s.contains("repeat") ? Capture::Count(s, "repeat", 10000) : 1;
                double longest = 0, pumpAtPeak = 0, maxPump = 0;
                for (int iteration = 0; iteration < repeat; ++iteration)
                {
                    auto response = std::make_shared<Json>();
                    auto op       = s.at("op").get<std::string>();
                    const bool dragging = s.value("dragSelection", false);
                    if (dragging)
                    {
                        auto& panel = e.m_ViewportPanel;
                        auto selected = e.m_HierarchyPanel.GetSelected();
                        if (!selected)
                            throw std::runtime_error("Select an entity to drag");
                        panel.SetTool(ViewportPanel::Tool::Move);
                        panel.GetCamera().SetRotation(0.f, -0.3f);
                        Frame(2);
                        auto rect = panel.GetImageRect();
                        auto view = Gizmo::View::From(panel.GetCamera(), rect.Position, rect.Size);
                        auto pivot = selected.GetComponent<TransformComponent>().Position;
                        auto scale = Gizmo::TransformGizmo::WorldSize(view, pivot, panel.ToolbarSettings());
                        auto point = view.ToScreen(pivot + glm::vec3(.65f * scale, 0, 0)).value();
                        auto& io = ImGui::GetIO();
                        io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
                        io.AddMousePosEvent(point.x, point.y);
                        Frame(2);
                        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
                        Frame();
                        io.AddMousePosEvent(point.x + 32, point.y);
                        Frame(2);
                        if (!panel.IsGizmoDragging() || selected.GetComponent<TransformComponent>().Position == pivot)
                            throw std::runtime_error("Translation gizmo did not move the selection");
                    }
                    e.m_Tools->SubmitLocal(s.value("client", "Capture"),
                                           op,
                                           s.value("args", Json::object()),
                                           [response](Json result) { *response = std::move(result); });
                    auto start = std::chrono::steady_clock::now();
                    Frame();
                    if (dragging)
                    {
                        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
                        Frame(2);
                        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouse;
                    }
                    auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
                    if (elapsed.count() > longest)
                        pumpAtPeak = e.m_PumpMs;
                    maxPump = std::max(maxPump, e.m_PumpMs);
                    longest = std::max(longest, elapsed.count());
                    if (s.value("pending", false))
                    {
                        if (!response->is_null())
                            throw std::runtime_error("Expected a pending operation");
                        return;
                    }
                    auto until = start + std::chrono::seconds(90);
                    while (response->is_null() && std::chrono::steady_clock::now() < until)
                        Frame();
                    if (response->is_null())
                        throw std::runtime_error("Timed out waiting for " + op);
                    if (iteration + 1 == repeat)
                        CORE_INFO("Tool {} ({} calls, longest frame {} ms, pump then {} ms, max pump {} ms) {}",
                                  op,
                                  repeat,
                                  longest, pumpAtPeak, maxPump,
                                  response->dump().substr(0, 512));
                    if (s.contains("expected") && response->at("result").at("value") != s.at("expected"))
                        throw std::runtime_error("Unexpected tool result " + response->dump());
                    if (s.contains("dirty") && e.m_History.IsModified() != s.at("dirty").get<bool>())
                        throw std::runtime_error("Unexpected scene dirty state after " + op);
                    if (response->contains("error") != s.value("error", false))
                        throw std::runtime_error(response->dump());
                }
                return; // The next request can arrive on the very next frame.
            }
            else if (type == "editTag")
            {
                auto item = e.m_HierarchyPanel.GetSelected();
                if (!item)
                    throw std::runtime_error("Select an entity first");
                item.PatchComponent<TagComponent>([&](auto& tag) { tag.Tag = s.at("value").get<std::string>(); });
                e.m_EditPending = true;
                Frame();
            }
            else if (type == "selectEntity")
                e.m_HierarchyPanel.SetSelected(Find(s.at(s.contains("path") ? "path" : "name")));
            else if (type == "openPanel" || type == "focusPanel" || type == "closePanel")
            {
                auto  panel = Panel(s.at("name"));
                auto& p = *panel.Entry;
                if (p.Spec.ID == PanelID::ProjectSettings && s.value("page", "") == "UI")
                    e.m_ProjectSettingsPanel.ShowPage(ProjectSettingsPanel::Page::UI);
                if (type == "closePanel")
                {
                    if (!p.Spec.Closable)
                        throw std::runtime_error("cannot close " + p.Spec.Title);
                    panel.Manager->Close(p.Spec.ID);
                }
                else
                {
                    panel.Manager->Open(p.Spec.ID);
                    if (s.contains("width") || s.contains("height"))
                    {
                        Frame(2);
                        auto*      window = Panel(s.at("name"), true).Window;
                        const auto width  = s.value("width", int(window->Size.x));
                        const auto height = s.value("height", int(window->Size.y));
                        if (width <= 0 || height <= 0 || width > session.Width || height > session.Height)
                            throw std::runtime_error("panel size outside canvas");
                        ImGui::SetWindowDock(window, 0, ImGuiCond_Always);
                        Frame();
                        ImGui::SetWindowPos(window,
                                            {float((session.Width - width) / 2), float((session.Height - height) / 2)});
                        ImGui::SetWindowSize(window, {float(width), float(height)});
                    }
                }
            }
            else if (type == "expandGroup" || type == "collapseGroup")
            {
                auto item = Locate(s);
                item.Storage->SetBool(item.Key, type == "expandGroup");
                Frame(); // Let auto-sized cards update before the next lookup.
            }
            else if (type == "scrollTo")
                Scroll(s);
            else if (type == "set2D")
            {
                CaptureControls::CameraID = 0;
                vp.Set2D(s.at("enabled").get<bool>());
                vp.SetUnlitSprites(s.value("unlit", false));
                if (vp.Is2D() && s.value("rectangle", false))
                    vp.SetTool(ViewportPanel::Tool::Rectangle);
                if (s.value("frame", false))
                    vp.FocusSelection();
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
                vp.Set2D(false);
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
            else if (type == "timelineRecord")
            {
                auto& panel = e.m_TimelinePanel;
                auto action = s.at("action").get<std::string>();
                if (action == "autoKey")
                    panel.SetAutoKey(s.value("enabled", true), s.value("addTracks", false));
                else if (action == "options")
                {
                    panel.Recorder.Sources.clear();
                    for (auto entity : e.m_HierarchyPanel.GetSelection())
                        panel.Recorder.Sources.push_back({entity.GetUUID(), true, true});
                    panels.Open(PanelID::TakeRecorder);
                    if (s.contains("dock"))
                        LayoutAsset(s, e.m_ScenePath);
                }
                else if (action == "start")
                {
                    panel.StartTake();
                    if (!panel.m_Recording)
                        throw std::runtime_error(panel.m_TakeMessage);
                }
                else if (action == "stop" && panel.m_Recording)
                    panel.StopTake();
                else if (action == "insert")
                {
                    panel.RefreshTakes();
                    if (panel.m_Recent.empty() || !panel.InsertTake(panel.m_Recent.front()))
                        throw std::runtime_error(panel.m_TakeMessage + " " + panel.GetStatus());
                }
                else
                    throw std::runtime_error("Invalid timeline recording action: " + action);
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
                std::vector<std::string> required;
                std::function<void(Entity)> collect = [&](Entity entity) {
                    if (entity.HasComponent<ScriptComponent>())
                        for (const auto& entry : entity.GetComponent<ScriptComponent>().Entries)
                            if (entry.Enabled && !entry.ClassName.empty())
                                required.push_back(entry.ClassName);
                    for (auto child : e.m_ActiveScene->GetChildren(entity))
                        collect(child);
                };
                for (auto root : e.m_ActiveScene->GetRootEntities())
                    collect(root);
                if (!required.empty())
                {
                    const std::string build = "Project scripts are not built. Run dotnet build Scripts/GameScripts.csproj -c Debug in the project directory.";
                    // Capture never auto-builds. A newer editor core can mark an existing assembly dirty.
                    if (!e.m_ToolReloaded)
                    {
                        if (!fs::is_regular_file(e.ScriptAssemblyPath()))
                            throw std::runtime_error(build);
                        auto error = ScriptTools::LoadProject(e.ScriptProjectPath(), e.ScriptAssemblyPath(), false, e.m_ScriptSources);
                        if (!error.empty())
                            throw std::runtime_error(error + ". " + build);
                        e.m_ToolReloaded = true;
                    }
                    const auto classes = ScriptEngine::GetEntityClasses(true);
                    for (const auto& name : required)
                        if (std::find(classes.begin(), classes.end(), name) == classes.end())
                            throw std::runtime_error("Missing script " + name + ". " + build);
                }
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
                if (std::exchange(widgetDrag, false))
                {
                    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
                    Frame();
                    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouse;
                }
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
                if (!IsProjectFileName(project))
                    throw std::runtime_error("expected .kproj");
                const auto selected = LoadProjectFile(project);
                if (const auto* error = std::get_if<AssetError>(&selected))
                    throw std::runtime_error(error->Message);
                if (auto error = ProjectVersionProblem(std::get<ProjectFile>(selected)))
                    throw std::runtime_error(error->Message);
                runner.original = project.parent_path();
                // Never let output files become part of the project, even via an existing junction.
                for (size_t n = 0; n < steps.size(); ++n)
                {
                    runner.index = n;
                    if (steps[n]["type"] != "capture")
                        continue;
                    auto destination = runner.output / fs::u8path(steps[n]["file"].get<std::string>());
                    CheckPngOutput(destination, {script, project});
                    auto file     = fs::weakly_canonical(destination);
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
                    if ((!relative.empty() && *relative.begin() != "..") || entry.path().filename() == ".git" ||
                        entry.path().filename() == ".kans-project.lock" || entry.path().filename() == ".kans-autosave")
                        continue;
                    fs::copy(entry.path(),
                             temp / entry.path().filename(),
                             fs::copy_options::recursive | fs::copy_options::skip_symlinks);
                }
                fs::current_path(*root);
                CaptureControls::PreviewLighting = steps[0].value("previewLighting", false);
                OffscreenSession::Current = &runner.session;
                ApplicationSpecification spec;
                spec.Name                 = "KansEditor Capture";
                spec.ConfigPath           = (fs::current_path() / "KansEditor.ini").u8string();
                spec.Width                = 320;
                spec.Height               = 200;
                spec.ShowFatalErrorDialog = false;
                Application app(spec);
                runner.editor = new EditorLayer(temp / project.filename());
                runner.editor->m_ToolCapture = [&](std::string panel) {
                    auto file = "editor-" + std::to_string(uint64_t(UUID{})) + ".png";
                    Json request = {{"file",file}};
                    if (!panel.empty()) request["crop"] = {{"panel",panel}};
                    runner.Save(request);
                    return runner.output / file;
                };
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
