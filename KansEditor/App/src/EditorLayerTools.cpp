#include <ctime>
#include <set>
#include <yaml-cpp/yaml.h>
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/RHI/Backend.h"
#include "Kans3D/Scene/SceneSerializer.h"
#include "EditorLayer.h"
#include "KansEditorCore/EditorAssetImportService.h"
#include "KansEditorCore/SceneOperations.h"
#include "KansEditorCore/SceneQueries.h"
#include "UI/EditorIcons.h"
#include "UI/PropertyGrid.h"

namespace Kans
{

    namespace
    {
        using Json = nlohmann::json;
        const Json& LiveCatalog()
        {
            static const Json entries = [] {
                Json all = Json::array();
                for (auto& entry : SceneOperations::Catalog())
                {
                    auto op = entry.at("name");
                    if (op != "new" && op != "close" && op != "save_as" && op != "revert" && op != "asset" &&
                        op != "assets" && op != "text")
                        all.push_back(entry);
                }
                auto add = [&](const char* name,
                               const char* description,
                               bool        read,
                               Json        properties,
                               Json        required = Json::array()) {
                    all.push_back({{"name", name},
                                   {"description", description},
                                   {"access", read ? "read" : "edit"},
                                   {"schema",
                                    {{"type", "object"},
                                     {"properties", properties},
                                     {"required", required},
                                     {"additionalProperties", false}}}});
                };
                Json str = {{"type", "string"}}, num = {{"type", "number"}}, empty = Json::object();
                add("selection", "Read selected entity", true, empty);
                add("select", "Select an entity or clear selection", false, {{"entity", str}});
                add("focus", "Frame the entity in the viewport", false, {{"entity", str}}, {"entity"});
                add("camera", "Read editor camera", true, empty);
                add("set_camera",
                    "Change editor camera",
                    false,
                    {{"yaw", num},
                     {"pitch", num},
                     {"distance", num},
                     {"focus", {{"type", "array"}, {"items", num}, {"minItems", 3}, {"maxItems", 3}}},
                     {"orthographic", {{"type", "boolean"}}}});
                add("viewport", "Read viewport options", true, empty);
                add("set_viewport", "Change viewport options", false, {{"gizmo", str}, {"shading", str}});
                add("panels", "Read panel visibility", true, empty);
                add("show_panel", "Open a panel", false, {{"panel", str}}, {"panel"});
                add("focus_panel", "Activate a panel", false, {{"panel", str}}, {"panel"});
                add("open_asset", "Open a project asset", false, {{"asset", str}}, {"asset"});
                add("play_state", "Read play state", true, empty);
                add("capture", "Capture a panel or window", true, {{"panel", str}});
                return all;
            }();
            return entries;
        }
    } // namespace

