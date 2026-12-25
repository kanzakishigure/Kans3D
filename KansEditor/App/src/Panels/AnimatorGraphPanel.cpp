#include "../CaptureControls.h"
#include "KansEditorCore/EntityNames.h"
#include "UI/AssetChoiceRow.h"
#include "AnimatorGraphPanel.h"
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include "Kans3D/Animation/AnimatorComponent.h"
#include "Kans3D/Scene/Components.h"
#include "Kans3D/Scene/Scene.h"
#include "Components/ComponentEditors.h"
#include "UI/EditorIcons.h"
#include "UI/PropertyGrid.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Animation/AnimationProduct.h"
#include "KansEditorCore/SceneHistory.h"
#include "KansEditorCore/EditorAssetImportService.h"
#include "KansEditorCore/UI/SourceBuild.h"

namespace Kans
{
    namespace
    {
        constexpr float NodeWidth = 150.0f, NodeHeight = 44.0f;
        const ImVec2    AnyStatePosition {-200.0f, 0.0f};

        // A name field; full width unless the caller set the next item's width.
        bool InputName(const char* id, std::string& value)
        {
            char buffer[128] = {};
            value.copy(buffer, sizeof(buffer) - 1);
            if (!(ImGui::GetCurrentContext()->NextItemData.HasFlags & ImGuiNextItemDataFlags_HasWidth))
                ImGui::SetNextItemWidth(-FLT_MIN);
            if (!ImGui::InputText(id, buffer, sizeof(buffer)))
                return false;
            value = buffer;
            return true;
        }

        ImVec2 Add(ImVec2 a, ImVec2 b) { return {a.x + b.x, a.y + b.y}; }
        ImVec2 Center(ImVec2 position) { return {position.x + NodeWidth * 0.5f, position.y + NodeHeight * 0.5f}; }

        // Where the segment from the centre towards `toward` leaves the node rectangle.
        ImVec2 Edge(ImVec2 center, ImVec2 toward)
        {
            const float dx = toward.x - center.x, dy = toward.y - center.y;
            const float sx = std::abs(dx) > 1e-3f ? (NodeWidth * 0.5f) / std::abs(dx) : 1e9f;
            const float sy = std::abs(dy) > 1e-3f ? (NodeHeight * 0.5f) / std::abs(dy) : 1e9f;
            const float s  = std::min({sx, sy, 1.0f});
            return {center.x + dx * s, center.y + dy * s};
        }
    } // namespace

    ImVec2 AnimationControllerDocument::NodePosition(const AnimationLayer& layer, size_t state)
    {
        // States never moved in the editor sit on a grid; the asset stores a position once moved.
        if (const auto& saved = layer.States[state].EditorPosition)
            return {saved->x, saved->y};
        return {float(state % 4) * 210.0f, float(state / 4) * 110.0f};
    }

    void AnimationControllerDocument::MoveNode(AnimationLayer& layer, size_t state, ImVec2 delta)
    {
        const ImVec2 p                     = Add(NodePosition(layer, state), delta);
        layer.States[state].EditorPosition = glm::vec2(p.x, p.y);
    }

    bool AnimationControllerDocument::ClipCombo(const char* id, const char* label, AnimationMotion& motion)
    {
        AssetID& clip = motion.Clip;
        std::string current = motion.InlineClip ? "(inline)" : "(none)";
        for (const auto& choice : m_Editor.Choices)
            if (!motion.InlineClip && choice.ID == clip)
                current = AssetChoiceImport::Get().Label(choice);
        bool changed = false;
        ImGui::PushID(id);
        if (PropertyGrid::Row(label) && ImGui::BeginCombo("##clip", current.c_str(), ImGuiComboFlags_HeightLarge))
        {
            Picker::Filter();
            if (Picker::None("(none)", !motion.InlineClip && !clip.IsValid()))
                clip = {}, changed = true;
            m_Boxes.ClearClip = ImGui::GetCurrentContext()->LastItemData.Rect;
            for (const auto& choice : m_Editor.Choices)
                if (choice.Type == AssetType::AnimationClip && Picker::Matches(choice.Name))
                {
                    if (AssetChoiceRow(choice, !motion.InlineClip && choice.ID == clip))
                        clip = choice.ID, changed = true;
                    m_Boxes.PickClip = ImGui::GetCurrentContext()->LastItemData.Rect;
                }
            AssetFileRows(AssetType::AnimationClip, Picker::Matches);
            ImGui::EndCombo();
        }
        m_Boxes.Clip = ImGui::GetCurrentContext()->LastItemData.Rect;
        if (changed)
            motion.InlineClip.reset();
        std::string profile = "Animator profile";
        for (auto& choice : m_Editor.Choices)
            if (choice.ID == motion.RetargetProfile)
                profile = AssetChoiceImport::Get().Label(choice);
        if (PropertyGrid::Row("Retarget profile") && ImGui::BeginCombo("##retarget", profile.c_str()))
        {
            Picker::Filter();
            if (Picker::None("Animator profile", !motion.RetargetProfile.IsValid()))
                motion.RetargetProfile = {}, changed = true;
            for (auto& choice : m_Editor.Choices)
                if (choice.Type == AssetType::RetargetProfile && Picker::Matches(choice.Name) &&
                    AssetChoiceRow(choice, choice.ID == motion.RetargetProfile))
                    motion.RetargetProfile = choice.ID, changed = true;
            ImGui::EndCombo();
        }
        ImGui::PopID();
        return changed;
    }


    AnimationControllerEditorWindow::AnimationControllerEditorWindow()
        : m_Window([] {
            AssetEditorWindow::Config config;
            config.Kind = "AnimationController";
            config.Title = "Animation Controller Editor";
            config.DocumentIcon = ICON_FA_PERSON_RUNNING;
            using D = AnimationControllerDocument;
            config.Panels = {
                {D::Parameters, "Parameters", ICON_FA_LIST, PanelDock::Left, true, 0},
                {D::Graph, "Graph", ICON_FA_DIAGRAM_PROJECT, PanelDock::Center, false, 0},
                {D::Details, "Details", ICON_FA_SLIDERS, PanelDock::Right, true, 0},
            };
            config.LeftShare = 0.23f;
            config.RightShare = 0.29f;
            config.BottomShare = 0;
            return config;
        }())
    {
    }

    AnimationControllerDocument* AnimationControllerEditorWindow::Open(const std::filesystem::path& file, bool focus)
    {
        if (auto* doc = static_cast<AnimationControllerDocument*>(m_Window.Find(file)))
        {
            if (!doc->IsLoaded())
                doc->Revert();
            if (focus)
                m_Window.Focus(file);
            return doc;
        }
        auto next = std::make_unique<AnimationControllerDocument>(*this, file);
        if (!focus && !next->IsLoaded())
            return nullptr;
        auto& shown = focus ? m_Window.Open(std::move(next)) : m_Window.OpenInBackground(std::move(next));
        return static_cast<AnimationControllerDocument*>(&shown);
    }

