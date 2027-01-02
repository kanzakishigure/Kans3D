#include <ctime>
#include "Kans3D/Renderer/View/Sorting.h"
#include <regex>
#include <set>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Animation/AnimationProduct.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Physics/PhysicsMaterial.h"
#include "Kans3D/Project/SourceTransaction.h"
#include "Kans3D/RHI/Backend.h"
#include "Kans3D/RHI/Vulkan/VulkanDevice.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"
#include "Kans3D/Scene/Components/SortingOrder.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "EditorLayer.h"
#include "KansEditorCore/Animation/ActionMarkerEditing.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Gizmo/Planar.h"
#include "KansEditorCore/Scene/SceneOperations.h"
#include "KansEditorCore/Scene/SceneQueries.h"
#include "KansEditorCore/Assets/SourceEditing.h"
#include "Panels/Sprite/SpriteAnimationDocument.h"
#include "Panels/UIDesigner/StringTableDocument.h"
#include "Panels/UIDesigner/UIStyleDocument.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/PropertyGrid.h"

namespace Kans
{
    std::string EditorLayer::CapturePanel(std::string name) const
    {
        if (name == "Inspector")
            name = PanelID::Properties;
        if (name == "Scene Settings" || (name == PanelID::Properties && !m_HierarchyPanel.GetSelected()))
            return PanelID::SceneSettings;
        return name;
    }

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
                    if (op != "new" && op != "close" && op != "save_as" && op != "asset" && op != "assets" &&
                        op != "text")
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
                Json flag = {{"type", "boolean"}}, entities = {{"type", "array"}, {"items", str}};
                add("set_viewport",
                    "Change viewport options, including the 2D view and rectangle tool",
                    false,
                    {{"gizmo", str},
                     {"shading", str},
                     {"twoD", flag},
                     {"unlitSprites", flag},
                     {"snap", flag},
                     {"pixels", flag},
                     {"neighbours", flag},
                     {"grid", flag},
                     {"pixelCells", flag},
                     {"cell", num},
                     {"enclose", flag},
                     {"isolate", flag}});
                add("pick_2d",
                    "List visible objects front first at an image pixel from the top left",
                    true,
                    {{"x", num}, {"y", num}},
                    {"x", "y"});
                add("align_2d",
                    "Align edges or centers. Use horizontal or vertical and start, center or end",
                    false,
                    {{"entities", entities}, {"axis", str}, {"edge", str}},
                    {"axis"});
                add("distribute_2d",
                    "Space centers evenly along horizontal or vertical",
                    false,
                    {{"entities", entities}, {"axis", str}},
                    {"axis"});
                add("rectangle_2d",
                    "Resize from a handle or offset the pivot by x,y units. Place sets the pivot to x,y.",
                    false,
                    {{"entities", entities},
                     {"action", str},
                     {"handle", str},
                     {"x", num},
                     {"y", num},
                     {"snap", flag},
                     {"keepRatio", flag},
                     {"fromCenter", flag}},
                    {"action", "x", "y"});
                add("order_2d",
                    "Move forward, backward, front or back within each layer",
                    false,
                    {{"entities", entities}, {"direction", str}},
                    {"direction"});
                add("panels", "Read panel visibility", true, empty);
                add("show_panel", "Open a panel", false, {{"panel", str}}, {"panel"});
                add("focus_panel", "Activate a panel", false, {{"panel", str}}, {"panel"});
                add("open_asset", "Open a project asset", false, {{"asset", str}}, {"asset"});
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
            int  count = row.Stamp && !m_EditingPrefab ? m_History.StepsThrough(row.Stamp) : 0;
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
            if (clicked && row.Entity && ShowLevel())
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

    nlohmann::json EditorLayer::PlayTool(const std::string&          op,
                                         const nlohmann::json&       args,
                                         uint64_t                    request,
                                         EditorLink::Clock::duration elapsed,
                                         std::string&                label)
    {
        using J     = nlohmann::json;
        auto& scene = *m_ActiveScene;
        if (op == "play_start")
        {
#ifdef _WIN32
            if (m_Export.Busy())
                throw std::runtime_error("Finish or cancel the game export first");
#endif
            if (m_ToolStartRequest != request)
            {
                if (m_Play.IsActive())
                    throw std::runtime_error("Play already active");
                if (!scene.GetCameraEntity())
                    throw std::runtime_error("No camera. Create a camera before Play");
                if (m_Scripts.Building())
                    return J(J::value_t::discarded);
                if (!m_WaitingPlay) // Else asking again would give it up.
                    StartPlay();
                m_ToolStartRequest = request;
            }
            if (m_WaitingPlay && elapsed > std::chrono::seconds(20))
                throw std::runtime_error("Play waits for the import of " + std::to_string(m_WaitingPlay->Pending) +
                                         (m_WaitingPlay->Pending == 1 ? " file" : " files") +
                                         " of the scene and starts then. Follow it with play_state, or give it up with "
                                         "play_stop");
            if (m_Scripts.WaitingForPlay() || m_WaitingPlay || (m_Play.IsActive() && !m_Play.GetFrameCount()))
                return J(J::value_t::discarded);
            if (!m_Play.IsActive())
                throw std::runtime_error("Play stopped. " + m_Scripts.FirstError + m_Play.GetLastUpdateError());
            label = "Started Play";
        }
        else if (op == "play_stop" && m_WaitingPlay)
        {
            CancelWaitingPlay();
            label = "Gave up the Play that waited for imports";
        }
        else if (op != "play_state")
        {
            if (!m_Play.IsActive())
                throw std::runtime_error("Play stopped. Call play_start first");
            if (op == "play_stop")
            {
                StopPlay();
                label = "Stopped Play and restored scene";
            }
            else if (op == "play_step")
            {
                SceneOperations::Advance(m_Play, scene, args.value("frames", 1));
                label = "Advanced Play to frame " + std::to_string(m_Play.GetFrameCount());
            }
            else
            {
                if ((op == "play_pause") != (m_Play.GetState() == ScenePlaySession::State::Paused))
                    TogglePause();
                label = op == "play_pause" ? "Paused Play" : "Resumed Play";
            }
        }
        J result = SceneOperations::PlayState(m_Play, m_ScenePath.generic_u8string());
        if (m_WaitingPlay)
            result["waitingForImports"] = m_WaitingPlay->Pending;
        return result;
    }