    void EditorLayer::DrawActivity()
    {
        if (!m_Tools)
        {
            ImGui::TextWrapped(
                "%s", m_LinkFailed ? "Local connection unavailable." : "Tools disabled in Editor Preferences.");
            return;
        }
        if (ImGui::Button(m_Tools->Stopped ? "Resume" : "Stop"))
            m_Tools->Stopped = !m_Tools->Stopped;
        ImGui::SameLine();
        ImGui::Checkbox("Errors only", &m_ErrorsOnly);
        if (PropertyGrid::BeginGroup("Connected clients"))
        {
            auto clients = m_Tools->Clients();
            if (clients.empty())
                PropertyGrid::Text("Clients", "None connected");
            for (auto* client : clients)
            {
                ImGui::PushID(client);
                const char* levels[] = {"Read", "Edit", "Edit without asking"};
                PropertyGrid::Combo(client->Name.c_str(), levels, 3, client->Access, nullptr);
                ImGui::PopID();
            }
            PropertyGrid::EndGroup();
        }
        if (!PropertyGrid::BeginGroup("Recent operations"))
            return;
        PropertyGrid::EndGroup();
        if (m_Activity.empty())
            ImGui::TextWrapped("Operations will appear here as clients use the editor.");
        size_t expandedUntil = 0;
        for (size_t i = 0; i < m_Activity.size(); ++i)
        {
            auto& row = m_Activity[i];
            if (m_ErrorsOnly && row.Error.empty())
                continue;
            size_t end = i + 1;
            if (i >= expandedUntil && row.Read && row.Error.empty())
                while (end < m_Activity.size() && m_Activity[end].Read && m_Activity[end].Error.empty() &&
                       m_Activity[end].Client == row.Client)
                    ++end;
            bool group = end > i + 1;
            int  count = row.Stamp ? m_History.StepsThrough(row.Stamp) : 0;
            ImGui::PushID(&row);
            const auto pos     = ImGui::GetCursorScreenPos();
            float      w       = ImGui::GetContentRegionAvail().x;
            float      line    = ImGui::GetTextLineHeightWithSpacing();
            auto*      draw    = ImGui::GetWindowDrawList();
            bool       undo    = count && !m_Play.IsActive();
            float      right   = pos.x + w - (undo ? ImGui::GetFrameHeight() : 0);
            bool       clicked = ImGui::InvisibleButton("##row", {std::max(1.f, right - pos.x), 2 * line});
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s%s%s", row.Label.c_str(), row.Error.empty() ? "" : "\n", row.Error.c_str());
            if (clicked && group)
                row.Expanded = !row.Expanded;
            if (clicked && row.Entity)
                m_HierarchyPanel.SetSelected(m_ActiveScene->GetEntityByUUID(UUID(row.Entity)));
            std::string title = row.Time + "  " + row.Client;
            if (group)
            {
                title += "  " + std::to_string(end - i) + (row.Expanded ? " reads  -" : " reads  +");
                if (row.Expanded)
                    expandedUntil = end;
                else
                    i = end - 1;
            }
            bool dim   = row.Stamp && !count;
            auto color = [&](ImVec4 v) {
                return ImGui::GetColorU32(dim ? ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled) : v);
            };
            draw->PushClipRect(pos, {right, pos.y + 2 * line}, true);
            draw->AddText(pos, color(EditorTheme::Colors().Accent), title.c_str());
            ImVec2 at {pos.x, pos.y + line};
            draw->AddText(at, color(ImGui::GetStyleColorVec4(ImGuiCol_Text)), row.Label.c_str());
            if (!row.Error.empty())
            {
                at.x += ImGui::CalcTextSize(row.Label.c_str()).x;
                draw->AddText(at, color(EditorTheme::Colors().Warning), ("  " + row.Error).c_str());
            }
            draw->PopClipRect();
            if (undo)
            {
                ImGui::SameLine(0, 0);
                if (ImGui::SmallButton(ICON_FA_ROTATE_LEFT))
                    UndoScene(count, false);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Undo this and everything after it");
            }
            ImGui::Separator();
            ImGui::PopID();
        }
    }

    void EditorLayer::PumpTools()
    {
        using J      = nlohmann::json;
        namespace fs = std::filesystem;
        if (!m_Preferences.Get().EditorTools)
        {
            m_Tools.reset();
            m_LinkFailed = false;
            m_Question   = 0;
            return;
        }
        if (!m_ActiveScene || m_LinkFailed)
            return;
        if (!m_Tools)
        {
            try
            {
                m_Tools = std::make_unique<EditorLink>(m_ProjectConfig.RootDirectory);
            }
            catch (const std::exception& e)
            {
                m_LinkFailed     = true;
                m_SceneFileError = e.what();
                return;
            }
        }
        if (m_Tools->Stopped)
            m_Question = 0;
        m_Tools->Pump([&](EditorLink::Client&         user,
                          const std::string&          op,
                          const J&                    args,
                          EditorLink::Clock::duration elapsed) -> J {
            Activity row;
            row.Client = m_Worker = user.Name;
            row.Label             = op.substr(0, 100);
            auto now              = std::time(nullptr);
            char time[16] {};
            std::strftime(time, sizeof(time), "%H:%M:%S", std::localtime(&now));
            row.Time = time;
            auto log = [&] {
                if (row.Label.size() > 512)
                    row.Label.resize(512);
                if (row.Error.size() > 512)
                    row.Error.resize(512);
                m_Activity.push_front(std::move(row));
                if (m_Activity.size() > 200)
                    m_Activity.pop_back();
            };
            try
            {
                auto& scene = *m_ActiveScene;
                bool  read  = op == "capture" || op == "project_info" || op == "selection" || op == "play_state" ||
                              op == "panels" || op == "camera" || op == "list" || op == "viewport";
                for (const auto& def : LiveCatalog())
                    if (def["name"] == op)
                        read = def["access"] == "read";
                if (op == "open")
                    read = false;
                if (m_Play.IsActive() && op == "batch")
                    for (auto& step : args.at("steps"))
                        if (step.value("path", "").rfind("Project.", 0) == 0)
                            throw std::runtime_error("Stop Play before changing project settings");
                if (m_Play.IsActive() && op == "write" && args.value("path", "").rfind("Project.", 0) == 0)
                    throw std::runtime_error("Stop Play before changing project settings");
                if (op == "scene_validate" || op == "render_frame" || op == "scene_inspect" || op == "assets_list")
                    read = true;
                row.Read   = read;
                m_WorkTime = ImGui::GetTime();
                EditorLink::Authorize(user.Access, !read, false, false, 0, elapsed);
                if (!read && (m_SceneOpen.IsOpening() || m_OpeningScene || m_TimelinePanel.IsPreviewing()))
                    throw std::runtime_error("Scene busy");
                auto selected = m_HierarchyPanel.GetSelected();
                auto entity   = [&](const J& input) {
                    auto key = input.at("entity").get<std::string>();
                    if (!key.empty() && key.find_first_not_of("0123456789") == std::string::npos)
                        if (auto item = scene.GetEntityByUUID(UUID(std::stoull(key))))
                            return item;
                    Entity match;
                    auto   visit = [&](auto&& self, Entity item, const std::string& parent) -> void {
                        auto& tag  = item.GetComponent<TagComponent>().Tag;
                        auto  path = parent + "/" + tag;
                        if (key == tag || key == path)
                        {
                            if (match)
                                throw std::runtime_error("Ambiguous entity " + key);
                            match = item;
                        }
                        for (auto child : scene.GetChildren(item))
                            self(self, child, path);
                    };
                    for (auto root : scene.GetRootEntities())
                        visit(visit, root, "");
                    if (!match)
                        throw std::runtime_error("Unknown entity " + key);
                    return match;
                };
                const auto& property = m_PropertiesPanel.Editing;
                auto        edit     = property;
                if (m_ViewportPanel.IsGizmoDragging() && selected)
                    edit = {uint64_t(selected.GetUUID()), "TransformComponent", ImGui::GetFrameCount()};
                auto conflicts = [&](const std::string& action, const J& input) {
                    if (action == "open")
                        return true;
                    if (!input.contains("entity") || action == "select" || action == "focus" ||
                        input.value("entity", "").rfind("$", 0) == 0)
                        return false;
                    auto target = entity(input);
                    auto active = scene.GetEntityByUUID(UUID(edit.Entity));
                    if (action == "delete")
                        for (auto item = active; item; item = scene.GetParent(item))
                            if (item == target)
                                return true;
                    auto key = input.value("component", input.value("path", ""));
                    if (action == "rename")
                        key = "TagComponent";
                    if (action == "active")
                        key = "ActiveComponent";
                    if (action == "move")
                        key = "TransformComponent";
                    return active == target && !key.empty() && key.substr(0, key.find('.')) == edit.Component;
                };
                if (!read && edit.Frame == ImGui::GetFrameCount() && edit.Entity)
                {
                    bool busy = conflicts(op, args);
                    if (op == "batch")
                        for (auto& step : args.at("steps"))
                            busy |= conflicts(step.at("op").get<std::string>(), step);
                    if (EditorLink::Authorize(user.Access, true, busy, false, 0, elapsed) == EditorLink::Decision::Wait)
                        return J(J::value_t::discarded);
                }
                std::string target;
                if (args.contains("entity"))
                {
                    row.Label += " " + args.value("entity", "");
                    auto item  = entity(args);
                    row.Entity = uint64_t(item.GetUUID());
                    target     = item.GetComponent<TagComponent>().Tag;
                    row.Label  = op + " " + target;
                }
                std::string critical;
                if (op == "open" && m_History.IsModified())
                {
                    if (!args.value("discard", false))
                        throw std::runtime_error("Unsaved changes. Set discard to open another scene.");
                    critical = "Discard unsaved changes";
                }
                if (op == "save" && !m_ScenePath.empty())
                {
                    std::error_code ec;
                    auto            disk = fs::last_write_time(m_ScenePath, ec);
                    if (ec || disk != m_SceneDiskTime)
                        critical = "Overwrite scene changed on disk";
                }
                std::set<uint64_t> deleting;
                auto               count = [&](auto&& self, Entity item) -> void {
                    if (!deleting.insert(uint64_t(item.GetUUID())).second)
                        return;
                    for (auto child : scene.GetChildren(item))
                        self(self, child);
                };
                if (op == "delete")
                    count(count, entity(args));
                if (op == "batch")
                    for (auto& step : args.at("steps"))
                        if (step.at("op") == "delete")
                            count(count, entity(step));
                if (deleting.size() > 20)
                    critical = "Delete " + std::to_string(deleting.size()) + " entities";
                if (!critical.empty() && user.Access < 2)
                {
                    if (m_Question && m_Question != user.Request)
                        return J(J::value_t::discarded);
                    m_SecondsLeft = 60 - int(std::chrono::duration_cast<std::chrono::seconds>(elapsed).count());
                    if (m_Question != user.Request)
                    {
                        m_Question = user.Request;
                        m_Answer   = 0;
                        m_QuestionText =
                            user.Name + " requests permission\n" + critical + " in " +
                            m_ScenePath.lexically_relative(m_ProjectConfig.RootDirectory).generic_u8string();
                        if (op == "open")
                            m_QuestionText += "\nOpen " + args.at("scene").get<std::string>();
                    }
                    auto answer = EditorLink::Authorize(user.Access, true, false, true, m_Answer, elapsed);
                    if (answer == EditorLink::Decision::Wait)
                        return J(J::value_t::discarded);
                    m_Question = 0;
                    if (answer == EditorLink::Decision::AllowSession)
                        for (auto* client : m_Tools->Clients())
                            if (client->Request == user.Request)
                                client->Access = 2;
                }
                if (m_Question == user.Request)
                    m_Question = 0;
                auto before = m_History.UndoStamp();
                J    result = J::object();
                if (op == "search" || op == "describe")
                {
                    auto query = args.value("query", "");
                    J    rows  = J::array();
                    for (auto& def : LiveCatalog())
                    {
                        if (op == "describe" && def.at("name") == args.at("name"))
                            result = def;
                        if (op == "search" &&
                            (def.at("name").get<std::string>().find(query) != std::string::npos ||
                             def.at("description").get<std::string>().find(query) != std::string::npos))
                            rows.push_back({{"name", def.at("name")},
                                            {"description", def.at("description")},
                                            {"access", def.at("access")}});
                    }
                    if (op == "search")
                        result["operations"] = std::move(rows);
                    else if (result.empty())
                        throw std::runtime_error("Unknown operation. Call search");
                }
                else if (op == "scene_validate" || op == "render_frame" || op == "scene_inspect")
                {
                    auto requested = args.at("scene").get<std::string>();
                    if (requested != "@open" &&
                        (m_ScenePath.empty() ||
                         fs::weakly_canonical(m_ProjectConfig.RootDirectory / fs::u8path(requested)) !=
                             fs::weakly_canonical(m_ScenePath)))
                        throw std::runtime_error("Open the requested scene first or specify @open");
                    if (op == "scene_inspect")
                        result = SceneQueries::Inspect(scene, args, m_ScenePath);
                    else
                        result["snapshot"] = YAML::Dump(SceneSerializer::SerializeNode(scene));
                }
                else if (op == "assets_list")
                    result["root"] = m_ProjectConfig.RootDirectory.generic_u8string();
                else if (op == "assets_import")
                {
                    if (!m_AssetImports)
                        throw std::runtime_error("Asset service unavailable");
                    AssetBuildOptions options;
                    options.Target = EditorAssetTarget;
                    std::variant<std::monostate, AssetError> started;
                    if (args.value("all", false))
                        started = m_AssetImports->StartOutdated(options);
                    else
                    {
                        const auto& paths = args.at("paths");
                        if (paths.size() != 1)
                            throw std::runtime_error("Import one path at a time or request all");
                        auto sources = m_AssetImports->GetSources();
                        if (auto* error = std::get_if<AssetError>(&sources))
                            throw std::runtime_error(error->Message);
                        auto& rows  = std::get<std::vector<SourceAssetMetadata>>(sources);
                        auto  found = std::find_if(rows.begin(), rows.end(), [&](auto& source) {
                            return source.Path.ToString() == paths.at(0);
                        });
                        if (found == rows.end())
                            throw std::runtime_error("Unknown source");
                        started = m_AssetImports->Start(found->sourceAssetID, options);
                    }
                    if (auto* error = std::get_if<AssetError>(&started))
                        throw std::runtime_error(error->Message);
                    result["state"] = "started";
                }
                else if (op == "capture")
                {
                    auto panel = args.value("panel", "");
                    if (panel == "Inspector")
                        panel = "Properties";
                    if (m_ToolCapture)
                        result["path"] = m_ToolCapture(panel).generic_u8string();
                    else if (m_CaptureRequest != user.Request)
                    {
                        auto* view      = ImGui::GetMainViewport();
                        m_CaptureRegion = ImRect(0, 0, 1, 1);
                        if (!panel.empty())
                        {
                            auto* window = m_Panels.VisiblePanel(panel);
                            if (!window || window->Viewport != view)
                                throw std::runtime_error("Panel must be visible in the main window");
                            auto pos        = window->Pos;
                            auto size       = window->Size;
                            m_CaptureRegion = ImRect((pos.x - view->Pos.x) / view->Size.x,
                                                     (pos.y - view->Pos.y) / view->Size.y,
                                                     (pos.x + size.x - view->Pos.x) / view->Size.x,
                                                     (pos.y + size.y - view->Pos.y) / view->Size.y);
                        }
                        m_CaptureFile = m_ProjectConfig.RootDirectory / "Cache" /
                                        ("capture-" + std::to_string(uint64_t(UUID {})) + ".ppm");
                        RenderHardware::RequestFrameCapture(Application::Get().GetWindow(), m_CaptureFile.string());
                        m_CaptureRequest = user.Request;
                        return J(J::value_t::discarded);
                    }
                    else if (fs::exists(m_CaptureFile))
                        result["path"] = FinishToolCapture().generic_u8string();
                    else if (elapsed < std::chrono::seconds(5))
                        return J(J::value_t::discarded);
                    else
                        throw std::runtime_error("Window capture timed out");
                }
                else if (op == "project_info")
                    result = {{"mode", "editor"},
                              {"project", m_ProjectFile.generic_u8string()},
                              {"scene", m_ScenePath.generic_u8string()}};
                else if (op == "play_state")
                    result = {{"active", m_Play.IsActive()},
                              {"paused", m_Play.GetState() == ScenePlaySession::State::Paused}};
                else if (op == "selection" || op == "select" || op == "focus")
                {
                    if (op != "selection")
                    {
                        selected = op == "select" && !args.contains("entity") ? Entity {} : entity(args);
                        if (m_HierarchyPanel.GetSelected() != selected || m_HierarchyPanel.SelectionSize() > 1)
                            m_HierarchyPanel.SetSelected(selected);
                        if (op == "focus")
                            m_ViewportPanel.FocusSelection();
                    }
                    result["entity"] = selected ? J(std::to_string(uint64_t(selected.GetUUID()))) : J(nullptr);
                }
                else if (op == "viewport" || op == "set_viewport")
                {
                    const std::vector<std::string> gizmos  = {"select", "move", "rotate", "scale", "transform"};
                    const std::vector<std::string> shading = {"lit",
                                                              "base_color",
                                                              "normals",
                                                              "wireframe",
                                                              "shadow_cascades",
                                                              "ray_instances",
                                                              "probe_weights",
                                                              "indirect_diffuse",
                                                              "shadow_mask",
                                                              "path_traced"};
                    auto                           options = m_ViewportPanel.GetViewOptions();
                    if (op == "set_viewport")
                    {
                        auto index = [&](const char* key, const auto& names) {
                            auto it = std::find(names.begin(), names.end(), args.at(key).get<std::string>());
                            if (it == names.end())
                                throw std::runtime_error(std::string("Unknown ") + key);
                            return std::distance(names.begin(), it);
                        };
                        if (args.contains("gizmo"))
                            options.Tool = uint8_t(index("gizmo", gizmos));
                        if (args.contains("shading"))
                            options.ViewMode = SceneViewMode(index("shading", shading));
                        m_ViewportPanel.ApplyViewOptions(options);
                    }
                    result = {{"gizmo", gizmos.at(options.Tool)}, {"shading", shading.at(size_t(options.ViewMode))}};
                }
                else if (op == "camera" || op == "set_camera")
                {
                    auto& camera = m_ViewportPanel.GetCamera();
                    auto  state  = camera.GetState();
                    if (op == "set_camera")
                    {
                        state.Yaw          = args.value("yaw", state.Yaw);
                        state.Pitch        = args.value("pitch", state.Pitch);
                        state.Distance     = args.value("distance", state.Distance);
                        state.Orthographic = args.value("orthographic", state.Orthographic);
                        if (args.contains("focus"))
                            for (int i = 0; i < 3; ++i)
                                state.Focus[i] = args.at("focus").at(i).get<float>();
                        if (!camera.SetState(state))
                            throw std::runtime_error("Invalid camera");
                    }
                    result = {{"yaw", state.Yaw},
                              {"pitch", state.Pitch},
                              {"distance", state.Distance},
                              {"orthographic", state.Orthographic},
                              {"focus", {state.Focus.x, state.Focus.y, state.Focus.z}}};
                }
                else if (op == "panels" || op == "show_panel" || op == "focus_panel")
                {
                    auto panels = m_Panels.WindowMenuPanels();
                    if (op != "panels")
                    {
                        auto id = args.at("panel").get<std::string>();
                        if (std::find(panels.begin(), panels.end(), id) == panels.end())
                            throw std::runtime_error("Unknown panel");
                        m_Panels.Open(id, op == "focus_panel");
                    }
                    for (auto& id : panels)
                        result[id] = m_Panels.IsOpen(id);
                }
                else if (op == "list")
                {
                    result = {
                        {"selected", m_ScenePath.generic_u8string()},
                        {"active", m_MajorTabs.ActiveTab()},
                        {"documents",
                         J::array({J {{"scene", m_ScenePath.generic_u8string()}, {"dirty", m_History.IsModified()}}})}};
                    for (size_t i = 1; i < m_MajorTabs.TabCount(); ++i)
                        if (auto* doc = m_MajorTabs.DocumentOf(i))
                            result["documents"].push_back(
                                {{"asset", doc->GetFile().generic_u8string()}, {"dirty", doc->IsDirty()}});
                }
                else if (op == "open_asset")
                {
                    auto root = fs::weakly_canonical(m_ProjectConfig.RootDirectory);
                    auto file = fs::weakly_canonical(root / fs::u8path(args.at("asset").get<std::string>()));
                    auto rel  = file.lexically_relative(root);
                    if (rel.empty() || *rel.begin() == ".." || !fs::is_regular_file(file) ||
                        file.extension() == ".cs" || file.extension() == ".kans")
                        throw std::runtime_error("Expected a project asset");
                    m_ContentBrowserPanel.OpenSource(file);
                    result["asset"] = rel.generic_u8string();
                }
                else if (op == "open" || op == "save")
                {
                    if (m_Play.IsActive())
                        throw std::runtime_error("Stop Play first");
                    auto path = m_ScenePath;
                    if (op == "open")
                    {
                        auto root  = fs::weakly_canonical(m_ProjectConfig.RootDirectory);
                        auto local = fs::u8path(args.at("scene").get<std::string>());
                        path       = fs::weakly_canonical(root / local);
                        auto rel   = path.lexically_relative(root);
                        if (local.has_root_path() || rel.empty() || *rel.begin() == ".." ||
                            path.extension() != ".kans" || !fs::is_regular_file(path))
                            throw std::runtime_error("Expected project scene");
                    }
                    else if (path.empty() || args.contains("scene"))
                        throw std::runtime_error("Save the current named scene only");
                    auto status = op == "open" ? OpenScene(path) : SaveScene(path);
                    if (auto* error = std::get_if<AssetError>(&status))
                        throw std::runtime_error(error->Message);
                    result["scene"] = path.generic_u8string();
                }
                else
                {
                    if ((op == "undo" || op == "redo") && m_Play.IsActive())
                        throw std::runtime_error("Undo unavailable during Play");
                    if ((op == "undo" &&
                         UndoRouting::NextUndo(m_History, ViewportVfxDocument()) == UndoRouting::Target::Asset) ||
                        (op == "redo" &&
                         UndoRouting::NextRedo(m_History, ViewportVfxDocument()) == UndoRouting::Target::Asset))
                        throw std::runtime_error("Next step belongs to an asset");
                    SceneHistory transient;
                    result = SceneOperations::Apply(scene,
                                                    m_Play.IsActive() ? transient : m_History,
                                                    op,
                                                    args,
                                                    user.Access ? OperationAccess::Edit : OperationAccess::Read);
                    if (before != m_History.UndoStamp() && op != "undo" && m_History.CanUndo())
                    {
                        row.Stamp = *m_History.UndoStamp();
                        row.Label = m_History.UndoLabels().front();
                    }
                    auto mark = [&](const J& value) {
                        try
                        {
                            row.Entity = std::stoull(value.get<std::string>());
                            if (!read)
                                m_HierarchyPanel.ToolHighlights[row.Entity] = ImGui::GetTime() + 1;
                        }
                        catch (const std::exception&)
                        {}
                    };
                    if (args.contains("entity"))
                        mark(args.at("entity"));
                    if (result.contains("id"))
                        mark(result.at("id"));
                    if (op == "batch")
                        for (auto& step : args.at("steps"))
                            if (step.contains("entity"))
                                mark(step.at("entity"));
                }
                if (op == "undo" || op == "redo")
                    row.Label = (op == "undo" ? "Undo " : "Redo ") + result.value("label", "");
                else if (op == "rename")
                    row.Label = "Rename " + target + " -> " + args.value("name", "");
                else if (op == "create")
                    row.Label = "Create " + args.value("name", "") + " " + args.value("kind", "");
                else if (op == "panels" || op == "camera" || op == "viewport")
                    row.Label = "Read " + op;
                else if (op == "play_state")
                    row.Label = "Read play state";
                else if (op == "set_camera")
                    row.Label = "Set editor camera";
                else if (op == "set_viewport")
                    row.Label = "Set viewport " + args.value("gizmo", "") + " " + args.value("shading", "");
                else if (op == "selection")
                {
                    if (selected)
                        row.Entity = uint64_t(selected.GetUUID());
                    row.Label =
                        selected ? "Read selection / " + selected.GetComponent<TagComponent>().Tag : "Read selection";
                }
                else if (op == "select")
                    row.Label = target.empty() ? "Clear selection" : "Select " + target;
                else if (op == "capture")
                    row.Label = "Capture " + args.value("panel", "window");
                else if (op == "open" || op == "save")
                    row.Label = op + " " + fs::u8path(result.value("scene", "")).filename().u8string();
                else if (op == "read" || op == "write")
                {
                    auto path = args.value("path", args.value("component", ""));
                    if (op == "write" && path.find('.') != std::string::npos && !target.empty())
                        path = path.substr(path.rfind('.') + 1);
                    row.Label = (op == "read" ? "Read " : "Set ") + target + (target.empty() ? "" : " / ") + path;
                    if (op == "write" && result.contains("old"))
                        row.Label +=
                            " " + result["old"].dump().substr(0, 48) + " -> " + result["new"].dump().substr(0, 48);
                }
                else if (op == "find")
                    row.Label = "Find '" + args.value("name", "") + "' (" + std::to_string(result["entities"].size()) +
                                " results)";
                else if (op == "focus_panel" || op == "show_panel")
                    row.Label = "Show " + args.value("panel", "");
                else if (op == "open_asset")
                    row.Label = "Open " + args.value("asset", "");
                if (op == "focus")
                    row.Label = "Focus " + target;
                if (op == "search")
                    row.Label = "Search operations for '" + args.value("query", "") + "'";
                if (op == "describe")
                    row.Label = "Describe " + args.value("name", "");
                if (op == "fields")
                    row.Label = "Read fields / " + args.value("script", args.value("component", "Scene"));
                if (op == "list")
                    row.Label = "List open documents";
                if (op == "project_info")
                    row.Label = "Read project " + m_ProjectFile.stem().u8string();
                if (op == "batch")
                    row.Label = "Apply " + std::to_string(args.at("steps").size()) + " edits";
                if (op == "add" || op == "remove" || op == "reset")
                    row.Label = op + " " + target + " / " + args.value("component", "");
                if (row.Label.rfind("AI ", 0) == 0)
                    row.Label.erase(0, 3);
                log();
                return result;
            }
            catch (const std::exception& e)
            {
                if (m_Question == user.Request)
                    m_Question = 0;
                row.Error = e.what();
                log();
                throw;
            }
        });
        if (m_Question)
        {
            auto clients = m_Tools->Clients();
            if (std::none_of(
                    clients.begin(), clients.end(), [&](auto* client) { return client->Request == m_Question; }))
                m_Question = 0;
        }
    }
} // namespace Kans