    std::variant<std::filesystem::path, AssetError>
    AnimationControllerEditorWindow::Create(const std::filesystem::path& directory,
                                            const Ref<Scene>&            scene,
                                            Entity                       entity,
                                            std::string                  stem)
    {
        if (Service && Service->IsReadOnly(directory))
            return AssetError {AssetErrorCode::InvalidArgument, "Plugin content is read-only"};
        if (entity)
            stem = entity.GetComponent<TagComponent>().Tag;
        for (char& c : stem)
            if (std::string("\\/:*?\"<>|").find(c) != std::string::npos)
                c = '_';
        if (stem.empty() || stem == "." || stem == "..")
            stem = "NewAnimationController";

        // Use the exporter's exclusive file creation for new assets too. A resting state makes Base valid.
        AnimatorComponent fresh;
        fresh.InlineController.emplace();
        fresh.InlineController->Motions.emplace_back();
        fresh.InlineController->Layers.push_back({"Base"});
        fresh.InlineController->Layers.front().States.push_back({"Rest", 0});
        const auto& source = entity ? entity.GetComponent<AnimatorComponent>() : fresh;
        std::string name = stem;
        for (size_t i = 2;; ++i)
        {
            const auto file = directory / std::filesystem::u8path(name + ".animcontroller");
            std::error_code error;
            if (!m_Window.Find(file) && !std::filesystem::exists(file, error))
                break;
            name = stem + std::to_string(i);
        }
        auto result = ExportInlineController(source.InlineController ? source : fresh, directory, name);
        if (auto* file = std::get_if<std::filesystem::path>(&result))
        {
            if (entity)
                m_Pending.push_back({*file, scene, entity.GetUUID(), source});
            Open(*file);
            SetStatus(*file, QueueBuild(*file));
        }
        return result;
    }

    AssetID AnimationControllerEditorWindow::FindController(const std::filesystem::path& file) const
    {
        std::error_code error;
        const auto target = std::filesystem::weakly_canonical(file, error);
        if (!error)
            for (const auto& choice : Choices)
                if (choice.Type == AssetType::AnimationController && choice.SourcePath == target)
                    return choice.ID;
        return {};
    }

    void AnimationControllerEditorWindow::ResetImports()
    {
        m_Pending.clear();
        m_Builds.clear();
        m_Building.clear();
        Service = nullptr;
    }

    void AnimationControllerEditorWindow::SetStatus(const std::filesystem::path& file, const std::string& message, bool error)
    {
        if (auto* doc = static_cast<AnimationControllerDocument*>(m_Window.Find(file)))
            doc->m_Status = message, doc->m_StatusError = error;
    }

    std::string AnimationControllerEditorWindow::QueueBuild(const std::filesystem::path& file)
    {
        if (!Service)
            return "Saved.";
        // Coalesce waiting saves only. A save during this file's own build needs another pass.
        if (std::find(m_Builds.begin(), m_Builds.end(), file) == m_Builds.end())
            m_Builds.push_back(file);
        return "Saved. Import queued.";
    }

    AssetError AnimationControllerEditorWindow::BuildFailed(const std::filesystem::path& file, AssetError error)
    {
        error.Message = file.filename().u8string() + " import failed: " + error.Message;
        SetStatus(file, error.Message, true);
        if (std::find(m_Builds.begin(), m_Builds.end(), file) == m_Builds.end())
            m_Pending.erase(std::remove_if(m_Pending.begin(), m_Pending.end(),
                                           [&](const Pending& pending) { return pending.File == file; }),
                            m_Pending.end());
        return error;
    }

    std::variant<std::monostate, AssetError> AnimationControllerEditorWindow::StartNextBuild()
    {
        if (!Service || !m_Building.empty() || m_Builds.empty())
            return std::monostate {};
        auto snapshot = Service->GetSnapshot();
        if (auto* state = std::get_if<EditorAssetImportSnapshot>(&snapshot);
            state && state->State == EditorAssetImportState::Building)
            return std::monostate {};
        auto file = std::move(m_Builds.front());
        m_Builds.pop_front();
        auto started = StartSavedSource(*Service, file);
        if (auto* error = std::get_if<AssetError>(&started))
            return BuildFailed(file, *error);
        SetStatus(file, "Saved. Importing...");
        m_Building = std::move(file);
        return std::monostate {};
    }

    // Consume the terminal snapshot before any other importer can start a new session.
    std::variant<std::monostate, AssetError> AnimationControllerEditorWindow::CompleteBuild()
    {
        if (!Service || m_Building.empty())
            return std::monostate {};
        auto snapshot = Service->GetSnapshot();
        auto file = std::exchange(m_Building, std::filesystem::path {});
        if (auto* error = std::get_if<AssetError>(&snapshot))
            return BuildFailed(file, *error);
        const auto& state = std::get<EditorAssetImportSnapshot>(snapshot);
        if (state.Error)
            return BuildFailed(file, *state.Error);
        SetStatus(file, "Imported.");
        return std::monostate {};
    }

    void AnimationControllerEditorWindow::Assign(const Ref<Scene>& scene, bool editing, SceneHistory& history)
    {
        for (auto it = m_Pending.begin(); it != m_Pending.end();)
        {
            if (it->Owner.expired())
            {
                it = m_Pending.erase(it);
                continue;
            }
            if (m_Building == it->File || std::find(m_Builds.begin(), m_Builds.end(), it->File) != m_Builds.end())
            {
                ++it;
                continue;
            }
            const AssetID id = editing && scene == it->Owner.lock() && Published ? Published(it->File) : AssetID {};
            if (!id.IsValid())
            {
                ++it;
                continue;
            }
            Entity entity = scene->GetEntityByUUID(it->Character);
            if (entity && entity.HasComponent<AnimatorComponent>() &&
                entity.GetComponent<AnimatorComponent>().InstanceID == it->Original.InstanceID &&
                entity.GetComponent<AnimatorComponent>() == it->Original)
            {
                history.Record(*scene);
                entity.PatchComponent<AnimatorComponent>([&](AnimatorComponent& animator) {
                    animator.Controller = id;
                    animator.InlineController.reset();
                });
                scene->ResetAnimator(entity);
                history.Record(*scene);
            }
            it = m_Pending.erase(it);
        }
    }

    AnimationControllerDocument::AnimationControllerDocument(AnimationControllerEditorWindow& editor, std::filesystem::path file)
        : m_Editor(editor), m_File(std::move(file))
    {
        Revert();
    }

    void AnimationControllerDocument::Commit()
    {
        if (m_Index < m_Saved)
            m_Saved = size_t(-1);
        m_History.resize(m_Index + 1);
        m_History.push_back(m_Data);
        ++m_Index;
        if (m_Index > SceneHistory::Limit)
        {
            m_History.erase(m_History.begin());
            --m_Index;
            if (m_Saved != size_t(-1))
                --m_Saved;
        }
        m_Holder = 0;
        m_Status.clear();
    }