    AssetDocument* EditorLayer::SourcePanel(const std::filesystem::path& file, bool editing, const std::string& refresh)
    {
        if (file.extension() == ".spriteanim")
            if (auto* doc = dynamic_cast<SpriteAnimationDocument*>(m_SpriteEditor.Find(file)))
                return doc->ToolDocument(!refresh.empty() && refresh != "open");
        if (file.extension() == ".prefab")
            if (auto* doc = m_Prefabs.Find(file); doc && doc->IsDirty())
                throw std::invalid_argument("Save the changes to " + file.filename().u8string() + " first");
        const auto ext   = file.extension();
        auto*      draft = m_AssetTools.WorkingCopy(file, editing);
        // An editor gesture or a newer mouse edit owns the working copy until saved or reverted.
        auto sync = [&](bool dirty, auto encode, auto apply) {
            if (!refresh.empty())
            {
                if (refresh == "open" && (dirty || encode() != draft->Saved))
                    throw std::invalid_argument("The editor and tool have different copies of " + file.u8string());
                apply(*draft);
                return;
            }
            if (!dirty && (!draft || draft->Current.empty()))
                return;
            const auto current = encode();
            if (draft && current != draft->Current)
            {
                // Mirror an undo or redo performed in the panel. A different mouse edit stays with the user.
                if (!draft->Undo.empty() && std::get<std::string>(draft->Undo.back()) == current)
                    draft->Step(false);
                else if (!draft->Redo.empty() && std::get<std::string>(draft->Redo.back()) == current)
                    draft->Step(true);
            }
            if (dirty && (!draft || !draft->Dirty() || draft->Current != current))
                throw std::invalid_argument("Save or revert unsaved editor changes to " + file.u8string() + " first");
            if (!dirty && draft && (draft->Dirty() || current != draft->Current))
                draft->Reset({}, {});
        };
        auto typed = [&](auto& panel, auto encode, auto decode) {
            if (panel.GetFile() != file)
                return;
            auto& document = panel.GetDocument();
            if (panel.m_Pending || document.IsGestureOpen())
                throw std::invalid_argument("Finish editing " + file.u8string() + " first");
            panel.m_Sources = &m_AssetTools;
            sync(
                panel.IsDirty(),
                [&] { return encode(document.Get()); },
                [&](const AssetDocument& source) {
                    if (refresh == "revert")
                    {
                        document.Reset(decode(source.Current));
                        return;
                    }
                    if (refresh == "undo")
                        panel.Undo();
                    else if (refresh == "redo")
                        panel.Redo();
                    if (encode(document.Get()) != source.Current)
                    {
                        auto data = decode(source.Current);
                        if constexpr (std::is_same_v<decltype(document.Commit(data)), std::optional<std::string>>)
                        {
                            if (auto error = document.Commit(std::move(data)))
                                throw std::invalid_argument(*error);
                        }
                        else
                            document.Commit(std::move(data));
                    }
                    if (!source.Dirty())
                        document.MarkSaved();
                });
        };
        auto audio = [&](auto& panel, auto write, auto parse) {
            typed(
                panel,
                [&](const auto& data) { return SourceEditing::Checked(write(data)); },
                [&](const std::string& text) { return SourceEditing::Checked(parse(text)); });
        };
        auto ui = [&](auto* panel) {
            if (!panel)
                return;
            panel->OnToolClose = [this, file] {
                if (auto* copy = m_AssetTools.WorkingCopy(file, false))
                    copy->Reset({}, {});
            };
            auto current = panel->ToolSnapshot();
            if (refresh == "open" && current == draft->Current)
                return;
            sync(
                panel->IsDirty(),
                [&] { return current; },
                [&](const AssetDocument& source) {
                    if (current != source.Current)
                    {
                        if (refresh == "undo")
                            panel->Undo();
                        else if (refresh == "redo")
                            panel->Redo();
                    }
                    panel->ApplyToolSnapshot(source.Current, !source.Dirty());
                    if (!source.Dirty())
                        panel->m_SourceFile.Disk = source.Disk;
                });
        };
        if (ext == ".kui")
            ui(m_UIDesigner.Find(file));
        else if (ext == ".kuistyle")
            ui(static_cast<UIStyleDocument*>(m_UIDesigner.Styles().Find(file)));
        else if (ext == ".kstrings")
            ui(static_cast<StringTableDocument*>(m_UIDesigner.Tables().Find(file)));
        else if (ext == ".audioevent")
        {
            auto* event = editing ? m_AudioEvents.OpenInBackground(file) : m_AudioEvents.Find(file);
            if (event && event->IsReordering())
                throw std::invalid_argument("Finish reordering audio event entries first");
            if (event && event->IsLoaded())
                audio(*event, SerializeAudioEvent, ParseAudioEvent);
        }
        else if (ext == ".audiobus")
            audio(m_AudioMixerPanel, SerializeAudioBusLayout, ParseAudioBusLayout);
        else if (ext == ".audioattenuation")
            audio(m_AudioAttenuationPanel, SerializeAudioAttenuation, ParseAudioAttenuation);
        else if (ext == ".musicset")
            audio(m_MusicSetPanel, SerializeMusicSet, ParseMusicSet);
        else if (ext == ".action")
            typed(m_ActionMarkersPanel, ActionMarkerEditing::ToText, [](const std::string& text) {
                return DecodeActionNode(YAML::Load(text));
            });
        else if (ext == ".ragdoll")
        {
            auto* panel = editing ? m_Ragdolls.OpenInBackground(file) : m_Ragdolls.Find(file);
            if (panel && panel->IsLoaded())
            {
                auto& session = panel->Session();
                if (panel->m_EditHolder || session.HasPendingChange())
                    throw std::invalid_argument("Finish editing the ragdoll first");
                panel->m_Sources = &m_AssetTools;
                sync(
                    panel->IsDirty(),
                    [&] { return YAML::Dump(EncodeRagdollNode(session.GetData())) + "\n"; },
                    [&](const AssetDocument& source) {
                        if (refresh == "revert")
                        {
                            session.Begin(file, DecodeRagdollNode(YAML::Load(source.Current)));
                            return;
                        }
                        if (refresh == "undo")
                            panel->Undo();
                        else if (refresh == "redo")
                            panel->Redo();
                        if (YAML::Dump(EncodeRagdollNode(session.GetData())) + "\n" != source.Current)
                        {
                            session.Change(DecodeRagdollNode(YAML::Load(source.Current)));
                            session.Commit();
                        }
                        if (!source.Dirty())
                            session.MarkSaved();
                    });
            }
        }
        else if (ext == ".physmat" && m_PhysicsMaterialPanel.GetFile() == file)
            sync(
                m_PhysicsMaterialPanel.IsDirty(),
                [&] { return YAML::Dump(EncodePhysicsMaterialNode(m_PhysicsMaterialPanel.GetValues())) + "\n"; },
                [&](const AssetDocument& source) {
                    m_PhysicsMaterialPanel.m_Sources = &m_AssetTools;
                    m_PhysicsMaterialPanel.ApplySnapshot(DecodePhysicsMaterialNode(YAML::Load(source.Current)),
                                                         source.Dirty());
                });
        else if (ext == ".rendertexture" && m_RenderTexturePanel.GetFile() == file)
            sync(
                m_RenderTexturePanel.IsDirty(),
                [&] { return SourceEditing::Checked(SerializeRenderTexture(m_RenderTexturePanel.GetValues())); },
                [&](const AssetDocument& source) {
                    m_RenderTexturePanel.m_Sources = &m_AssetTools;
                    m_RenderTexturePanel.ApplySnapshot(SourceEditing::Checked(ParseRenderTexture(source.Current)),
                                                       source.Dirty());
                });
        else if (ext == ".retarget" && m_Retarget.Path == file)
            sync(
                IsRetargetDirty(),
                [&] { return SerializeRetargetProfile(m_Retarget.Profile); },
                [&](const AssetDocument& source) {
                    m_Retarget.Profile = SourceEditing::Checked(ParseRetargetProfile(source.Current));
                    m_Retarget.Baked.reset();
                    if (!source.Dirty())
                        m_SavedRetarget = m_Retarget.Profile;
                });
        else if (ext == ".volume" && m_VolumePath == file)
            sync(
                IsVolumeDirty(),
                [&] { return SerializeVolumeProfile(m_VolumeProfile); },
                [&](const AssetDocument& source) {
                    m_VolumeProfile = SourceEditing::Checked(ParseVolumeProfile(source.Current));
                    if (!source.Dirty())
                    {
                        m_VolumeRecovered = false;
                        m_SavedVolume = m_VolumeProfile;
                    }
                });
        else if (ext == ".cloth")
        {
            auto& paint   = m_ViewportPanel.GetClothPaint();
            auto& session = paint.Session();
            if (paint.IsActive() && session.GetFile() == file)
            {
                paint.m_Sources = &m_AssetTools;
                if (session.InStroke())
                    throw std::invalid_argument("Finish the cloth stroke first");
                sync(
                    paint.IsDirty(),
                    [&] { return YAML::Dump(EncodeClothNode(session.GetData())) + "\n"; },
                    [&](const AssetDocument& source) {
                        if (refresh == "undo")
                            session.Undo();
                        else if (refresh == "redo")
                            session.Redo();
                        else
                            session.ApplySnapshot(DecodeClothNode(YAML::Load(source.Current)), !source.Dirty());
                    });
            }
            if (!refresh.empty() && m_ClothInfo == file)
                m_ClothInfoData = DecodeClothNode(YAML::Load(draft->Current));
        }
        return draft;
    }

    void EditorLayer::ShowSourceDraft(const std::filesystem::path& file)
    {
        auto* draft = m_AssetTools.WorkingCopy(file, false);
        if (!draft || !draft->Dirty())
            return;
        try
        {
            SourcePanel(file, false, "open");
        }
        catch (const std::exception& error)
        {
            m_SceneFileError = error.what();
        }
    }

    void EditorLayer::DrawSourceHistory(const std::filesystem::path& file)
    {
        auto* draft = m_AssetTools.WorkingCopy(file, false);
        if (!draft || (draft->Undo.empty() && draft->Redo.empty()))
            return;
        ImGui::PushID(draft);
        for (bool redo : {false, true})
        {
            if (redo)
                ImGui::SameLine();
            ImGui::BeginDisabled(redo ? draft->Redo.empty() : draft->Undo.empty());
            if (ImGui::Button(redo ? "Redo" : "Undo"))
            {
                try
                {
                    SourcePanel(file, false);
                    draft->Step(redo);
                    SourcePanel(file, false, redo ? "redo" : "undo");
                }
                catch (const std::exception& error)
                {
                    m_SceneFileError = error.what();
                }
            }
            ImGui::EndDisabled();
        }
        ImGui::PopID();
    }

    void EditorLayer::PumpTools()
    {
        using J      = nlohmann::json;
        namespace fs = std::filesystem;
        TickTests();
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
                m_Tools = std::make_unique<EditorLink>(m_ProjectConfig.RootDirectory, m_ProjectFile);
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
                          const std::string&          operation,
                          const J&                    args,
                          EditorLink::Clock::duration elapsed) -> J {
            const std::string op = operation == "project_open" ? "project_info" : operation;
            auto handlerStart = EditorLink::Clock::now();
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
                if (m_WaitForScene && op != "project_info")
                    throw std::runtime_error("Editor is still starting");
#ifdef _WIN32
                std::optional<ExportRequest> exporting;
                if (op == "export" || op == "export_run")
                {
                    if (user.Pending->contains("started"))
                    {
                        if (!user.Pending->contains("reply"))
                            return J(J::value_t::discarded);
                        log();
                        return std::move(user.Pending->at("reply"));
                    }
                    exporting = SceneOperations::ExportOptions(
                        m_ProjectFile, op, args, user.FullAccess ? OperationAccess::All : OperationAccess::Edit);
                    if (args.contains("status"))
                        return ExportService::Status(*exporting);
                    if (m_Export.Busy())
                        throw std::runtime_error("An export is already running");
                }
#endif
                const bool code  = op.rfind("project.", 0) == 0 || op == "cs_run";
                if (code && !user.FullAccess)
                    throw std::runtime_error("Running code requires --access all");
                if (op == "cs_run" && args.contains("timeoutMs") && args.at("timeoutMs") > 60000)
                    throw std::invalid_argument("timeoutMs is limited to 60000 (60 seconds) in the editor");
                if ((code || (op == "describe" && args.value("name", "").rfind("project.", 0) == 0)) &&
                    m_Play.IsActive())
                    throw std::runtime_error("Stop Play before running editor code");
                if (op == "cs_run" && (!args.contains("code") || !args.at("code").is_string() ||
                                       args.at("code").get_ref<const std::string&>().find('\0') != std::string::npos))
                    throw std::invalid_argument("Pass C# text without null characters in code");
                if (code)
                {
                    auto identity = ScriptEngine::AgentCommand(R"({"identity":true})");
                    if (user.Pending->empty())
                        (*user.Pending)["assembly"] = identity;
                    else if (user.Pending->at("assembly") != identity)
                        throw std::runtime_error("Scripts changed while waiting. Review the tool and ask again");
                }
                bool  read  = op == "capture" || op == "project_info" || op == "selection" || op == "play_state" ||
                              op == "panels" || op == "camera" || op == "list" || op == "viewport";
                for (const auto& def : LiveCatalog())
                    if (def["name"] == op)
                        read = def["access"] == "read";
                if (op == "open")
                    read = false;
#ifdef _WIN32
                if (m_Export.Busy() && (op == "test_run" || op == "script_build"))
                    throw std::runtime_error("Finish or cancel the game export first");
#endif
                if (m_TestStep && !read && !(op == "test_run" && user.Pending == m_TestClient.lock()))
                    throw std::runtime_error("Finish or cancel tests first");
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
                if (!read && !(op == "export_plan" && user.Pending->contains("asked")) &&
                    (!m_Recovery.empty() || m_Unsaved.Asking() || m_Unsaved.WaitingForSaveAs() ||
                     m_SceneFileDialog.IsOpen()))
                    throw std::runtime_error("Finish the open dialog first.");
                if (!read && (m_SceneOpen.IsOpening() || m_OpeningScene || m_TimelinePanel.IsPreviewing()))
                    throw std::runtime_error("Scene busy");
                // Poll publishes the registry on the editor thread. Retry before resolving
                // any names or starting an undo step, including for a whole placement batch.
                const bool placesModel =
                    op == "place" || (op == "batch" && args.contains("steps") &&
                                      std::any_of(args.at("steps").begin(), args.at("steps").end(), [](const J& step) {
                                          return step.is_object() && step.value("op", "") == "place";
                                      }));
                const bool assetEdit = code || AssetDocuments::Handles(op, args) || SceneOperations::IsUIFile(op);
                if (m_AssetImports &&
                    (placesModel || assetEdit || op == "export_plan" || op == "assets_import" || op == "assets_list"))
                {
                    auto snapshot = m_AssetImports->GetSnapshot();
                    if (auto* error = std::get_if<AssetError>(&snapshot))
                        throw std::runtime_error(error->Message);
                    if (std::get<EditorAssetImportSnapshot>(snapshot).State == EditorAssetImportState::Building)
                        return J(J::value_t::discarded);
                }
                const bool showScene =
                    (op == "open" && !assetEdit) || op == "select" || op == "focus" || op == "camera" ||
                    op == "set_camera" || op == "viewport" || op == "set_viewport" || op == "align_2d" ||
                    op == "distribute_2d" || op == "rectangle_2d" || op == "order_2d" || op == "pick_2d" ||
                    (op == "capture" &&
                     (args.value("panel", "") == PanelID::Viewport || args.contains("size") || args.contains("out"))) ||
                    op == "play_start" || (m_Play.IsActive() && op != "play_state" && op.rfind("play_", 0) == 0);
                if (m_EditingPrefab && showScene)
                {
                    if (ImGui::IsAnyItemActive() || m_ViewportPanel.IsGizmoDragging())
                        throw std::runtime_error("Finish the current prefab edit first");
                    if (!ShowLevel())
                        throw std::runtime_error(m_SceneFileError);
                    (*user.Pending)["sceneTabActivated"] = true;
                    if (op == "capture")
                        return J(J::value_t::discarded);
                }
                auto& scene = *LevelScene();
                auto  selected =
                    m_EditingPrefab ?
                        (m_Level.Selection.empty() ? Entity {} : scene.GetEntityByUUID(m_Level.Selection.back())) :
                        m_HierarchyPanel.GetSelected();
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
                    // History refreshes the entire entity, including unfinished manual changes.
                    return active == target;
                };
                if (!m_EditingPrefab && !read && edit.Frame == ImGui::GetFrameCount() && edit.Entity)
                {
                    bool busy = code || conflicts(op, args);
                    if (op == "batch")
                        for (auto& step : args.at("steps"))
                            busy |= conflicts(step.at("op").get<std::string>(), step);
                    if (EditorLink::Authorize(user.Access, true, busy, false, 0, elapsed) == EditorLink::Decision::Wait)
                        return J(J::value_t::discarded);
                }
                std::string target;
                if (!code && args.contains("entity") && op != "wait")
                {
                    row.Label += " " + args.value("entity", "");
                    auto item  = entity(args);
                    row.Entity = uint64_t(item.GetUUID());
                    target     = item.GetComponent<TagComponent>().Tag;
                    row.Label  = op + " " + target;
                }
                std::string critical;
#ifdef _WIN32
                if (exporting)
                {
                    auto destination = (m_ProjectFile.parent_path() / exporting->Output).lexically_normal();
                    critical         = (exporting->Launch ? "Export and run the game in " : "Export the game to ") +
                               destination.u8string() + " (replaces an existing export and runs build scripts)";
                }
#endif
                if (op == "open" && !assetEdit)
                    CommitSceneEdits();
                if (op == "open" && !assetEdit && LevelHistory().IsModified())
                {
                    if (!args.value("discard", false))
                        throw std::runtime_error("Unsaved changes. Set discard to open another scene.");
                    critical = "Discard unsaved changes";
                }
                if (op == "save" && !assetEdit && !m_ScenePath.empty())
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
                if ((code && !user.AllowCode) || (!critical.empty() && user.Access < 2))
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
                        if (code)
                            m_QuestionText = user.Name + " requests " + op +
                                             "\nThis code can do anything you can, and undo covers only scene and "
                                             "asset changes made through editor operations.\n\n" +
                                             (op == "cs_run" ? args.at("code").get<std::string>() : args.dump(2));
                    }
                    auto answer = EditorLink::Authorize(code ? 1 : user.Access, true, false, true, m_Answer, elapsed);
                    if (answer == EditorLink::Decision::Wait)
                        return J(J::value_t::discarded);
                    m_Question = 0;
                    if (answer == EditorLink::Decision::AllowSession)
                        for (auto* client : m_Tools->Clients())
                            if (client->Request == user.Request)
                            {
                                if (code)
                                    client->AllowCode = true;
                                else
                                    client->Access = 2;
                            }
                }
                if (m_Question == user.Request)
                    m_Question = 0;
                auto before = LevelHistory().UndoStamp();
                J    result = J::object();