    void AnimationControllerDocument::Finish()
    {
        if (!m_Holder)
            return;
        if (ImGui::GetCurrentContext())
        {
            if (ImGui::GetActiveID() == m_Holder)
                ImGui::ClearActiveID();
            auto& deactivated = ImGui::GetCurrentContext()->InputTextDeactivatedState;
            if (deactivated.ID == m_Holder)
                deactivated.ID = 0;
        }
        Commit();
    }

    void AnimationControllerDocument::Update()
    {
        if (m_Holder && ImGui::GetActiveID() != m_Holder)
            Finish();
    }

    void AnimationControllerDocument::Edit(const std::function<void(AnimationControllerData&)>& change)
    {
        if (!IsLoaded())
            return;
        Finish();
        change(m_Data);
        Commit();
    }

    bool AnimationControllerDocument::Save()
    {
        Finish();
        if (!IsLoaded())
            return false;
        if (m_Editor.Service && m_Editor.Service->IsReadOnly(m_File))
        {
            m_Status = "Plugin content is read-only", m_StatusError = true;
            return false;
        }
        auto result = WriteAnimationControllerSource(m_File, m_Data);
        if (auto error = std::get_if<AssetError>(&result))
        {
            m_Status = error->Message, m_StatusError = true;
            return false;
        }
        m_Saved = m_Index;
        m_Status = m_Editor.QueueBuild(m_File), m_StatusError = false;
        return true;
    }

    void AnimationControllerDocument::Revert()
    {
        Finish();
        auto result = ReadAnimationControllerSource(m_File);
        if (auto error = std::get_if<AssetError>(&result))
        {
            m_Status = error->Message, m_StatusError = true;
            return;
        }
        m_History.clear();
        m_History.push_back(std::move(std::get<AnimationControllerData>(result)));
        m_Index = m_Saved = 0;
        Restore();
    }

    void AnimationControllerDocument::Restore()
    {
        m_Data = m_History[m_Index];
        m_Status.clear();
        m_SelectedState = m_SelectedTransition = -1;
        m_LinkFrom = -2;
        m_Layer = std::min(m_Layer, m_Data.Layers.size() - 1);
        m_SelectLayer = true;
    }

    void AnimationControllerDocument::Undo()
    {
        Finish();
        if (CanUndo())
        {
            --m_Index;
            Restore();
        }
    }

    void AnimationControllerDocument::Redo()
    {
        Finish();
        if (CanRedo())
        {
            ++m_Index;
            Restore();
        }
    }

    static bool ReferencesController(Entity entity, AssetID id)
    {
        if (!entity || !id.IsValid() || !entity.HasComponent<AnimatorComponent>())
            return false;
        const auto& a = entity.GetComponent<AnimatorComponent>();
        return !a.InlineController && a.Controller == id;
    }

    std::vector<Entity> AnimationControllerDocument::Characters() const
    {
        std::vector<Entity> result;
        Scene* scene = m_Editor.ActiveScene ? m_Editor.ActiveScene() : nullptr;
        if (!scene || !m_Editor.Published)
            return result;
        const auto id = m_Editor.Published(m_File);
        auto stack = scene->GetRootEntities();
        while (!stack.empty())
        {
            Entity e = stack.back();
            stack.pop_back();
            if (ReferencesController(e, id))
                result.push_back(e);
            const auto children = scene->GetChildren(e);
            stack.insert(stack.end(), children.begin(), children.end());
        }
        return result;
    }

    Entity AnimationControllerDocument::DebugCharacter() const
    {
        Scene* scene = m_Editor.ActiveScene ? m_Editor.ActiveScene() : nullptr;
        if (!scene || !m_Editor.Published)
            return {};
        Entity e = m_Debug ? scene->GetEntityByUUID(*m_Debug) : m_Editor.Selection ? m_Editor.Selection() : Entity {};
        return ReferencesController(e, m_Editor.Published(m_File)) ? e : Entity {};
    }

    int AnimationControllerDocument::Playing(size_t layer) const
    {
        if (Entity e = DebugCharacter())
            if (const auto& player = e.GetComponent<AnimatorComponent>().Player)
                if (layer < player->GetLayers().size())
                    return int(player->GetLayers()[layer].State);
        return -1;
    }

    void AnimationControllerDocument::DrawToolbarExtras()
    {
        const auto last = [] { return ImGui::GetCurrentContext()->LastItemData.Rect; };
        m_Boxes.DebugCombo = m_Boxes.DebugLabel = m_Boxes.Separator = {};
        if (!IsLoaded())
        {
            // A file that cannot be read: why (nothing else of the document is there to show).
            ImGui::AlignTextToFramePadding();
            m_Boxes.StatusColor = EditorTheme::Colors().Danger;
            ImGui::TextColored(m_Boxes.StatusColor, "%s", m_Status.c_str());
            m_Boxes.StatusText = last();
            return;
        }
        // After the editor's Save, Revert, Undo, Redo and Find: the character to debug and the status line.
        ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical);
        m_Boxes.Separator = last();
        ImGui::SameLine(0.0f, EditorTheme::Px(12.0f));
        Entity current = DebugCharacter();
        // The toolbar's framed buttons already set this line's text baseline.
        ImGui::TextUnformatted("Debug");
        m_Boxes.DebugLabel = last();
        ImGui::SameLine();
        ImGui::SetNextItemWidth(EditorTheme::Px(155.0f));
        if (ImGui::BeginCombo("##debug", current ? EntityLabel(current).c_str() : "None"))
        {
            m_Boxes.Characters.clear();
            if (ImGui::Selectable("None", !current))
                Debug(0);
            m_Boxes.DebugNone = last();
            for (Entity e : Characters())
            {
                ImGui::PushID(std::to_string(uint64_t(e.GetUUID())).c_str());
                if (ImGui::Selectable(EntityLabel(e).c_str(), e == current))
                    Debug(e.GetUUID());
                m_Boxes.Characters.emplace_back(e.GetUUID(), last());
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        m_Boxes.DebugCombo = last();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Highlights the playing state of a character whose Animator uses this controller");
        // Status: a failure or an invalid controller in the danger colour, anything else dimmed.
        auto valid = ValidateAnimationController(m_Data);
        const auto* error = std::get_if<AssetError>(&valid);
        const bool failed = !m_Status.empty() ? m_StatusError : error != nullptr;
        ImGui::SameLine();
        ImGui::TextDisabled("|");
        ImGui::SameLine();
        m_Boxes.StatusColor = failed ? EditorTheme::Colors().Danger : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
        ImGui::TextColored(m_Boxes.StatusColor, "%s",
                           !m_Status.empty() ? m_Status.c_str() : error ? error->Message.c_str() : "Valid");
        m_Boxes.StatusText = last();
    }

    void AnimationControllerDocument::DrawPanel(const std::string& panel)
    {
        if (!IsLoaded())
            return; // The toolbar says why the file cannot be read.
        auto& io = ImGui::GetIO();
        const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        const bool typing = focused && io.WantTextInput && io.KeyCtrl;
        // Take undo before InputText can apply its local undo buffer.
        if (typing && (ImGui::IsKeyPressed(ImGuiKey_Z, false) || ImGui::IsKeyPressed(ImGuiKey_Y, false)))
        {
            ImGui::ClearActiveID();
            ImGui::GetCurrentContext()->InputTextDeactivatedState.ID = 0;
            if (io.KeyShift || ImGui::IsKeyPressed(ImGuiKey_Y, false))
                Redo();
            else
                Undo();
        }
        Update();
        // A slider can change on the very press that takes focus from a text field.
        // Retain that field's last value before drawing the second control.
        std::optional<AnimationControllerData> previous;
        if (m_Holder && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            previous = m_Data;
        ImGui::PushItemFlag(ImGuiItemFlags_LiveEditOnInputScalar, true);
        bool changed = false;
        if (panel == Graph)
        {
            DrawLayers(m_Data);
            changed = m_Layer < m_Data.Layers.size() ? DrawGraph(m_Data, m_Layer) : DrawExpressions(m_Data);
        }
        else if (panel == Parameters)
            changed = DrawParameters(m_Data);
        else if (panel == Details)
        {
            if (m_Layer < m_Data.Layers.size())
                changed = DrawSelection(m_Data, m_Layer);
            if (Entity e = DebugCharacter())
                if (auto player = e.GetComponent<AnimatorComponent>().Player)
                    if (PropertyGrid::BeginGroup("Live parameters"))
                    {
                        for (const auto& p : m_Data.Parameters)
                            if (auto value = player->GetParameter(p.Name))
                            {
                                const bool flag = p.Type == AnimationParameterType::Bool || p.Type == AnimationParameterType::Trigger;
                                char       text[64];
                                std::snprintf(text, sizeof(text), p.Type == AnimationParameterType::Int ? "%.0f" : "%.3f", *value);
                                PropertyGrid::Text(p.Name.c_str(), flag ? (*value != 0 ? "On" : "Off") : text);
                            }
                        PropertyGrid::EndGroup();
                    }
        }
        ImGui::PopItemFlag();
        if (m_Holder && focused && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        {
            m_Data = m_History[m_Index];
            m_Holder = 0;
            ImGui::ClearActiveID();
            ImGui::GetCurrentContext()->InputTextDeactivatedState.ID = 0;
        }
        else if (changed)
        {
            if (previous && ImGui::GetActiveID() && m_Holder != ImGui::GetActiveID())
            {
                std::swap(*previous, m_Data);
                Commit();
                std::swap(*previous, m_Data);
            }
            m_Status.clear();
            m_Holder = ImGui::GetActiveID();
            if (!m_Holder)
                Commit();
        }
        if (typing && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_S, false))
            Save();
    }

    void AnimationControllerDocument::DrawLayers(AnimationControllerData& controller)
    {
        if (ImGui::BeginTabBar("##layers"))
        {
            const size_t requested = m_SelectLayer ? m_Layer : size_t(-1);
            m_SelectLayer = false;
            for (size_t i = 0; i < controller.Layers.size(); ++i)
                if (ImGui::BeginTabItem(((controller.Layers[i].Slot.empty() ? "" : ICON_FA_BOLT " ") +
                                         controller.Layers[i].Name + "###layer" + std::to_string(i))
                                            .c_str(), nullptr, requested == i ? ImGuiTabItemFlags_SetSelected : 0))
                {
                    if (requested == size_t(-1) && m_Layer != i)
                    {
                        m_SelectedState = m_SelectedTransition = -1;
                        m_LinkFrom = -2;
                        m_Layer = i;
                    }
                    ImGui::EndTabItem();
                }
            if (ImGui::TabItemButton(ICON_FA_PLUS "##addlayer", ImGuiTabItemFlags_Trailing))
            {
                controller.Layers.push_back({"Layer" + std::to_string(controller.Layers.size())});
                m_Layer = controller.Layers.size() - 1;
                m_SelectLayer = true;
                m_SelectedState = m_SelectedTransition = -1;
                m_LinkFrom = -2;
                Commit();
            }
            m_Boxes.AddLayer = ImGui::GetCurrentContext()->LastItemData.Rect;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Add a layer");
            if (ImGui::BeginTabItem(ICON_FA_FACE_SMILE " Expressions"))
            {
                m_SelectedState = m_SelectedTransition = -1;
                m_LinkFrom = -2;
                if (!m_SelectLayer && requested == size_t(-1))
                    m_Layer = controller.Layers.size();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }

    bool AnimationControllerDocument::DrawGraph(AnimationControllerData& controller, size_t layerIndex)
    {
        auto&          layer  = controller.Layers[layerIndex];
        const ImVec2   origin = ImGui::GetCursorScreenPos(), size = ImGui::GetContentRegionAvail();
        const ImGuiIO& io     = ImGui::GetIO();
        ImGui::InvisibleButton("##canvas", {std::max(size.x, 1.0f), std::max(size.y, 1.0f)},
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                                   ImGuiButtonFlags_MouseButtonMiddle);
        m_Boxes.Canvas = ImGui::GetCurrentContext()->LastItemData.Rect;
        if (!io.WantTextInput && ImGui::IsWindowFocused() && ImGui::IsKeyPressed(ImGuiKey_Delete, false) &&
            (m_SelectedState >= 0 || m_SelectedTransition >= 0))
        {
            Finish();
            DeleteSelection(layer);
            m_LinkFrom = -2;
            return true;
        }
        const bool hovered = ImGui::IsItemHovered();
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
            m_Pan = Add(m_Pan, io.MouseDelta);
        const auto toScreen = [&](ImVec2 p) { return ImVec2(origin.x + m_Pan.x + p.x, origin.y + m_Pan.y + p.y); };
        ImDrawList* draw    = ImGui::GetWindowDrawList();
        draw->PushClipRect(origin, Add(origin, size), true);
        draw->AddRectFilled(origin, Add(origin, size), IM_COL32(24, 25, 28, 255));
        for (float x = std::fmod(m_Pan.x, 32.0f); x < size.x; x += 32.0f)
            draw->AddLine({origin.x + x, origin.y}, {origin.x + x, origin.y + size.y}, IM_COL32(38, 40, 44, 255));
        for (float y = std::fmod(m_Pan.y, 32.0f); y < size.y; y += 32.0f)
            draw->AddLine({origin.x, origin.y + y}, {origin.x + size.x, origin.y + y}, IM_COL32(38, 40, 44, 255));

        bool changed = false;
        // The live state, when the animator is running or previewing.
        const int playing = Playing(layerIndex);
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            m_SelectedState = m_SelectedTransition = -1;
        const auto position = [&](int32_t state) {
            return state < 0 ? AnyStatePosition : NodePosition(layer, size_t(state));
        };

        // Transitions: arrows from source to target (offset sideways when both directions exist).
        for (size_t i = 0; i < layer.Transitions.size(); ++i)
        {
            const auto& t = layer.Transitions[i];
            if (t.Target >= layer.States.size())
                continue;
            ImVec2      a = toScreen(Center(position(t.Source))), b = toScreen(Center(position(int32_t(t.Target))));
            const float dx = b.x - a.x, dy = b.y - a.y, length = std::max(std::sqrt(dx * dx + dy * dy), 1.0f);
            const ImVec2 normal {-dy / length * 6.0f, dx / length * 6.0f};
            a                   = Add(a, normal);
            b                   = Add(b, normal);
            const ImVec2 from   = Edge(a, b), to = Edge(b, a);
            const bool   chosen = int(i) == m_SelectedTransition;
            const ImU32  color  = chosen ? IM_COL32(255, 200, 80, 255) : IM_COL32(170, 180, 200, 200);
            draw->AddLine(from, to, color, chosen ? 3.0f : 1.8f);
            const ImVec2 mid {(from.x + to.x) * 0.5f, (from.y + to.y) * 0.5f};
            const ImVec2 dir {dx / length, dy / length};
            draw->AddTriangleFilled(Add(mid, {dir.x * 7, dir.y * 7}), Add(mid, {-dir.x * 5 + dir.y * 5, -dir.y * 5 - dir.x * 5}),
                                    Add(mid, {-dir.x * 5 - dir.y * 5, -dir.y * 5 + dir.x * 5}), color);
            // Clicking near the arrow head selects the transition.
            if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            {
                const float hx = io.MousePos.x - mid.x, hy = io.MousePos.y - mid.y;
                if (hx * hx + hy * hy < 100.0f)
                    m_SelectedTransition = int(i), m_SelectedState = -1;
            }
        }

        // Nodes: Any State, then the layer's states.
        ImFont* font = ImGui::GetFont();
        for (int32_t s = -1; s < int32_t(layer.States.size()); ++s)
        {
            const ImVec2 topLeft      = toScreen(position(s));
            const ImVec2 bottomRight      = Add(topLeft, {NodeWidth, NodeHeight});
            const bool   over     = hovered && ImGui::IsMouseHoveringRect(topLeft, bottomRight);
            const bool   entry    = s >= 0 && uint32_t(s) == layer.EntryState;
            const bool   selected = s == m_SelectedState && m_SelectedTransition < 0;
            const ImU32  fill     = s < 0             ? IM_COL32(60, 90, 80, 240) :
                                    s == playing      ? IM_COL32(150, 95, 30, 245) :
                                    entry             ? IM_COL32(50, 80, 60, 240) :
                                                        IM_COL32(48, 56, 72, 240);
            draw->AddRectFilled(topLeft, bottomRight, fill, 6.0f);
            draw->AddRect(topLeft, bottomRight, selected ? IM_COL32(255, 200, 80, 255) : IM_COL32(110, 120, 140, 255), 6.0f, 0,
                          selected ? 2.5f : 1.0f);
            const std::string name = s < 0 ? "Any State" : layer.States[s].Name;
            draw->AddText(font, ImGui::GetFontSize(), {topLeft.x + 8, topLeft.y + 6}, IM_COL32(240, 240, 240, 255), name.c_str());
            if (s >= 0)
                draw->AddText(font, ImGui::GetFontSize() * 0.85f, {topLeft.x + 8, topLeft.y + 24}, IM_COL32(170, 175, 185, 255),
                              entry ? "entry" : s == playing ? "playing" : "");
            if (!over)
                continue;
            // Shift-drag links two nodes.
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            {
                if (io.KeyShift)
                    m_LinkFrom = s;
                else
                    m_SelectedState = s, m_SelectedTransition = -1;
            }
            if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) && m_LinkFrom != -2 && s >= 0 && s != m_LinkFrom)
            {
                layer.Transitions.push_back({m_LinkFrom, uint32_t(s)});
                m_SelectedTransition = int(layer.Transitions.size() - 1);
                m_SelectedState      = -1;
                changed              = true;
            }
        }
        // A link being dragged.
        if (m_LinkFrom != -2)
        {
            draw->AddLine(toScreen(Center(position(m_LinkFrom))), io.MousePos, IM_COL32(255, 200, 80, 200), 2.0f);
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
                m_LinkFrom = -2;
        }
        // Dragging a selected node keeps moving it even when the cursor outruns it.
        if (m_SelectedState >= 0 && m_SelectedTransition < 0 && ImGui::IsItemActive() && m_LinkFrom == -2 &&
            ImGui::IsMouseDragging(ImGuiMouseButton_Left) && (io.MouseDelta.x || io.MouseDelta.y))
        {
            MoveNode(layer, size_t(m_SelectedState), io.MouseDelta);
            changed = true;
        }
        draw->PopClipRect();

        // Right-click: add a state where clicked.
        if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && !ImGui::IsMouseDragging(ImGuiMouseButton_Right))
            ImGui::OpenPopup("##graphmenu");
        if (ImGui::BeginPopup("##graphmenu"))
        {
            // Read before a MenuItem: choosing one closes the popup, and the position goes with it.
            const ImVec2 opened = ImGui::GetMousePosOnOpeningCurrentPopup();
            if (ImGui::MenuItem(ICON_FA_PLUS "  Add state"))
            {
                controller.Motions.push_back({});
                layer.States.push_back({"State" + std::to_string(layer.States.size()), uint32_t(controller.Motions.size() - 1)});
                layer.States.back().EditorPosition =
                    glm::vec2(opened.x - origin.x - m_Pan.x, opened.y - origin.y - m_Pan.y);
                m_SelectedState = int(layer.States.size() - 1), m_SelectedTransition = -1;
                changed         = true;
            }
            m_Boxes.AddState = ImGui::GetCurrentContext()->LastItemData.Rect;
            if (ImGui::MenuItem(ICON_FA_PLUS "  Add blend tree state"))
            {
                AnimationMotion tree;
                tree.Type = AnimationMotionType::Blend1D;
                controller.Motions.push_back(tree);
                layer.States.push_back({"Blend" + std::to_string(layer.States.size()), uint32_t(controller.Motions.size() - 1)});
                m_SelectedState = int(layer.States.size() - 1), m_SelectedTransition = -1;
                changed         = true;
            }
            ImGui::EndPopup();
        }
        ImGui::SetCursorScreenPos({origin.x + 8, origin.y + size.y - 24});
        ImGui::TextDisabled("Right-click: add state   Shift-drag between states: transition   Middle-drag: pan");
        return changed;
    }

    // The codec validates even unreachable trees. Remove the deleted roots and their children,
    // preserving references from other states, other trees and unrelated unused motions.
    static void RemoveOrphanMotions(AnimationControllerData& data, std::vector<uint32_t> roots)
    {
        std::vector<size_t> references(data.Motions.size());
        for (const auto& layer : data.Layers)
            for (const auto& state : layer.States)
                ++references[state.Motion];
        for (const auto& motion : data.Motions)
            for (const auto& child : motion.Children)
                if (child.Motion < references.size())
                    ++references[child.Motion];
        std::vector<bool> removed(references.size());
        while (!roots.empty())
        {
            const auto index = roots.back();
            roots.pop_back();
            if (index >= references.size() || removed[index] || references[index])
                continue;
            removed[index] = true;
            for (const auto& child : data.Motions[index].Children)
                if (child.Motion < references.size() && !--references[child.Motion])
                    roots.push_back(child.Motion);
        }
        std::vector<uint32_t> remap(references.size());
        uint32_t count = 0;
        for (size_t i = 0; i < data.Motions.size(); ++i)
            if (!removed[i])
            {
                if (count != i)
                    data.Motions[count] = std::move(data.Motions[i]);
                remap[i] = count++;
            }
        data.Motions.resize(count);
        for (auto& layer : data.Layers)
            for (auto& state : layer.States)
                state.Motion = remap[state.Motion];
        for (auto& motion : data.Motions)
            for (auto& child : motion.Children)
                if (child.Motion < remap.size())
                    child.Motion = remap[child.Motion];
    }

    bool AnimationControllerDocument::DrawSelection(AnimationControllerData& controller, size_t layerIndex)
    {
        auto& layer   = controller.Layers[layerIndex];
        bool  changed = false;
        if (m_SelectedTransition >= 0 && size_t(m_SelectedTransition) < layer.Transitions.size())
        {
            auto& t = layer.Transitions[m_SelectedTransition];
            ImGui::Text("%s  " ICON_FA_ARROW_RIGHT "  %s", t.Source < 0 ? "Any State" : layer.States[t.Source].Name.c_str(),
                        layer.States[t.Target].Name.c_str());
            if (PropertyGrid::BeginGroup("Transition"))
            {
                float duration = float(t.Duration);
                if (PropertyGrid::Float("Fade", duration, 0.01f, 0.0f, 10.0f, "%.2f s"))
                    t.Duration = duration, changed = true;
                bool exit = t.ExitTime.has_value();
                if (PropertyGrid::Checkbox("Exit time", exit))
                    t.ExitTime = exit ? std::optional<double>(1.0) : std::nullopt, changed = true;
                if (t.ExitTime)
                {
                    float at = float(*t.ExitTime);
                    if (PropertyGrid::Float("At", at, 0.01f, 0.0f, 10.0f, "%.2f"))
                        t.ExitTime = at, changed = true;
                }
                const char* interruptions[] = {"None", "Source", "Destination", "Both"};
                int         interruption    = int(t.Interruption);
                if (PropertyGrid::Combo("Interruption", interruptions, 4, interruption))
                    t.Interruption = AnimationInterruption(interruption), changed = true;
                PropertyGrid::EndGroup();
            }
            if (PropertyGrid::BeginGroup("Conditions"))
            {
                PropertyGrid::BeginFree();
                const char* ops[] = {">", "<", "==", "!=", "If", "If not"};
                for (size_t k = 0; k < t.Conditions.size(); ++k)
                {
                    auto& c = t.Conditions[k];
                    ImGui::PushID(int(k));
                    ImGui::SetNextItemWidth(110);
                    if (ImGui::BeginCombo("##param", c.Parameter.c_str()))
                    {
                        for (const auto& p : controller.Parameters)
                            if (ImGui::Selectable(p.Name.c_str(), p.Name == c.Parameter))
                                c.Parameter = p.Name, changed = true;
                        ImGui::EndCombo();
                    }
                    ImGui::SameLine();
                    int op = int(c.Op);
                    ImGui::SetNextItemWidth(60);
                    if (ImGui::Combo("##op", &op, ops, 6))
                        c.Op = AnimationConditionOp(op), changed = true;
                    if (c.Op != AnimationConditionOp::If && c.Op != AnimationConditionOp::IfNot)
                    {
                        ImGui::SameLine();
                        float value = float(c.Value);
                        ImGui::SetNextItemWidth(60);
                        if (ImGui::DragFloat("##value", &value, 0.01f))
                            c.Value = value, changed = true;
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton(ICON_FA_TRASH))
                        t.Conditions.erase(t.Conditions.begin() + long(k)), --k, changed = true;
                    m_Boxes.RemoveCondition = ImGui::GetCurrentContext()->LastItemData.Rect;
                    ImGui::PopID();
                }
                if (ImGui::SmallButton(ICON_FA_PLUS " Condition"))
                    t.Conditions.push_back({controller.Parameters.empty() ? "" : controller.Parameters.front().Name}),
                        changed = true;
                m_Boxes.AddCondition = ImGui::GetCurrentContext()->LastItemData.Rect;
                PropertyGrid::EndFree();
                PropertyGrid::EndGroup();
            }
            ImGui::Separator();
            if (ImGui::Button(ICON_FA_TRASH "  Delete transition"))
            {
                DeleteSelection(layer);
                changed              = true;
            }
            return changed;
        }
        if (m_SelectedState < 0 || size_t(m_SelectedState) >= layer.States.size())
            return DrawLayerSettings(controller, layerIndex);
        auto& state = layer.States[m_SelectedState];
        if (PropertyGrid::BeginGroup("State"))
        {
            PropertyGrid::Row("Name");
            changed |= InputName("##name", state.Name);
            float speed = float(state.Speed);
            if (PropertyGrid::Float("Speed", speed, 0.01f, -10.0f, 10.0f))
                state.Speed = speed, changed = true;
            changed |= PropertyGrid::Checkbox("Loop", state.Loop);
            PropertyGrid::EndGroup();
        }
        if (layer.EntryState != uint32_t(m_SelectedState) && ImGui::Button("Make entry state"))
            layer.EntryState = uint32_t(m_SelectedState), changed = true;
        if (state.Motion >= controller.Motions.size())
            return changed;
        std::vector<uint32_t> removedChildren;
        if (PropertyGrid::BeginGroup("Motion"))
        {
            auto& motion = controller.Motions[state.Motion];
            const char* types[] = {"Clip", "1D blend tree", "2D blend tree"};
            if (PropertyGrid::Row("Type") && ImGui::BeginCombo("##motiontype", types[int(motion.Type)]))
            {
                for (int type = 0; type < 3; ++type)
                {
                    const bool selected = type == int(motion.Type);
                    if (ImGui::Selectable(types[type], selected) && !selected)
                    {
                        motion.Type = AnimationMotionType(type);
                        if (motion.Type == AnimationMotionType::Clip)
                        {
                            for (const auto& child : motion.Children)
                                removedChildren.push_back(child.Motion);
                            motion.Children.clear();
                        }
                        changed = true;
                    }
                    if (type == 0)
                        m_Boxes.ToClip = ImGui::GetCurrentContext()->LastItemData.Rect;
                }
                ImGui::EndCombo();
            }
            m_Boxes.MotionType = ImGui::GetCurrentContext()->LastItemData.Rect;
            if (motion.Type == AnimationMotionType::Clip)
                changed |= ClipCombo("##clip", "Clip", motion);
            else
            {
                // Blend tree: parameters and children (each child is its own clip motion).
                const auto parameterCombo = [&](const char* label, std::string& name) {
                    bool picked = false;
                    ImGui::PushID(label);
                    if (PropertyGrid::Row(label) && ImGui::BeginCombo("##parameter", name.empty() ? "(parameter)" : name.c_str()))
                    {
                        for (const auto& p : controller.Parameters)
                            if (p.Type == AnimationParameterType::Float && ImGui::Selectable(p.Name.c_str(), p.Name == name))
                                name = p.Name, picked = true;
                        ImGui::EndCombo();
                    }
                    ImGui::PopID();
                    return picked;
                };
                const bool planar = motion.Type == AnimationMotionType::Blend2D;
                changed |= parameterCombo(planar ? "Parameter X" : "Parameter", motion.ParameterX);
                if (planar)
                    changed |= parameterCombo("Parameter Y", motion.ParameterY);
                for (size_t c = 0; c < motion.Children.size(); ++c)
                {
                    auto& child = motion.Children[c];
                    ImGui::PushID(int(c));
                    if (child.Motion < controller.Motions.size())
                        changed |= ClipCombo(
                            "##childclip", ("Clip " + std::to_string(c + 1)).c_str(), controller.Motions[child.Motion]);
                    PropertyGrid::Row(planar ? "Position" : "Threshold",
                                      planar ? "Where the parameters play only this clip" :
                                               "Parameter value that plays only this clip");
                    const float remove = ImGui::GetFrameHeight();
                    ImGui::SetNextItemWidth(-(remove + ImGui::GetStyle().ItemSpacing.x));
                    changed |= planar ? ImGui::DragFloat2("##position", &child.Position.x, 0.01f) :
                                        ImGui::DragFloat("##threshold", &child.Threshold, 0.01f);
                    ImGui::SameLine();
                    if (ImGui::Button(ICON_FA_TRASH, {remove, remove}))
                    {
                        removedChildren.push_back(child.Motion);
                        motion.Children.erase(motion.Children.begin() + long(c)), --c, changed = true;
                    }
                    m_Boxes.RemoveMotion = ImGui::GetCurrentContext()->LastItemData.Rect;
                    ImGui::PopID();
                }
                PropertyGrid::BeginFree();
                if (ImGui::Button(ICON_FA_PLUS "  Motion", {-FLT_MIN, 0}))
                {
                    controller.Motions.push_back({});
                    // `motion` may have moved with the vector; reach it again by index.
                    auto& tree = controller.Motions[state.Motion];
                    tree.Children.push_back({uint32_t(controller.Motions.size() - 1),
                                             tree.Children.empty() ? 0.0f : tree.Children.back().Threshold + 1.0f});
                    changed = true;
                }
                m_Boxes.AddMotion = ImGui::GetCurrentContext()->LastItemData.Rect;
                PropertyGrid::EndFree();
            }
            PropertyGrid::EndGroup();
        }
        if (!removedChildren.empty())
            RemoveOrphanMotions(controller, std::move(removedChildren));
        ImGui::Separator();
        if (ImGui::Button(ICON_FA_TRASH "  Delete state"))
        {
            DeleteSelection(layer);
            changed = true;
        }
        return changed;
    }

    void AnimationControllerDocument::DeleteSelection(AnimationLayer& layer)
    {
        if (m_SelectedTransition >= 0)
        {
            layer.Transitions.erase(layer.Transitions.begin() + m_SelectedTransition);
            m_SelectedTransition = -1;
        }
        else if (m_SelectedState >= 0)
        {
            const auto removed = int32_t(m_SelectedState);
            const auto motion = layer.States[removed].Motion;
            layer.States.erase(layer.States.begin() + removed);
            RemoveOrphanMotions(m_Data, {motion});
            for (auto it = layer.Transitions.begin(); it != layer.Transitions.end();)
                it = (it->Source == removed || int32_t(it->Target) == removed) ? layer.Transitions.erase(it) : std::next(it);
            for (auto& t : layer.Transitions)
            {
                if (t.Source > removed)
                    --t.Source;
                if (int32_t(t.Target) > removed)
                    --t.Target;
            }
            if (layer.EntryState > uint32_t(removed))
                --layer.EntryState;
            else if (layer.EntryState >= layer.States.size())
                layer.EntryState = layer.States.empty() ? 0 : uint32_t(layer.States.size() - 1);
            m_SelectedState = -1;
        }
    }

    bool AnimationControllerDocument::DrawLayerSettings(AnimationControllerData& controller, size_t layerIndex)
    {
        auto&               layer    = controller.Layers[layerIndex];
        bool                changed  = false;
        Entity root = DebugCharacter();
        const auto* skeleton = root ? root.GetComponent<AnimatorComponent>().SkeletonSource.get() : nullptr;
        auto joint = [&](const char* label, std::string& name) {
            if (skeleton)
                return ComponentEditors::JointCombo(label, name, &skeleton->GetData());
            return PropertyGrid::Row(label) && InputName((std::string("##") + label).c_str(), name);
        };
        ImGui::TextDisabled("Select a state or a transition to edit it.");
        if (PropertyGrid::BeginGroup("Layer"))
        {
            if (PropertyGrid::Row("Name"))
                changed |= InputName("##layername", layer.Name);
            // A slot plays one-shot actions over this layer's state machine (unique per controller).
            if (PropertyGrid::Row("Slot", "Actions name this slot to play over the layer; empty: none"))
                changed |= InputName("##slot", layer.Slot);
            changed |= PropertyGrid::Float("Weight", layer.Weight, 0.01f, 0.0f, 1.0f);
            const char* modes[] = {"Override", "Additive"};
            int         mode    = int(layer.Mode);
            if (PropertyGrid::Combo("Mode", modes, 2, mode))
                layer.Mode = AnimationLayerMode(mode), changed = true;
            if (layerIndex > 0)
            {
                PropertyGrid::BeginFree();
                if (ImGui::Button(ICON_FA_TRASH "  Remove layer", {-FLT_MIN, 0}))
                {
                    std::vector<uint32_t> roots;
                    for (const auto& state : layer.States)
                        roots.push_back(state.Motion);
                    controller.Layers.erase(controller.Layers.begin() + long(layerIndex));
                    RemoveOrphanMotions(controller, std::move(roots));
                    m_Layer = layerIndex - 1;
                    m_SelectLayer = true;
                    PropertyGrid::EndFree();
                    PropertyGrid::EndGroup();
                    return true;
                }
                m_Boxes.RemoveLayer = ImGui::GetCurrentContext()->LastItemData.Rect;
                PropertyGrid::EndFree();
            }
            PropertyGrid::EndGroup();
        }
        // Joints the layer affects; empty: every joint and shape key.
        if (PropertyGrid::BeginGroup(
                ("Mask (" + std::to_string(layer.Mask.size()) + ")").c_str(), nullptr, nullptr, !layer.Mask.empty()))
        {
            for (size_t i = 0; i < layer.Mask.size(); ++i)
            {
                auto& m = layer.Mask[i];
                ImGui::PushID(int(i));
                changed |= joint("Joint", m.Joint);
                changed |= PropertyGrid::Float("Weight", m.Weight, 0.01f, 0.0f, 1.0f);
                changed |= PropertyGrid::Checkbox("With children", m.IncludeChildren);
                PropertyGrid::BeginFree();
                if (ImGui::SmallButton(ICON_FA_TRASH " Remove joint"))
                    layer.Mask.erase(layer.Mask.begin() + long(i)), --i, changed = true;
                PropertyGrid::EndFree();
                ImGui::PopID();
            }
            PropertyGrid::BeginFree();
            if (layer.Mask.empty())
                ImGui::TextDisabled("Empty: the layer affects every joint and shape key.");
            if (ImGui::Button(ICON_FA_PLUS "  Joint", {-FLT_MIN, 0}))
                layer.Mask.push_back({}), changed = true;
            PropertyGrid::EndFree();
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Root motion"))
        {
            changed |= joint("Root joint", controller.RootMotionJoint);
            changed |= PropertyGrid::Checkbox("Planar (XZ + yaw)", controller.RootMotionPlanar);
            changed |= PropertyGrid::Checkbox("Keep initial offset", controller.RootMotionKeepInitialOffset);
            PropertyGrid::EndGroup();
        }
        return changed;
    }

    bool AnimationControllerDocument::DrawParameters(AnimationControllerData& controller)
    {
        bool changed = false;
        // The controller's parameters (shared by every layer) and their defaults.
        if (PropertyGrid::BeginGroup(("Parameters (" + std::to_string(controller.Parameters.size()) + ")").c_str()))
        {
            const char* types[] = {"Float", "Int", "Bool", "Trigger"};
            PropertyGrid::BeginFree();
            for (size_t i = 0; i < controller.Parameters.size(); ++i)
            {
                if (i != 0)
                    ImGui::Separator();
                auto& p = controller.Parameters[i];
                ImGui::PushID(int(i));
                const float spacing = ImGui::GetStyle().ItemSpacing.x, remove = ImGui::GetFrameHeight();
                const float avail = ImGui::GetContentRegionAvail().x - remove - 3 * spacing;
                ImGui::SetNextItemWidth(avail * 0.45f);
                changed |= InputName("##name", p.Name);
                ImGui::SameLine();
                int type = int(p.Type);
                ImGui::SetNextItemWidth(avail * 0.3f);
                if (ImGui::Combo("##type", &type, types, 4))
                {
                    p.Type = AnimationParameterType(type), changed = true;
                    // The value stays one the new type can hold.
                    p.Default = p.Type == AnimationParameterType::Int     ? std::round(p.Default) :
                                p.Type == AnimationParameterType::Bool    ? double(p.Default != 0) :
                                p.Type == AnimationParameterType::Trigger ? 0.0 :
                                                                            p.Default;
                }
                ImGui::SameLine();
                const float column = ImGui::GetCursorPosX();
                ImGui::SetNextItemWidth(avail * 0.25f);
                switch (p.Type)
                {
                    case AnimationParameterType::Float: {
                        float value = float(p.Default);
                        if (ImGui::DragFloat("##default", &value, 0.01f))
                            p.Default = value, changed = true;
                        break;
                    }
                    case AnimationParameterType::Int: {
                        int value = int(std::lround(p.Default));
                        if (ImGui::DragInt("##default", &value, 0.1f))
                            p.Default = value, changed = true;
                        break;
                    }
                    case AnimationParameterType::Bool: {
                        bool value = p.Default != 0;
                        if (ImGui::Checkbox("##default", &value))
                            p.Default = value, changed = true;
                        break;
                    }
                    case AnimationParameterType::Trigger: // Never set at the start.
                        ImGui::Dummy({avail * 0.25f, ImGui::GetFrameHeight()});
                        break;
                }
                m_Boxes.DefaultValue = ImGui::GetCurrentContext()->LastItemData.Rect;
                if (p.Type != AnimationParameterType::Trigger && ImGui::IsItemHovered())
                    ImGui::SetTooltip("Default value");
                ImGui::SameLine(column + avail * 0.25f + spacing);
                if (ImGui::Button(ICON_FA_TRASH, {remove, remove}))
                    controller.Parameters.erase(controller.Parameters.begin() + long(i)), --i, changed = true;
                m_Boxes.RemoveParameter = ImGui::GetCurrentContext()->LastItemData.Rect;
                ImGui::PopID();
            }
            if (ImGui::Button(ICON_FA_PLUS "  Parameter", {-FLT_MIN, 0}))
                controller.Parameters.push_back(
                    {"Param" + std::to_string(controller.Parameters.size()), AnimationParameterType::Float, 0}),
                    changed = true;
            m_Boxes.AddParameter = ImGui::GetCurrentContext()->LastItemData.Rect;
            PropertyGrid::EndFree();
            PropertyGrid::EndGroup();
        }
        return changed;
    }

    bool AnimationControllerDocument::DrawExpressions(AnimationControllerData& controller)
    {
        Entity root = DebugCharacter();
        auto player = root ? root.GetComponent<AnimatorComponent>().Player : nullptr;
        bool changed = false;
        const auto* keys = player ? &player->GetShapeKeys() : nullptr;
        if (!keys || keys->empty())
            ImGui::TextDisabled("This model has no shape keys (or the animator is not prepared yet).");
        for (size_t e = 0; e < controller.Expressions.size(); ++e)
        {
            auto& preset = controller.Expressions[e];
            ImGui::PushID(int(e));
            if (CaptureControls::Items)
                CaptureControls::Record(preset.Name.c_str(), ImGui::GetID("##preset"));
            const bool open = ImGui::TreeNodeEx("##preset", ImGuiTreeNodeFlags_DefaultOpen, "%s", preset.Name.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton(ICON_FA_TRASH))
            {
                controller.Expressions.erase(controller.Expressions.begin() + long(e));
                changed = true;
                if (open)
                    ImGui::TreePop();
                ImGui::PopID();
                break;
            }
            if (open)
            {
                ImGui::SetNextItemWidth(200);
                changed |= InputName("##presetname", preset.Name);
                for (size_t w = 0; w < preset.Weights.size(); ++w)
                {
                    auto& weight = preset.Weights[w];
                    ImGui::PushID(int(w));
                    ImGui::SetNextItemWidth(160);
                    if (!keys || keys->empty())
                        changed |= InputName("##key", weight.Name);
                    else if (ImGui::BeginCombo("##key", weight.Name.c_str()))
                    {
                        if (keys)
                            for (const auto& key : *keys)
                                if (ImGui::Selectable(key.Name.c_str(), key.Name == weight.Name))
                                    weight.Name = key.Name, changed = true;
                        ImGui::EndCombo();
                    }
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(120);
                    changed |= ImGui::SliderFloat("##w", &weight.Weight, 0.0f, 1.0f);
                    ImGui::SameLine();
                    if (ImGui::SmallButton(ICON_FA_TRASH))
                        preset.Weights.erase(preset.Weights.begin() + long(w)), --w, changed = true;
                    ImGui::PopID();
                }
                if (ImGui::SmallButton(ICON_FA_PLUS " Shape key"))
                    preset.Weights.push_back({keys && !keys->empty() ? keys->front().Name : "", 1.0f}), changed = true;
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        if (ImGui::Button(ICON_FA_PLUS "  Expression"))
            controller.Expressions.push_back({"Expression" + std::to_string(controller.Expressions.size())}), changed = true;
        return changed;
    }
} // namespace Kans