#ifdef _WIN32
                if (exporting)
                {
                    if (auto reason = ExportBlock(); !reason.empty())
                        throw std::runtime_error(reason);
                    if (!DirtyDocuments().empty())
                        throw std::runtime_error("Save all changes before exporting");
                    if (m_Export.File != m_ProjectFile)
                        m_Export.Bind(m_ProjectFile, m_AssetImports.get());
                    exporting->Resources   = KansFileSystem::GetResoucesFolder();
                    exporting->Fonts       = KansFileSystem::GetFontsFolder();
                    exporting->EditorState = [this, file = m_ProjectFile, client = std::weak_ptr<J>(user.Pending)] {
                        if (client.expired() || file != m_ProjectFile)
                            throw std::runtime_error("Export client disconnected or project changed");
                        return ExportEditorState {
                            m_Play.IsActive(), bool(m_TestStep), m_Scripts.Building(), !DirtyDocuments().empty()};
                    };
                    (*user.Pending)["started"] = true;
                    m_Export.Begin(std::move(*exporting), *m_AssetImports, m_Progress, user.Pending);
                    return J(J::value_t::discarded);
                }
#endif
                if (op == "export_plan")
                {
                    if (!m_AssetImports || m_Play.IsActive())
                        throw std::runtime_error("Stop Play and open a project first");
                    if (!args.empty())
                        throw std::invalid_argument("export_plan takes no arguments");
                    auto& pending = *user.Pending;
                    if (!pending.contains("asked"))
                    {
                        if (!m_Recovery.empty() || m_Question || m_Unsaved.Asking() || m_Unsaved.WaitingForSaveAs())
                            throw std::runtime_error("Finish the open dialog first");
                        pending["asked"] = true;
                        CommitSceneEdits();
                        auto documents = DirtyDocuments();
                        // Declining a save cancels the plan and leaves the working copy open.
                        for (auto& document : documents)
                            document.RequireSave = true;
                        ConfirmListed(
                            std::move(documents), "planning an export", [request = std::weak_ptr<J>(user.Pending)] {
                                if (auto reply = request.lock())
                                    (*reply)["ready"] = true;
                            });
                    }
                    if (m_Unsaved.Asking() || m_Unsaved.WaitingForSaveAs())
                        return J(J::value_t::discarded);
                    if (!pending.contains("ready") || !DirtyDocuments().empty())
                        throw std::runtime_error("Export plan cancelled");
                    if (!pending.contains("report"))
                    {
                        pending["report"] = nullptr;
                        m_AssetImports->StartExportPlan(m_ProjectFile,
                                                        std::shared_ptr<J>(user.Pending, &pending.at("report")));
                        return J(J::value_t::discarded);
                    }
                    result = std::move(pending.at("report"));
                    if (result.contains("error"))
                        throw std::runtime_error(result.at("error").at("message").get<std::string>());
                }
                else if (assetEdit)
                {
                    if (!m_AssetImports)
                        throw std::runtime_error("Asset service unavailable");
                    if (!code && !user.Pending->empty())
                    {
                        if (user.Pending->at("build").empty())
                            return J(J::value_t::discarded);
                        result = std::move(*user.Pending);
                    }
                    else
                    {
                        if (!code)
                            AssetDocuments::CheckArguments(op, args);
                        auto& documents   = m_AssetTools;
                        documents.Imports = m_AssetImports.get();
                        documents.Moved   = [this](const fs::path& from, const fs::path& to) { FileMoved(from, to); };
                        documents.StageScene = [this](std::vector<SourceChange>& files) {
                            if (m_ScenePath.empty() || m_AssetImports->IsReadOnly(m_ScenePath))
                                throw std::runtime_error("Choose a named, writable scene first");
                            if (fs::last_write_time(m_ScenePath) != m_SceneDiskTime)
                                throw std::runtime_error("Scene changed on disk. Reload it first");
                            auto read = ReadProductFile(m_ScenePath);
                            if (auto* error = std::get_if<AssetError>(&read))
                                throw std::runtime_error(error->Message);
                            auto encoded = SceneSerializer(LevelScene()).EncodeChecked();
                            if (auto* error = std::get_if<AssetError>(&encoded))
                                throw std::runtime_error(error->Message);
                            const auto& bytes = std::get<std::vector<std::byte>>(read);
                            files.push_back({m_ScenePath,
                                             std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()),
                                             std::get<std::string>(std::move(encoded))});
                        };
                        documents.SceneBatch = [this](const J&                     batch,
                                                      const std::function<J()>&    rows,
                                                      const std::function<void()>& publish) {
                            if (!m_EditingPrefab)
                                CommitSceneEdits();
                            auto reply = SceneOperations::Apply(*LevelScene(),
                                                                LevelHistory(),
                                                                "batch",
                                                                batch,
                                                                OperationAccess::Edit,
                                                                rows,
                                                                publish,
                                                                &m_AssetTools);
                            if (batch.at("save") == true)
                            {
                                m_SceneDiskTime = fs::last_write_time(m_ScenePath);
                                LevelHistory().MarkSaved();
                            }
                            return reply;
                        };
                        documents.Preview = [this](const MaterialData& data, const ShaderData* shader, const J& args) {
                            if (!m_Viewport)
                                throw std::runtime_error("Material preview unavailable");
                            return SceneQueries::MaterialPicture(
                                m_Viewport->GetRenderer(), m_Viewport->GetAssetCache(), data, shader, args);
                        };
                        documents.PreviewDevice = [this] {
                            if (!m_Viewport || !m_Assets)
                                throw std::runtime_error("Effect preview unavailable");
                            return m_Viewport->GetRenderer()->GetDevice();
                        };
                        documents.Resolve = [this](const AssetPath& path) {
                            return m_AssetImports->ResolveSourcePath(path);
                        };
                        documents.ReadOnly = [this](const AssetPath& path) {
                            return m_AssetImports->IsReadOnly(m_AssetImports->ResolveSourcePath(path));
                        };
                        documents.Rows   = [this] { return m_AssetImports->ReferenceAssets(); };
                        documents.Assets = [this] { return m_Assets.get(); };
                        documents.Panel  = [this](const fs::path& file, bool editing) {
                            auto effect = [&](auto& window) -> AssetDocument* {
                                auto* panel = editing ? window.OpenInBackground(file) : window.Find(file);
                                if (!panel || !panel->IsLoaded())
                                    return nullptr;
                                if (panel->EditInProgress())
                                    throw std::invalid_argument("Finish the current edit in " + file.u8string());
                                return &panel->Document().ToolDocument();
                            };
                            if (file.extension() == ".vfxsystem" || file.extension() == ".vfxemitter")
                                return effect(m_VfxSystems);
                            if (file.extension() == ".vfxmodule")
                                return effect(m_VfxModules);
                            if (file.extension() == ".timeline")
                                return m_TimelinePanel.ToolDocument(file, editing);
                            if (file.extension() == ".animcontroller")
                                return m_Controllers.ToolDocument(file, editing);
                            if (file.extension() == ".matparams")
                                return m_MaterialParameterCollectionPanel.ToolDocument(file, editing);
                            if (file.extension() == ".material")
                                return m_MaterialEditor.ToolDocument(file, editing);
                            return SourcePanel(file, editing);
                        };
                        documents.RefreshPanel = [this, op](const fs::path& file) {
                            if (file.extension() == ".vfxsystem" || file.extension() == ".vfxemitter")
                                m_VfxSystems.Find(file)->Document().ApplySnapshot();
                            else if (file.extension() == ".vfxmodule")
                                m_VfxModules.Find(file)->Document().ApplySnapshot();
                            else if (file.extension() == ".timeline")
                                m_TimelinePanel.RefreshPanel(file);
                            else if (file.extension() == ".animcontroller")
                                m_Controllers.RefreshPanel(file);
                            else if (file.extension() == ".matparams")
                                m_MaterialParameterCollectionPanel.RefreshPanel(file);
                            else if (file.extension() != ".material")
                                SourcePanel(file, true, op);
                            else if (auto* panel = m_MaterialEditor.Find(file))
                                panel->ApplySnapshot();
                        };
                        if (code)
                        {
                            if (!m_EditingPrefab)
                                CommitSceneEdits();
                            result = documents.RunCode(m_AssetImports->GetConfig().AssetDirectory,
                                                       &scene,
                                                       &LevelHistory(),
                                                       op,
                                                       args,
                                                       user.FullAccess,
                                                       m_Play.IsActive());
                            if (before != LevelHistory().UndoStamp() && LevelHistory().CanUndo())
                                row.Stamp = *LevelHistory().UndoStamp();
                        }
                        else if (SceneOperations::IsUIFile(op))
                        {
                            if (!read && m_Play.IsActive())
                                throw std::invalid_argument("Stop Play before editing UI");
                            result = SceneOperations::UIFile(
                                m_AssetImports->GetConfig().AssetDirectory, op, args, m_Assets.get(), {}, &documents);
                            if (result.value("changed", false))
                                result["saved"] =
                                    J::array({fs::u8path(result.at("file").get<std::string>())
                                                  .lexically_relative(m_AssetImports->GetConfig().AssetDirectory)
                                                  .generic_u8string()});
                        }
                        else
                            result = documents.Call(
                                m_AssetImports->GetConfig().AssetDirectory, &scene, op, args, m_Play.IsActive());
                        if (op == "save" || op == "create" || result.contains("saved"))
                        {
                            *user.Pending = result;
                            auto reply    = std::shared_ptr<J>(user.Pending, &(*user.Pending)["build"]);
                            const auto paths =
                                result.contains("saved") ? result.at("saved") : J::array({result.at("asset")});
                            auto started = m_AssetImports->StartToolImport({{"paths", paths}}, reply);
                            if (auto* error = std::get_if<AssetError>(&started))
                                throw std::runtime_error("Saved but import failed. " + error->Message);
                            return J(J::value_t::discarded);
                        }
                    }
                }
                else if (op == "revert")
                    throw std::runtime_error("Choose an asset to revert");
                else if (op == "guide")
                    result = SceneOperations::Guide(LiveCatalog(), args, user.FullAccess);
                else if (op == "search" || op == "describe")
                    result = SceneOperations::Discover(LiveCatalog(), op, args, user.FullAccess);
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
                    {
                        result["snapshot"] = YAML::Dump(SceneSerializer::SerializeNode(scene));
                        if (op == "render_frame" && requested == "@open" && m_AssetImports)
                        {
                            const auto sources = m_AssetImports->GetKnownSources();
                            result["timelines"] =
                                SceneQueries::TimelineDrafts(scene, [&](SourceAssetID id) -> const AssetDocument* {
                                    for (const auto& source : sources)
                                        if (source.sourceAssetID == id)
                                            return m_TimelinePanel.ToolDocument(
                                                m_AssetImports->ResolveSourcePath(source.Path), false);
                                    return nullptr;
                                });
                        }
                    }
                }
                else if (op == "uses")
                {
                    if (!m_AssetImports)
                        throw std::runtime_error("Asset service unavailable");
                    const auto& config = m_AssetImports->GetConfig();
                    result             = SceneOperations::Uses(
                        config.RootDirectory,
                        config.AssetDirectory,
                        {{m_ScenePath.lexically_relative(config.RootDirectory).generic_u8string(), &scene}},
                        args,
                        [this] { return m_AssetImports->ReferenceAssets(); });
                }
                else if (op == "assets_list")
                {
                    if (!m_AssetImports)
                        throw std::runtime_error("Asset service unavailable");
                    result = m_AssetImports->ListAssets(args);
                }
                else if (op == "assets_import")
                {
                    if (!m_AssetImports)
                        throw std::runtime_error("Asset service unavailable");
                    if (user.Pending->empty())
                    {
                        if (args.contains("settings") && m_ProductImportPanel.IsDirty() &&
                            args.at("settings").contains(m_ProductImportPanel.SelectedPath()))
                            throw std::runtime_error("Save or revert unsaved changes in the Asset Importer first");
                        auto started = m_AssetImports->StartToolImport(args, user.Pending);
                        if (const auto* error = std::get_if<AssetError>(&started))
                            throw std::runtime_error(error->Message);
                        return J(J::value_t::discarded);
                    }
                    result = std::move(*user.Pending);
                    if (args.contains("settings") && !m_ProductImportPanel.ReloadSources())
                        result["panelError"] = m_ProductImportPanel.GetError();
                    if (result.contains("error"))
                        row.Error = result.at("error").at("message").get<std::string>();
                }
                else if (op == "capture")
                {
                    auto panel = CapturePanel(args.value("panel", ""));
                    if (args.contains("size") || args.contains("out") || args.contains("picture"))
                    {
                        auto dimensions = args.value("size", "1280x720");
                        auto path = fs::u8path(args.value("out", "capture.png"));
                        if (!panel.empty() || path.extension() != ".png" ||
                            !std::regex_match(dimensions, std::regex("[1-9][0-9]{0,3}x[1-9][0-9]{0,3}")) ||
                            std::stoul(dimensions) > 8192 || std::stoul(dimensions.substr(dimensions.find('x') + 1)) > 8192)
                            throw std::invalid_argument("Choose a game size up to 8192x8192 and a PNG file");
                        if (!m_Viewport || !m_Assets)
                            throw std::runtime_error("Game renderer unavailable");
                        // Draw the current pose, VFX and script-owned UI into a private target.
                        std::optional<std::map<SourceAssetID, std::string>> paths;
                        auto                                                sourcePath = [&](SourceAssetID id) {
                            if (!paths && m_AssetImports)
                            {
                                paths.emplace();
                                for (const auto& source : m_AssetImports->GetKnownSources())
                                    paths->emplace(source.sourceAssetID, source.Path.ToString());
                            }
                            return paths && paths->count(id) ? paths->at(id) : std::string {};
                        };
                        result = SceneQueries::Render(scene,
                                                      *m_Assets,
                                                      {{"size", dimensions},
                                                       {"out", path.generic_u8string()},
                                                       {"time", 0},
                                                       {"picture", args.value("picture", false)},
                                                       {"strictRayMaterials", args.value("strictRayMaterials", false)},
                                                       {"frames", 1},
                                                       {"snapshotOnly", true},
                                                       {"snapshotTime", m_Play.GetPlayTime()}},
                                                      m_Viewport->GetRenderer()->GetDevice(),
                                                      true,
                                                      sourcePath,
                                                      m_AssetImports ? &m_AssetImports->GetPluginHost() : nullptr);
                    }
                    else if (m_ToolCapture)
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
                        m_CaptureError =
                            RenderHardware::RequestFrameCapture(Application::Get().GetWindow(), m_CaptureFile.u8string());
                        m_CaptureRequest = user.Request;
                        return J(J::value_t::discarded);
                    }
                    else if (m_CaptureError && !m_CaptureError->empty())
                        throw std::runtime_error(*m_CaptureError);
                    else if (fs::exists(m_CaptureFile))
                        result["path"] = FinishToolCapture().generic_u8string();
                    else if (elapsed < std::chrono::seconds(5))
                        return J(J::value_t::discarded);
                    else
                        throw std::runtime_error("Window capture timed out");
                }
                else if (op == "project_info")
                {
                    const auto identity =
                        RenderHardware::GetVulkanDeviceIdentity(*m_Viewport->GetRenderer()->GetDevice());
                    result = {{"mode", "editor"},
                              {"recovery_available", m_StartupRecovery},
                              {"adapter", {{"name", identity.GPU}, {"reason", identity.SelectionReason}}},
                              {"project", m_ProjectFile.generic_u8string()},
                              {"scene", m_ScenePath.generic_u8string()}};
                }
                else if (op == "frame_stats")
                {
                    result = SceneOperations::Stats(m_Play, args);
                    row.Label = "Read Play frame timings";
                }
                else if (op == "log_read")
                {
                    result = SceneOperations::LogRead(args);
                    row.Label = "Read " + std::to_string(result.at("entries").size()) + " log entries";
                }
                else if (op == "ui_stack")
                {
                    result    = SceneOperations::UIStack(m_Play, args);
                    row.Label = "Changed UI screen stack";
                }
                else if (op == "input")
                {
                    result = SceneOperations::Input(m_Play, args, user.Lifetime);
                    row.Label = "Queued " + std::to_string(args.at("events").size()) + " game input events";
                }
                else if (op == "wait" || op == "watch")
                {
                    if (elapsed > std::chrono::seconds(35))
                        throw std::runtime_error(op + " timed out after 35 seconds waiting for game frames");
                    result = SceneOperations::Observe(m_Play, scene, m_ScenePath.generic_u8string(), op, args,
                                                      user.Pending.get());
                    if (result.is_discarded())
                        return result;
                    row.Label = op == "watch" ? "Recorded " + std::to_string(result.at("rows").size()) + " samples" :
                                result.at("timeout") == true ? "Wait timed out" : "Wait condition met";
                }
                else if (op == "script_new")
                {
                    if (m_Play.IsActive())
                        throw std::runtime_error("Stop Play before creating a script");
                    result = SceneOperations::NewScript(ScriptProjectPath(), args);
                    row.Label = "Created script " + args.at("name").get<std::string>();
                }
                else if (op == "test_run")
                {
                    if (m_Play.IsActive() || m_Scripts.Building())
                        throw std::runtime_error("Stop Play and finish building before running tests");
                    auto& pending = *user.Pending;
                    if (pending.contains("failure"))
                        throw std::runtime_error(pending.at("failure").get<std::string>());
                    if (!pending.contains("report"))
                    {
                        if (!m_TestStep)
                        {
                            m_TestStep = SceneOperations::BeginTests(scene, m_ProjectConfig.RootDirectory, m_ScenePath, args);
                            m_RemoteTest = true;
                            m_TestClient = user.Pending;
                        }
                        return J(J::value_t::discarded);
                    }
                    result = pending.at("report");
                }
                else if (op == "script_build")
                {
                    if (m_Play.IsActive())
                        throw std::runtime_error("Stop Play before building scripts");
                    if (m_ToolBuildRequest != user.Request)
                    {
                        if (!fs::is_regular_file(ScriptProjectPath()))
                            throw std::runtime_error("No script project. Call script_new first");
                        if (m_Scripts.Building())
                            return J(J::value_t::discarded);
                        if (!m_Scripts.Enabled())
                            LoadProjectScripts(true);
                        if (!m_Scripts.Enabled())
                            throw std::runtime_error("Script runtime unavailable");
                        m_ToolReloaded = false;
                        m_Scripts.Rebuild();
                        if (!m_Scripts.Building())
                            throw std::runtime_error("Build paused. Resume the debugger first");
                        m_ToolBuildRequest = user.Request;
                    }
                    if (m_Scripts.Building())
                        return J(J::value_t::discarded);
                    result = SceneOperations::BuildReport(m_ToolBuild, m_ToolReloaded, m_Scripts.FirstError, &scene);
                    row.Label = m_ToolReloaded ? "Built and loaded scripts" : "Built scripts without reload";
                }
                else if (op == "play_state" || op == "play_start" || op == "play_stop" ||
                         op == "play_pause" || op == "play_resume" || op == "play_step")
                {
                    result = PlayTool(op, args, user.Request, elapsed, row.Label);
                    if (result.is_discarded())
                        return result;
                }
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
                else if (op == "pick_2d")
                {
                    auto& hits = result["hits"] = J::array();
                    for (auto id : m_ViewportPanel.PickStack({args.at("x").get<float>(), args.at("y").get<float>()}))
                        hits.push_back(std::to_string(uint64_t(id)));
                    result["entity"] = hits.empty() ? J(nullptr) : hits.front();
                }
                else if (op == "align_2d" || op == "distribute_2d" || op == "rectangle_2d" || op == "order_2d")
                {
                    if (m_Play.IsActive() || m_ViewportPanel.IsGizmoDragging() || ImGui::IsAnyItemActive() ||
                        !m_Viewport)
                        throw std::runtime_error("Finish editing and stop Play first");
                    auto targets = m_HierarchyPanel.TopMostSelected();
                    if (args.contains("entities"))
                    {
                        targets.clear();
                        std::unordered_set<UUID> ids;
                        for (const J& key : args.at("entities"))
                        {
                            auto item = entity({{"entity", key}});
                            if (ids.insert(item.GetUUID()).second)
                                targets.push_back(item);
                        }
                        targets.erase(std::remove_if(targets.begin(),
                                                     targets.end(),
                                                     [&](Entity item) {
                                                         for (auto p = scene.GetParent(item); p; p = scene.GetParent(p))
                                                             if (ids.count(p.GetUUID()))
                                                                 return true;
                                                         return false;
                                                     }),
                                      targets.end());
                    }
                    if (targets.empty())
                        throw std::runtime_error("Choose objects first");
                    if (op == "rectangle_2d")
                    {
                        const auto action = args.at("action").get<std::string>();
                        glm::vec2  delta(args.at("x").get<float>(), args.at("y").get<float>());
                        if (!std::isfinite(delta.x) || !std::isfinite(delta.y))
                            throw std::runtime_error("Enter finite coordinates");
                        Gizmo::RectHit hit;
                        if (action == "place")
                        {
                            hit.Action = Gizmo::RectAction::Move;
                            delta -= Gizmo::SelectionFrame(scene,
                                                           targets,
                                                           {KansFileSystem::Sorting().PlaneXZ,
                                                            &m_Viewport->GetLastResult().View.Scene.sceneCamera})
                                         .Pivot;
                        }
                        else if (action == "pivot")
                            hit.Action = Gizmo::RectAction::Pivot;
                        else if (action == "resize")
                        {
                            const std::vector<std::string> names {"bottom_left",
                                                                  "bottom",
                                                                  "bottom_right",
                                                                  "right",
                                                                  "top_right",
                                                                  "top",
                                                                  "top_left",
                                                                  "left"};
                            auto at = std::find(names.begin(), names.end(), args.at("handle").get<std::string>());
                            if (at == names.end())
                                throw std::runtime_error("Choose an edge or corner handle");
                            hit = {Gizmo::RectAction::Resize, Gizmo::RectHandles[at - names.begin()]};
                        }
                        else
                            throw std::runtime_error("Choose resize, pivot or place");
                        m_ViewportPanel.EditRectangle(targets,
                                                      hit,
                                                      delta,
                                                      args.value("snap", m_ViewportPanel.GetViewOptions().Snap),
                                                      args.value("keepRatio", false),
                                                      args.value("fromCenter", false));
                    }
                    else if (op == "order_2d")
                    {
                        const std::map<std::string, Gizmo::OrderChange> changes = {
                            {"front", Gizmo::OrderChange::Front},
                            {"back", Gizmo::OrderChange::Back},
                            {"forward", Gizmo::OrderChange::Forward},
                            {"backward", Gizmo::OrderChange::Backward}};
                        auto change = changes.find(args.at("direction").get<std::string>());
                        if (change == changes.end())
                            throw std::runtime_error("Unknown direction");
                        Gizmo::ChangeOrder(scene,
                                           targets,
                                           m_Viewport->HiddenInEditor(),
                                           m_Viewport->GetLastResult().View,
                                           change->second);
                    }
                    else
                    {
                        auto axis = args.at("axis").get<std::string>();
                        auto edge = args.value("edge", "center");
                        if (axis != "horizontal" && axis != "vertical")
                            throw std::runtime_error("Choose horizontal or vertical");
                        if (edge != "start" && edge != "center" && edge != "end")
                            throw std::runtime_error("Choose start, center or end");
                        for (auto target : targets)
                            if (!Gizmo::CanTransform(scene, target))
                                throw std::runtime_error("Cannot arrange under a parent with zero scale");
                        Gizmo::Arrange(
                            scene,
                            targets,
                            {KansFileSystem::Sorting().PlaneXZ, &m_Viewport->GetLastResult().View.Scene.sceneCamera},
                            axis == "vertical" ? 1 : 0,
                            edge == "start" ? -1.f :
                            edge == "end"   ? 1.f :
                                              0.f,
                            op == "distribute_2d");
                    }
                    LevelHistory().Record(scene);
                    result["count"] = targets.size();
                    if (before != LevelHistory().UndoStamp() && LevelHistory().CanUndo())
                        row.Stamp = *LevelHistory().UndoStamp();
                }
                else if (op == "viewport" || op == "set_viewport")
                {
                    const std::vector<std::string> gizmos = {
                        "select", "move", "rotate", "scale", "transform", "rectangle"};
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
                        if (m_ViewportPanel.IsGizmoDragging())
                            throw std::runtime_error("Finish the drag first");
                        const bool planar = args.value("twoD", m_ViewportPanel.Is2D());
                        if (!planar && options.Tool == uint8_t(ViewportPanel::Tool::Rectangle))
                        {
                            if (args.contains("gizmo"))
                                throw std::runtime_error("Turn on the 2D view for Rectangle");
                            options.Tool = uint8_t(ViewportPanel::Tool::Move);
                        }
                        options.Snap                 = args.value("snap", options.Snap);
                        options.SnapPlane.Pixels     = args.value("pixels", options.SnapPlane.Pixels);
                        options.SnapPlane.Grid       = args.value("grid", options.SnapPlane.Grid);
                        options.SnapPlane.Neighbours = args.value("neighbours", options.SnapPlane.Neighbours);
                        options.SnapPlane.PixelCells = args.value("pixelCells", options.SnapPlane.PixelCells);
                        options.SnapPlane.Enclose    = args.value("enclose", options.SnapPlane.Enclose);
                        options.SnapMove             = args.value("cell", options.SnapMove);
                        if (!(options.SnapMove > 0 && std::isfinite(options.SnapMove)))
                            throw std::runtime_error("Cell size must be positive");
                        auto isolate = m_ViewportPanel.IsolatedLayer();
                        if (args.contains("isolate"))
                        {
                            if (!args.at("isolate").get<bool>())
                                isolate.reset();
                            else if (selected)
                                isolate = Gizmo::OuterLayer(scene, selected);
                            else
                                throw std::runtime_error("Select an object to isolate its layer");
                        }
                        m_ViewportPanel.SetUnlitSprites(args.value("unlitSprites", m_ViewportPanel.UnlitSprites()));
                        m_ViewportPanel.Set2D(planar);
                        m_ViewportPanel.IsolateLayer(isolate);
                        m_ViewportPanel.ApplyViewOptions(options);
                    }
                    auto size = m_ViewportPanel.GetRenderSize();
                    result    = {{"gizmo", gizmos.at(options.Tool)},
                                 {"shading", shading.at(size_t(options.ViewMode))},
                                 {"twoD", m_ViewportPanel.Is2D()},
                                 {"plane", KansFileSystem::Sorting().PlaneXZ ? "XZ" : "XY"},
                                 {"pixelsPerUnit", KansFileSystem::Sorting().PixelsPerUnit},
                                 {"width", size.x},
                                 {"height", size.y},
                                 {"unlitSprites", m_ViewportPanel.UnlitSprites()},
                                 {"snap", options.Snap},
                                 {"cell", options.SnapMove},
                                 {"pixels", options.SnapPlane.Pixels},
                                 {"grid", options.SnapPlane.Grid},
                                 {"neighbours", options.SnapPlane.Neighbours},
                                 {"pixelCells", options.SnapPlane.PixelCells},
                                 {"enclose", options.SnapPlane.Enclose},
                                 {"isolate", bool(m_ViewportPanel.IsolatedLayer())}};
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
                        if (m_ViewportPanel.Is2D())
                        {
                            camera.SetPlane(KansFileSystem::Sorting().PlaneXZ);
                            state = camera.GetState();
                        }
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
                        auto id = CapturePanel(args.at("panel").get<std::string>());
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
                         J::array({J {{"scene", m_ScenePath.generic_u8string()}, {"dirty", LevelHistory().IsModified()}}})}};
                    for (size_t i = 1; i < m_MajorTabs.TabCount(); ++i)
                        if (auto* doc = m_MajorTabs.DocumentOf(i))
                            result["documents"].push_back(
                                {{"asset", doc->GetFile().generic_u8string()}, {"dirty", doc->IsDirty()}});
                    // Keep main strip indices stable and include the detached documents too.
                    for (auto* editor : AssetEditors())
                        for (size_t i = 0; i < editor->DocumentCount(); ++i)
                        {
                            auto& doc = editor->GetDocument(i);
                            if (!doc.IsStartPage())
                                result["documents"].push_back(
                                    {{"asset", doc.GetFile().generic_u8string()}, {"dirty", doc.IsDirty()}});
                        }
                }
                else if (op == "open_asset")
                {
                    auto root = fs::weakly_canonical(m_ProjectConfig.RootDirectory);
                    auto file = fs::weakly_canonical(root / fs::u8path(args.at("asset").get<std::string>()));
                    auto rel  = file.lexically_relative(root);
                    if (rel.empty() || *rel.begin() == ".." || !fs::is_regular_file(file) ||
                        file.extension() == ".cs" || file.extension() == ".kans")
                        throw std::runtime_error("Expected a project asset");
                    if (file.extension() == ".prefab")
                    {
                        if (!OpenPrefab(file))
                            throw std::runtime_error(m_SceneFileError);
                    }
                    else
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
                    // Answer only after decoding succeeds. A failed open leaves the current scene selected.
                    auto status = op == "open" ? OpenScene(path, false) : SaveScene(path);
                    if (auto* error = std::get_if<AssetError>(&status))
                        throw std::runtime_error(error->Message);
                    result["scene"] = path.generic_u8string();
                }
                else
                {
                    if ((op == "undo" || op == "redo") && m_Play.IsActive())
                        throw std::runtime_error("Undo unavailable during Play");
                    if ((op == "undo" &&
                         UndoRouting::NextUndo(LevelHistory(), ViewportVfxDocument()) == UndoRouting::Target::Asset) ||
                        (op == "redo" &&
                         UndoRouting::NextRedo(LevelHistory(), ViewportVfxDocument()) == UndoRouting::Target::Asset))
                        throw std::runtime_error("Next step belongs to an asset");
                    SceneHistory transient;
                    m_AssetTools.Imports = m_AssetImports.get();
                    if (!m_AssetTools.Panel)
                        m_AssetTools.Panel = [this](const fs::path& file, bool editing) {
                            return SourcePanel(file, editing);
                        };
                    const auto registry = m_Assets ? m_Assets->GetRegistry() : nullptr;
                    result              = SceneOperations::Apply(
                        scene,
                        m_Play.IsActive() ? transient : LevelHistory(),
                        op,
                        args,
                        user.Access ? OperationAccess::Edit : OperationAccess::Read,
                        [this] {
                            if (!m_AssetImports)
                                throw std::runtime_error("Asset service unavailable");
                            return m_AssetImports->ReferenceAssets();
                        },
                        {},
                        &m_AssetTools);
                    if (m_Assets && registry != m_Assets->GetRegistry())
                        Record(RefreshProductAssets());
                    if (m_Play.IsActive() && op == "write")
                        result["saved"] = false;
                    if (before != LevelHistory().UndoStamp() && op != "undo" && LevelHistory().CanUndo())
                    {
                        row.Stamp = *LevelHistory().UndoStamp();
                        row.Label = LevelHistory().UndoLabels().front();
                    }
                    auto mark = [&](const J& value) {
                        try
                        {
                            row.Entity = std::stoull(value.get<std::string>());
                            if (!read && !m_EditingPrefab)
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
                if (assetEdit)
                {
                    row.Label = op + " " + result.value("asset", result.value("kind", ""));
                    if (op == "write" || op == "add" || op == "remove")
                        row.Label += " / " + args.value("path", "");
                    if (result.value("dirty", false))
                        row.Label += " (draft not saved yet)";
                }
                if (row.Label.rfind("AI ", 0) == 0)
                    row.Label.erase(0, 3);
                if (op.rfind("play_", 0) == 0 || op == "script_build")
                    result = SceneOperations::WithLog(std::move(result), *user.LogPosition);
                if (op == "read" && m_LastToolPump != EditorLink::Clock::time_point{})
                {
                    using Millis = std::chrono::duration<double, std::milli>;
                    double gap = Millis(handlerStart - m_LastToolPump).count();
                    double work = Millis(EditorLink::Clock::now() - handlerStart).count();
                    if (gap > 250 || work > 250)
                        result["timing_ms"] = {{"since_previous_pump", gap}, {"asset_import_poll", m_ImportMs},
                                               {"script_build_poll_and_reload", m_ReloadMs}, {"read", work}};
                }
                if (showScene && user.Pending->contains("sceneTabActivated"))
                    result["sceneTabActivated"] = true;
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
        m_LastToolPump = EditorLink::Clock::now();
        if (m_Question)
        {
            auto clients = m_Tools->Clients();
            if (std::none_of(
                    clients.begin(), clients.end(), [&](auto* client) { return client->Request == m_Question; }))
                m_Question = 0;
        }
    }
} // namespace Kans
