#include "HierarchyPanel.h"
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cctype>
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Scene/Components/Components.h"
#include "Kans3D/Scene/SceneClipboard.h"
#include "../../Debug/CaptureControls.h"
#include "Components/ComponentRegistry.h"
#include "Panels/ContentBrowser/FileDropTargets.h"
#include "KansEditorCore/Workspace/EditorVisibilityStore.h"
#include "KansEditorCore/Scene/EntityNames.h"
#include "KansEditorCore/Scene/SceneOperations.h"
#include "KansEditorCore/Panels/HierarchyVisibility.h"
#include "UI/Docking/PanelFocus.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/PropertyGrid.h"
#include "UI/Widgets/Widgets.h"

namespace Kans
{
    namespace
    {
        constexpr const char* EntityPayload = "entity_payload";
        constexpr ImU32       DropColor     = IM_COL32(70, 150, 230, 255);

        std::string Lowercase(std::string text)
        {
            std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            return text;
        }

        // The most telling component decides the icon.
        const char* IconFor(Entity entity) { return ComponentRegistry::Get().IconFor(entity); }

        ImVec4 Faded(ImVec4 color, float alpha) { return {color.x, color.y, color.z, color.w * alpha}; }

        // Rows touch each other, so that the guide lines run through; the gap between items goes into their height.
        ImVec2 RowPadding()
        {
            return {EditorTheme::Px(4.0f), EditorTheme::Px(2.0f) + EditorTheme::Px(EditorTheme::Space1) * 0.5f};
        }
        constexpr float LevelStep  = 20.0f; // Indentation of a level.
        constexpr float IconColumn = 20.0f; // Icons are centred in it, so that the names of a level line up.
        // Width of the arrow's cell; it is also what the tree node takes as a click on its arrow.
        float ArrowCell() { return ImGui::GetFontSize() + RowPadding().x * 2.0f; }

        std::string Label(const char* icon, const char* text) { return std::string(icon) + "  " + text; }
    } // namespace

    void HierarchyPanel::SetScene(Ref<Scene> scene)
    {
        m_Scene    = std::move(scene);
        m_Selection.Clear();
        m_Renaming = 0;
        m_Reveal   = 0;
    }

    Entity HierarchyPanel::GetSelected() const
    {
        return m_Scene && m_Selection.Primary() ? m_Scene->GetEntityByUUID(m_Selection.Primary()) : Entity {};
    }

    void HierarchyPanel::SetSelected(Entity entity)
    {
        m_Selection.Set(entity ? entity.GetUUID() : UUID(0));
        m_Reveal = m_Selection.Primary();
    }

    void HierarchyPanel::ToggleSelected(Entity entity)
    {
        if (!entity)
            return;
        m_Selection.Click(entity.GetUUID(), true, false, m_LastOrder);
        m_Reveal = m_Selection.Primary();
    }

    std::vector<Entity> HierarchyPanel::GetSelection() const
    {
        std::vector<Entity> entities;
        if (!m_Scene)
            return entities;
        for (auto id : m_Selection.Items())
            if (Entity entity = m_Scene->GetEntityByUUID(id); entity && id != m_Selection.Primary())
                entities.push_back(entity);
        if (Entity primary = GetSelected())
            entities.push_back(primary);
        return entities;
    }

    std::vector<Entity> HierarchyPanel::TopMostSelected() const
    {
        std::vector<Entity> result;
        if (!m_Scene)
            return result;
        // Tree order, so pasted and duplicated entities keep their relative order.
        for (auto id : m_LastOrder)
        {
            Entity entity = m_Scene->GetEntityByUUID(id);
            if (!entity || !m_Selection.Contains(id))
                continue;
            bool covered = false;
            for (Entity parent = m_Scene->GetParent(entity); parent && !covered; parent = m_Scene->GetParent(parent))
                covered = m_Selection.Contains(parent.GetUUID());
            if (!covered)
                result.push_back(entity);
        }
        // Selected entities hidden by the search are not in the drawn order.
        for (auto id : m_Selection.Items())
            if (Entity entity = m_Scene->GetEntityByUUID(id);
                entity && std::find(m_LastOrder.begin(), m_LastOrder.end(), id) == m_LastOrder.end())
            {
                bool covered = false;
                for (Entity parent = m_Scene->GetParent(entity); parent && !covered; parent = m_Scene->GetParent(parent))
                    covered = m_Selection.Contains(parent.GetUUID());
                if (!covered)
                    result.push_back(entity);
            }
        return result;
    }

    void HierarchyPanel::DeleteSelection()
    {
        CommitRename();
        for (Entity entity : TopMostSelected())
            if (Entity live = m_Scene->GetEntityByUUID(entity.GetUUID()))
            {
                if (m_Renaming == live.GetUUID())
                    m_Renaming = 0;
                if (live.GetUUID() != PrefabRoot)
                    m_Scene->DestroyEntity(live);
            }
        m_Selection.Clear();
    }

    void HierarchyPanel::DuplicateSelection()
    {
        std::vector<UUID> copies;
        for (auto copy : m_Scene->DuplicateEntities(TopMostSelected()))
        {
            if (PrefabRoot && !m_Scene->GetParent(copy))
                m_Scene->SetParent(copy, m_Scene->GetEntityByUUID(PrefabRoot), {}, false);
            copies.push_back(copy.GetUUID());
        }
        // The duplicates become the selection, the last one primary.
        m_Selection.Clear();
        for (auto id : copies)
            m_Selection.Click(id, true, false, {});
        m_Reveal = m_Selection.Primary();
    }

    bool HierarchyPanel::CopySelection()
    {
        const auto entities = TopMostSelected();
        if (entities.empty())
            return false;
        try
        {
            const auto text = SceneClipboard::Copy(*m_Scene, entities);
            Scene scratch;
            auto result = SceneClipboard::Paste(scratch, text);
            if (auto error = std::get_if<AssetError>(&result))
                throw std::runtime_error(error->Message);
            ImGui::SetClipboardText(text.c_str());
            const char* transferred = ImGui::GetClipboardText();
            if (!transferred || text != transferred)
                throw std::runtime_error("The clipboard did not keep the selection.");
            return true;
        }
        catch (const std::exception& error)
        {
            CORE_ERROR("Could not copy selection. {}", error.what());
            return false;
        }
    }

    void HierarchyPanel::CutSelection()
    {
        CommitRename();
        if (CopySelection())
            DeleteSelection();
    }

    // The system clipboard is read once per question: on Windows each read opens the clipboard
    // and converts its data, and non-text data makes GLFW report an error.
    bool HierarchyPanel::CanPaste() const
    {
        if (!m_Scene)
            return false;
        const char* text = ImGui::GetClipboardText();
        return text && SceneClipboard::IsClipboardText(text);
    }

    void HierarchyPanel::Paste()
    {
        if (!m_Scene)
            return;
        const char* clipboard = ImGui::GetClipboardText();
        if (!clipboard || !SceneClipboard::IsClipboardText(clipboard))
            return;
        const std::string text = clipboard;
        // Next to the primary entity (as its siblings), or at the top level.
        const Entity primary = GetSelected();
        Entity parent = primary ? m_Scene->GetParent(primary) : Entity {};
        if (!parent && PrefabRoot)
            parent = m_Scene->GetEntityByUUID(PrefabRoot);
        auto         pasted  = SceneClipboard::Paste(*m_Scene, text, parent);
        if (auto* error = std::get_if<AssetError>(&pasted))
        {
            CORE_ERROR("Paste: {}", error->Message);
            return;
        }
        m_Selection.Clear();
        for (Entity entity : std::get<std::vector<Entity>>(pasted))
            m_Selection.Click(entity.GetUUID(), true, false, {});
        m_Reveal = m_Selection.Primary();
    }

    void HierarchyPanel::VisibilityChanged()
    {
        if (m_Visibility)
            (void)m_Visibility->Save(); // A failed write keeps this session's state.
    }

    void HierarchyPanel::ToggleSelectionVisibility()
    {
        if (!m_Scene || !m_Visibility || m_Selection.Empty())
            return;
        HierarchyVisibility::ToggleSelection(*m_Visibility, *m_Scene, GetSelection());
        VisibilityChanged();
    }

    void HierarchyPanel::ShowAll()
    {
        if (!m_Visibility || m_Visibility->Hidden().empty())
            return;
        m_Visibility->ShowAll();
        VisibilityChanged();
    }

    void HierarchyPanel::ToggleSelectionActive()
    {
        if (m_Scene)
            HierarchyVisibility::ToggleActive(*m_Scene, GetSelection());
    }

    // ---------------------------------------------------------------------- drawing

    void HierarchyPanel::Draw()
    {
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
            m_FocusFrame = ImGui::GetFrameCount();
        if (!m_Scene)
        {
            ImGui::TextDisabled("No scene is open.");
            return;
        }
        DrawToolbar();
        ImGui::Separator();

        // Deleted entities (also by undo) leave the selection.
        m_Selection.Retain([&](UUID id) { return bool(m_Scene->GetEntityByUUID(id)); });
        m_Matches.clear();
        m_Shown.clear();
        m_Additions.clear();
        m_HiddenCount        = 0;
        const bool filtering = m_Search[0] != 0;
        const auto roots     = m_Scene->GetRootEntities();
        if (filtering)
            for (Entity root : roots)
                UpdateMatches(root);
        else
            for (Entity root : roots)
                UpdateShown(root);

        if (OpenSceneSettings)
        {
            const auto title =
                std::string(ICON_FA_GLOBE "  ") + m_Scene->GetName() + "  " ICON_FA_CARET_DOWN "###SceneRow";
            if (ImGui::Button(title.c_str(), {-1, 0}))
                ImGui::OpenPopup("##SceneMenu");
            if (ImGui::BeginPopupContextItem("##SceneMenu"))
            {
                if (ImGui::MenuItem("Scene Settings"))
                    OpenSceneSettings();
                ImGui::EndPopup();
            }
        }
        ImGui::BeginChild("##Entities");
        if (!m_Order.empty())
            m_LastOrder = m_Order;
        m_Order.clear();
        m_Levels.clear();
        m_Path.clear();
        if (const Entity selected = GetSelected())
            for (Entity parent = m_Scene->GetParent(selected); parent; parent = m_Scene->GetParent(parent))
                m_Path.push_back(parent.GetUUID());
        m_PathAhead = !m_Path.empty();
        ImGui::PushStyleVar(ImGuiStyleVar_IndentSpacing, EditorTheme::Px(LevelStep));
        std::vector<Entity> persistent;
        for (Entity root : roots)
        {
            if (!(filtering ? m_Matches[uint64_t(root.GetUUID())] : m_Shown[uint64_t(root.GetUUID())]))
                continue;
            if (m_Scene->IsPersistent(root))
                persistent.push_back(root);
            else
                DrawEntity(root);
        }
        if (!persistent.empty() &&
            PropertyGrid::GroupHeading(
                "Persistent", filtering || (m_Reveal && m_Scene->IsPersistent(m_Scene->GetEntityByUUID(m_Reveal)))))
            for (Entity root : persistent)
                DrawEntity(root);
        ImGui::PopStyleVar();
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            m_Pressed = 0; // Released while its row was not shown.
        m_Reveal = 0;
        if (roots.empty())
            ImGui::TextDisabled("The scene is empty. Right-click to create an entity.");
        else if (filtering && m_Order.empty())
            ImGui::TextDisabled("No entity matches the search.");

        // Empty area: deselect, create, and drop to move to the top level.
        ImGui::Dummy(ImGui::GetContentRegionAvail());
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
        {
            CommitRename();
            if (!ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift)
                m_Selection.Clear();
        }
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
            m_OpenCreateMenu = true;
        AcceptDrop({});
        HandleKeyboard();

        if (m_OpenEntityMenu)
        {
            m_MenuCanPaste = CanPaste();
            ImGui::OpenPopup("##EntityMenu");
        }
        if (m_OpenCreateMenu)
            ImGui::OpenPopup("##CreateMenu");
        m_OpenEntityMenu = m_OpenCreateMenu = false;
        if (ImGui::BeginPopup("##EntityMenu"))
        {
            if (Entity entity = m_Scene->GetEntityByUUID(m_MenuEntity))
                DrawEntityMenu(entity);
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("##CreateMenu"))
        {
            DrawCreateItems({});
            ImGui::EndPopup();
        }
        ImGui::EndChild();
    }

    void HierarchyPanel::DrawToolbar()
    {
        if (ImGui::Button(ICON_FA_PLUS))
            ImGui::OpenPopup("##CreateToolbar");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Create an entity (as a child of the selection)");
        if (ImGui::BeginPopup("##CreateToolbar"))
        {
            DrawCreateItems(GetSelected());
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() -
                                ImGui::GetStyle().ItemSpacing.x);
        ImGui::InputTextWithHint("##search", ICON_FA_MAGNIFYING_GLASS " Search", m_Search.data(), m_Search.size());
        ImGui::SameLine();
        // The display filter; its button is lit while it hides anything.
        const bool active = m_HiddenCount > 0;
        if (active)
            ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().Accent);
        if (ImGui::Button(ICON_FA_FILTER, {ImGui::GetFrameHeight(), ImGui::GetFrameHeight()}))
            ImGui::OpenPopup("##DisplayFilter");
        if (active)
            ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(active ? "Display filter: %zu entities hidden" : "Display filter", m_HiddenCount);
        if (ImGui::BeginPopup("##DisplayFilter"))
        {
            ImGui::TextDisabled("Hide in this list (the search still finds them)");
            ImGui::Checkbox("Bones and empty model nodes", &m_HideEmptyModelNodes);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Parts of models with no mesh or other component; still shown when they hold\n"
                                  "something that is shown, such as an object attached to a hand bone");
            ImGui::Checkbox("All model parts (models show as one entry)", &m_HideModelParts);
            ImGui::EndPopup();
        }
    }

    bool HierarchyPanel::IsHiddenByFilter(Entity entity) const
    {
        if (!entity.HasComponent<PrefabOwnedComponent>())
            return false;
        auto root = m_Scene->GetPrefabInstanceRoot(entity);
        if (root && root.HasComponent<PrefabInstanceComponent>() && root.GetComponent<PrefabInstanceComponent>().Authored)
            return false;
        if (m_HideModelParts)
            return true;
        if (!m_HideEmptyModelNodes)
            return false;
        // Empty: no mesh and no registered component besides its transform (bones, grouping nodes).
        if (entity.HasComponent<MeshComponent>())
            return false;
        for (const auto& entry : ComponentRegistry::Get().Entries())
            if (entry.Type != std::type_index(typeid(TransformComponent)) && entry.Has && entry.Has(entity))
                return false;
        return true;
    }

    const std::vector<UUID>& HierarchyPanel::AddedObjects(UUID root) const
    {
        static const std::vector<UUID> empty;
        auto                           found = m_Additions.find(root);
        return found == m_Additions.end() ? empty : found->second;
    }

    void HierarchyPanel::TrackAdded(Entity parent, Entity child)
    {
        if (child.HasComponent<PrefabOwnedComponent>())
            return;
        while (parent)
        {
            if (parent.HasComponent<PrefabInstanceComponent>())
                m_Additions[parent.GetUUID()].push_back(child.GetUUID());
            if (!parent.HasComponent<PrefabOwnedComponent>())
                break;
            parent = m_Scene->GetPrefabInstanceRoot(parent);
        }
    }

    bool HierarchyPanel::UpdateShown(Entity entity)
    {
        bool shown = false;
        for (Entity child : m_Scene->GetChildren(entity))
        {
            TrackAdded(entity, child);
            shown |= UpdateShown(child);
        }
        const bool hidden = IsHiddenByFilter(entity);
        m_HiddenCount += hidden;
        // A hidden node holding something shown stays, so that the shown entity can be reached.
        shown |= !hidden;
        m_Shown[uint64_t(entity.GetUUID())] = shown;
        return shown;
    }

    // By the name that is shown, and by the stored one that scripts and scene files use.
    bool HierarchyPanel::MatchesSearch(Entity entity) const
    {
        const auto needle = Lowercase(m_Search.data());
        const auto finds  = [&](const std::string& name) { return Lowercase(name).find(needle) != std::string::npos; };
        return finds(EntityLabel(entity)) || finds(entity.GetComponent<TagComponent>().Tag);
    }

    bool HierarchyPanel::UpdateMatches(Entity entity)
    {
        bool matches = MatchesSearch(entity);
        for (Entity child : m_Scene->GetChildren(entity))
        {
            TrackAdded(entity, child);
            matches |= UpdateMatches(child);
        }
        m_Matches[uint64_t(entity.GetUUID())] = matches;
        return matches;
    }

    void HierarchyPanel::DrawEntity(Entity entity)
    {
        const UUID  id        = entity.GetUUID();
        const auto  children  = m_Scene->GetChildren(entity);
        const bool  filtering = m_Search[0] != 0;
        const auto  name      = EntityLabel(entity);
        m_Order.push_back(id);

        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanFullWidth |
                                   ImGuiTreeNodeFlags_FramePadding | ImGuiTreeNodeFlags_AllowOverlap;
        // A node whose children are all filtered out draws as a leaf.
        if (std::none_of(children.begin(), children.end(), [&](Entity child) {
                return filtering ? m_Matches[uint64_t(child.GetUUID())] : m_Shown[uint64_t(child.GetUUID())];
            }))
            flags |= ImGuiTreeNodeFlags_Leaf;
        // Open the path to a revealed entity, and every match while searching.
        const Entity revealed = m_Reveal ? m_Scene->GetEntityByUUID(m_Reveal) : Entity {};
        if (filtering || (revealed && m_Scene->IsDescendantOf(revealed, entity)))
            ImGui::SetNextItemOpen(true);

        const bool renaming = id == m_Renaming;
        const bool direct   = !filtering || MatchesSearch(entity);
        // Prefab instances and their parts are tinted, as their structure comes from the prefab.
        const bool owned  = entity.HasComponent<PrefabOwnedComponent>();
        const bool prefab = owned || entity.HasComponent<PrefabInstanceComponent>();
        // Inactive entities (also through a parent) and entities hidden in the editor view are
        // drawn with less contrast; both together are dimmer still.
        const bool inactive =
            HierarchyVisibility::ResolveActive(*m_Scene, entity) != HierarchyVisibility::Activity::Active;
        const bool hidden = m_Visibility && HierarchyVisibility::IsHidden(*m_Scene, m_Visibility->Hidden(), entity);
        ImVec4     text   = !direct ? ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled) :
                            prefab  ? ImVec4(0.45f, 0.70f, 1.0f, 1.0f) :
                                      ImGui::GetStyleColorVec4(ImGuiCol_Text);
        const auto* link =
            entity.HasComponent<PrefabInstanceComponent>() ? &entity.GetComponent<PrefabInstanceComponent>() : nullptr;
        if (!inactive && entity.HasComponent<CameraComponent>())
        {
            const auto& camera = entity.GetComponent<CameraComponent>();
            if (camera.Draw.value_or(camera.Output.IsValid() || entity == m_Scene->GetCameraEntity()))
                text = EditorTheme::Colors().Accent;
        }
        if (link && link->Missing)
            text = EditorTheme::Colors().Warning;
        if (inactive)
            text.w *= 0.45f;
        if (hidden)
            text.w *= 0.6f;
        if (auto found = ToolHighlights.find(uint64_t(id)); found != ToolHighlights.end())
        {
            if (found->second > ImGui::GetTime())
                text = EditorTheme::Colors().Accent;
            else
                ToolHighlights.erase(found);
        }
        // The tree node handles the input; PaintRow draws the row.
        const float left = ImGui::GetCursorScreenPos().x;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, RowPadding());
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {ImGui::GetStyle().ItemSpacing.x, 0.0f});
        for (auto color : {ImGuiCol_Text, ImGuiCol_Header, ImGuiCol_HeaderHovered, ImGuiCol_HeaderActive})
            ImGui::PushStyleColor(color, IM_COL32_BLACK_TRANS);
        if (CaptureControls::Items && !(flags & ImGuiTreeNodeFlags_Leaf))
            CaptureControls::Record(entity.GetComponent<TagComponent>().Tag.c_str(), ImGui::GetID(reinterpret_cast<void*>(uintptr_t(uint64_t(id)))));
        const bool open = ImGui::TreeNodeEx(
            reinterpret_cast<void*>(uintptr_t(uint64_t(id))), flags, "%s  %s", IconFor(entity), name.c_str());
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar(2);
        const ImVec2 rowMin = ImGui::GetItemRectMin(), rowMax = ImGui::GetItemRectMax();
        const float  iconX = left + ArrowCell(), nameX = iconX + EditorTheme::Px(IconColumn + EditorTheme::Space1);
        const bool   onPath = std::find(m_Path.begin(), m_Path.end(), id) != m_Path.end();
        const bool   parent = !(flags & ImGuiTreeNodeFlags_Leaf);
        const bool   hovered =
            ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && ImGui::IsMouseHoveringRect(rowMin, rowMax);
        if (ImGui::IsItemVisible())
        {
            float nameEnd = m_Visibility ? rowMax.x - (rowMax.y - rowMin.y) : rowMax.x - EditorTheme::Px(4.0f);
            PaintRow({rowMin, rowMax, left, parent, open, m_Selection.Contains(id), hovered, onPath}, text);
            const auto parentEntity = m_Scene->GetParent(entity);
            const bool added        = !owned && parentEntity &&
                                      (parentEntity.HasComponent<PrefabInstanceComponent>() ||
                                       parentEntity.HasComponent<PrefabOwnedComponent>());
            if (added || (link && (!link->Overrides.empty() || !AddedObjects(id).empty())))
            {
                nameEnd -= ImGui::GetFontSize();
                ImGui::GetWindowDrawList()->AddText({nameEnd, rowMin.y + RowPadding().y},
                                                    ImGui::GetColorU32(EditorTheme::Colors().Accent),
                                                    added ? "+" : "*");
            }
            Widgets::CenterGlyph(link ? ICON_FA_CUBES : IconFor(entity),
                                 {iconX, rowMin.y},
                                 {iconX + EditorTheme::Px(IconColumn), rowMax.y},
                                 ImGui::GetColorU32(prefab || !direct ? text : Faded(text, 0.7f)));
            if (!renaming && nameEnd > nameX)
            {
                const ImVec2 size = ImGui::CalcTextSize(name.c_str(), name.c_str() + name.size());
                ImGui::PushStyleColor(ImGuiCol_Text, text);
                ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(),
                                          {nameX, rowMin.y + RowPadding().y},
                                          {nameEnd, rowMax.y},
                                          nameEnd,
                                          name.c_str(),
                                          name.c_str() + name.size(),
                                          &size);
                ImGui::PopStyleColor();
                if (nameX + size.x > nameEnd && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
                    ImGui::SetTooltip("%s", name.c_str());
            }
        }
        // The accent leads down to the primary selected entity, or to the closed row that holds it.
        if (id == m_Selection.Primary() || (onPath && !open))
            m_PathAhead = false;

        if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
        {
            if (m_Renaming != id)
                CommitRename();
            // Selected on release: the row may be dragged to a field of the selected entity.
            m_Pressed         = id;
            const ImGuiIO& io = ImGui::GetIO();
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !io.KeyCtrl && !io.KeyShift)
                StartRename(entity);
        }
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
        {
            // The menu acts on the selection; right-clicking outside it selects that entity alone.
            if (!m_Selection.Contains(id))
                m_Selection.Set(id);
            m_MenuEntity     = id;
            m_OpenEntityMenu = true;
        }
        // A prefab part can be dragged to a field; AcceptDrop keeps it where the prefab puts it.
        if (ImGui::BeginDragDropSource())
        {
            m_Pressed = 0;
            const uint64_t payload = uint64_t(id);
            ImGui::SetDragDropPayload(EntityPayload, &payload, sizeof(payload));
            ImGui::Text("%s  %s", IconFor(entity), name.c_str());
            ImGui::EndDragDropSource();
        }
        if (m_Pressed == id && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            const ImGuiIO& io = ImGui::GetIO();
            // Shift ranges use last frame's order: entities below this one are not drawn yet.
            m_Selection.Click(id, io.KeyCtrl, io.KeyShift, m_LastOrder);
            m_Pressed = 0;
        }
        AcceptDrop(entity, iconX);

        if (renaming)
        {
            // Edit the name in place, after the icon.
            const ImVec2 next = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos({nameX - ImGui::GetStyle().FramePadding.x, rowMin.y});
            if (m_RenameFocus)
            {
                ImGui::SetKeyboardFocusHere();
                m_RenameFocus = false;
            }
            ImGui::SetNextItemWidth(m_Visibility ? -(rowMax.y - rowMin.y) : -FLT_MIN); // Clear of the eye.
            const bool submitted = ImGui::InputText("##rename",
                                                    m_RenameBuffer.data(),
                                                    m_RenameBuffer.size(),
                                                    ImGuiInputTextFlags_EnterReturnsTrue |
                                                        ImGuiInputTextFlags_AutoSelectAll);
            if (ImGui::IsItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape))
                m_Renaming = 0;
            else if (submitted || ImGui::IsItemDeactivated())
                CommitRename();
            ImGui::SetCursorScreenPos(next);
        }
        if (m_Visibility)
            DrawEye(entity, rowMin, rowMax, hovered);

        if (!open)
            return;
        m_Levels.push_back({left + ArrowCell() * 0.5f, onPath});
        for (Entity child : children)
            if (filtering ? m_Matches[uint64_t(child.GetUUID())] : m_Shown[uint64_t(child.GetUUID())])
                DrawEntity(child);
        m_Levels.pop_back();
        ImGui::TreePop();
    }

    // The look of the property groups: an open parent is a band one step lighter than the panel that starts at its
    // level, and its children step in beside a guide line.
    void HierarchyPanel::PaintRow(const RowLook& row, ImVec4 text)
    {
        using EditorTheme::Px;
        const auto&  p    = EditorTheme::Colors();
        auto*        draw = ImGui::GetWindowDrawList();
        const float  end  = row.Bottom.y - 1.0f; // A hairline of the panel between the bands of two rows.
        const ImVec2 full {row.Top.x, row.Top.y};
        const auto   fill = [&](ImVec2 from, ImVec4 color) {
            draw->AddRectFilled(from, {row.Bottom.x, end}, ImGui::GetColorU32(color), Px(3.0f));
        };
        if (row.Selected)
            fill(full, p.Selection);
        else if (row.Parent && row.Open)
            fill({row.Left, row.Top.y}, p.Raised);
        if (row.OnPath && !row.Selected)
            fill({row.Left, row.Top.y}, Faded(p.Accent, row.Open ? 0.10f : 0.22f));
        if (row.Hovered)
            fill(full, row.Selected ? ImVec4(1, 1, 1, 0.05f) : Faded(p.Hover, 0.6f));

        const float width = std::max(1.0f, IM_ROUND(Px(2.0f)));
        for (const Level& level : m_Levels)
        {
            const float x = IM_ROUND(level.X - width * 0.5f);
            draw->AddRectFilled({x, row.Top.y},
                                {x + width, row.Bottom.y},
                                ImGui::GetColorU32(level.OnPath && m_PathAhead ? p.Accent : p.Pressed));
        }
        if (row.Parent)
            Widgets::CenterGlyph(row.Open ? ICON_FA_CHEVRON_DOWN : ICON_FA_CHEVRON_RIGHT,
                                 {row.Left, row.Top.y},
                                 {row.Left + ArrowCell(), row.Bottom.y},
                                 ImGui::GetColorU32(row.Hovered ? text : Faded(p.TextDim, text.w)));
    }

    void HierarchyPanel::DrawEye(Entity entity, ImVec2 rowMin, ImVec2 rowMax, bool hovered)
    {
        using HierarchyVisibility::Eye;
        const Eye    eye  = HierarchyVisibility::Resolve(*m_Scene, m_Visibility->Hidden(), entity);
        const float  size = rowMax.y - rowMin.y;
        const ImVec2 min {rowMax.x - size, rowMin.y}, max {rowMax.x, rowMax.y};
        const ImVec2 cursor = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(min);
        ImGui::PushID(reinterpret_cast<void*>(uintptr_t(uint64_t(entity.GetUUID()))));
        const bool clicked = ImGui::InvisibleButton("##eye", {size, size});
        ImGui::PopID();
        const bool buttonHovered = ImGui::IsItemHovered();
        if (buttonHovered)
            ImGui::SetTooltip(
                eye == Eye::Visible ? "Hide in the editor view (H)\nAlt+click: show only this entity" :
                eye == Eye::Hidden  ? "Show in the editor view (H)\nAlt+click: show only this entity" :
                                      "Hidden through a parent; click to show it\nAlt+click: show only this entity");
        ImGui::SetCursorScreenPos(cursor);
        if (clicked)
        {
            if (ImGui::GetIO().KeyAlt)
                HierarchyVisibility::ToggleIsolate(*m_Visibility, entity);
            else
                HierarchyVisibility::Toggle(*m_Visibility, *m_Scene, entity);
            VisibilityChanged();
        }
        // Visible rows show the eye only under the pointer; hidden ones keep the eye-slash.
        if (eye == Eye::Visible && !hovered && !buttonHovered)
            return;
        const auto& colors = EditorTheme::Colors();
        ImVec4      color  = eye == Eye::Hidden ? colors.Text : colors.TextDim;
        if (eye == Eye::HiddenByParent)
            color.w *= 0.45f;
        if (buttonHovered)
            color = colors.AccentHover;
        Widgets::CenterGlyph(
            eye == Eye::Visible ? ICON_FA_EYE : ICON_FA_EYE_SLASH, min, max, ImGui::GetColorU32(color));
    }

    void HierarchyPanel::AcceptDrop(Entity target, float level)
    {
        if (OutsideDrop)
            FileDropTargets::Add(GImGui->LastItemData.Rect,
                                 [this, id = target ? target.GetUUID() : UUID(0)](auto files, ImVec2) {
                                     OutsideDrop(std::move(files), id);
                                 });
        if (!ImGui::BeginDragDropTarget())
            return;
        const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
        // Rows: top quarter inserts before, bottom quarter after, the middle nests.
        DropPlace place = DropPlace::Into;
        if (target)
        {
            const float y = ImGui::GetMousePos().y;
            if (y < min.y + (max.y - min.y) * 0.25f)
                place = DropPlace::Before;
            else if (y > max.y - (max.y - min.y) * 0.25f)
                place = DropPlace::After;
        }
        const ImGuiDragDropFlags flags = ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect;
        if (const auto* payload = Kans::AcceptPanelDrop(EntityPayload, flags))
        {
            Entity dragged = m_Scene->GetEntityByUUID(UUID(*static_cast<const uint64_t*>(payload->Data)));
            // An entity cannot move into (or next to an entity inside) its own subtree, a prefab part not at all.
            const bool part  = dragged && dragged.HasComponent<PrefabOwnedComponent>();
            const bool valid = dragged && !part && dragged != target &&
                               !(target && m_Scene->IsDescendantOf(target, dragged));
            if (part && dragged != target)
                ImGui::SetTooltip("Open the prefab or unpack its root to move this part.");
            if (valid && target)
            {
                ImDrawList* draw = ImGui::GetWindowDrawList();
                if (place == DropPlace::Into)
                    draw->AddRect({level, min.y}, {max.x - 1.0f, max.y - 1.0f}, DropColor, 3.0f, 0, 2.0f);
                else
                {
                    const float y = place == DropPlace::Before ? min.y : max.y;
                    // The line starts at the level the entity goes to.
                    draw->AddLine({level, y}, {max.x, y}, DropColor, 2.0f);
                    draw->AddCircleFilled({level, y}, EditorTheme::Px(3.5f), DropColor);
                }
            }
            if (valid && payload->IsDelivery())
                Move(dragged, target, place);
        }
        if (const auto* payload = Kans::AcceptPanelDrop("sprite_asset"); payload && SpriteDrop)
            SpriteDrop(AssetID::FromString(std::string(static_cast<const char*>(payload->Data), payload->DataSize)),
                       target);
        // Files from the content browser (e.g. models to place).
        if (const auto* payload = Kans::AcceptPanelDrop("asset_payload"))
            if (m_FileDrop)
                m_FileDrop(std::filesystem::u8path(std::string(static_cast<const char*>(payload->Data),
                                                               size_t(payload->DataSize))),
                           target);
        ImGui::EndDragDropTarget();
    }

    void HierarchyPanel::Move(Entity entity, Entity target, DropPlace place)
    {
        if (entity.GetUUID() == PrefabRoot)
            return;
        if (!target || target.GetUUID() == PrefabRoot)
        {
            m_Scene->SetParent(entity, m_Scene->GetEntityByUUID(PrefabRoot), {}, true);
            return;
        }
        if (place == DropPlace::Into)
        {
            m_Scene->SetParent(entity, target, {}, true);
            m_Reveal = entity.GetUUID();
            return;
        }
        // Before/after the target among its siblings.
        Entity parent   = m_Scene->GetParent(target);
        auto   siblings = parent ? m_Scene->GetChildren(parent) : m_Scene->GetRootEntities();
        Entity before   = target;
        if (place == DropPlace::After)
        {
            const auto at = std::find(siblings.begin(), siblings.end(), target);
            before        = at != siblings.end() && at + 1 != siblings.end() ? *(at + 1) : Entity {};
            if (before == entity)
            {
                // Already right after the target.
                return;
            }
        }
        m_Scene->SetParent(entity, parent, before, true);
    }

    // ---------------------------------------------------------------------- menus and actions

    void HierarchyPanel::DrawCreateItems(Entity parent)
    {
        if (ImGui::MenuItem(Label(ICON_FA_VECTOR_SQUARE, "Empty Entity").c_str()))
        {
            auto entity = Create("Entity", parent);
            if (PlaceNew)
                PlaceNew(entity);
        }
        // Components offered by the registry, each creating a named entity with it, in sections:
        // objects, physics (wind zones, force fields, motion colliders), lights, audio, cameras.
        const auto section = [](const ComponentEntry& c) {
            if (c.Category == "Physics")
                return 1;
            if (c.Category == "Lighting")
                return 2;
            if (c.Category == "Audio")
                return 3;
            return c.Name == "Camera" ? 4 : 0;
        };
        std::vector<const ComponentEntry*> creatable;
        for (const auto& component : ComponentRegistry::Get().Entries())
            if ((!component.CreateName.empty() && component.Create) || !component.CreateItems.empty())
                creatable.push_back(&component);
        std::stable_sort(creatable.begin(), creatable.end(), [&](const auto* a, const auto* b) {
            return std::make_pair(section(*a), a->CreateOrder) < std::make_pair(section(*b), b->CreateOrder);
        });
        const char* sections[] = {"Objects", "Physics", "Lights", "Audio", "Camera"};
        int         current    = -1;
        for (const auto* component : creatable)
        {
            if (section(*component) != current)
            {
                current = section(*component);
                Widgets::MenuSection(sections[current]);
            }
            if (component->CreateItems.empty())
            {
                if (ImGui::MenuItem(Label(component->Icon, component->CreateName.c_str()).c_str()))
                {
                    auto entity = Create(component->CreateName.c_str(), parent);
                    component->Create(entity);
                    if (PlaceNew)
                        PlaceNew(entity);
                }
                continue;
            }
            if (!ImGui::BeginMenu(Label(component->Icon, component->CreateMenu.c_str()).c_str()))
                continue;
            for (const auto& item : component->CreateItems)
                if (ImGui::MenuItem(Label(item.Icon ? item.Icon : component->Icon, item.Name.c_str()).c_str()))
                {
                    auto entity = Create(item.Name.c_str(), parent);
                    if (PlaceNew)
                        PlaceNew(entity);
                    // Shape creation offsets the base above the placement plane.
                    item.Create(entity);
                }
            ImGui::EndMenu();
        }
    }

    void HierarchyPanel::DrawEntityMenu(Entity entity)
    {
        if (ImGui::BeginMenu(Label(ICON_FA_PLUS, "Create Child").c_str()))
        {
            DrawCreateItems(entity);
            ImGui::EndMenu();
        }
        ImGui::Separator();
        const bool owned  = entity.HasComponent<PrefabOwnedComponent>();
        const bool single = m_Selection.Size() <= 1;
        if (DrawAlignment)
            DrawAlignment();
        const bool imported =
            owned && !m_Scene->GetPrefabInstanceRoot(entity).GetComponent<PrefabInstanceComponent>().Authored;
        if (ImGui::MenuItem(Label(ICON_FA_PEN, "Rename").c_str(), "F2", false, !imported && single))
            StartRename(entity);
        if (imported && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Unpack the model to rename this part.");
        if (PrefabCommand && entity.HasComponent<PrefabInstanceComponent>())
            for (bool complete : {false, true})
            {
                auto reason =
                    single ? SceneOperations::UnpackReason(*m_Scene, entity, complete) : "Select one instance.";
                const auto action = complete ? "Unpack Completely" : "Unpack";
                CaptureControls::Record(action);
                if (ImGui::MenuItem(action, nullptr, false, reason.empty()))
                {
                    PrefabCommand("prefab_unpack",
                                  {{"entity", std::to_string(uint64_t(entity.GetUUID()))}, {"complete", complete}});
                    return;
                }
                if (!reason.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("%s", reason.c_str());
            }
        if (CreatePrefab)
        {
            if (ImGui::MenuItem("Create Prefab...", nullptr, false, single))
                CreatePrefab(entity);
            if (!single && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Select one object to create a prefab.");
        }
        if (ImGui::MenuItem(Label(ICON_FA_CLONE, "Duplicate").c_str(), "Ctrl+D"))
            DuplicateSelection();
        if (ImGui::MenuItem(Label(ICON_FA_SCISSORS, "Cut").c_str(), "Ctrl+X"))
            CutSelection();
        if (ImGui::MenuItem(Label(ICON_FA_COPY, "Copy").c_str(), "Ctrl+C"))
            CopySelection();
        if (ImGui::MenuItem(Label(ICON_FA_PASTE, "Paste").c_str(), "Ctrl+V", false, m_MenuCanPaste))
            Paste();
        if (!PrefabRoot && m_Scene->GetParent(entity) && !owned && single &&
            ImGui::MenuItem(Label(ICON_FA_ARROW_UP, "Move to Top Level").c_str()))
            m_Scene->SetParent(entity, {}, {}, true);
        ImGui::Separator();
        // Active is scene data (undoable); editor visibility is a view preference.
        const bool active = HierarchyVisibility::IsSelfActive(entity);
        if (ImGui::MenuItem(
                Label(active ? ICON_FA_TOGGLE_OFF : ICON_FA_TOGGLE_ON, active ? "Deactivate" : "Activate").c_str(),
                "Shift+H"))
            HierarchyVisibility::SetActive(*m_Scene, GetSelection(), !active);
        if (m_Visibility)
        {
            const bool shown = !HierarchyVisibility::IsHidden(*m_Scene, m_Visibility->Hidden(), entity);
            if (ImGui::MenuItem(
                    Label(shown ? ICON_FA_EYE_SLASH : ICON_FA_EYE, shown ? "Hide in Editor" : "Show in Editor").c_str(),
                    "H"))
            {
                HierarchyVisibility::SetVisible(*m_Visibility, *m_Scene, GetSelection(), !shown);
                VisibilityChanged();
            }
            if (ImGui::MenuItem(
                    Label(ICON_FA_EYE, "Show All in Editor").c_str(), "Alt+H", false, !m_Visibility->Hidden().empty()))
                ShowAll();
        }
        ImGui::Separator();
        if (ImGui::MenuItem(Label(ICON_FA_COPY, "Copy ID").c_str()))
            ImGui::SetClipboardText(std::to_string(uint64_t(entity.GetUUID())).c_str());
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.45f, 0.40f, 1.0f));
        const bool  children = !m_Scene->GetChildren(entity).empty();
        std::string remove   = !single ? "Delete " + std::to_string(m_Selection.Size()) + " Entities" :
                               children ? std::string("Delete with Children") : std::string("Delete");
        if (ImGui::MenuItem(Label(ICON_FA_TRASH, remove.c_str()).c_str(), "Del"))
            DeleteSelection();
        ImGui::PopStyleColor();
    }

    Entity HierarchyPanel::Create(const char* name, Entity parent)
    {
        if (!parent && PrefabRoot)
            parent = m_Scene->GetEntityByUUID(PrefabRoot);
        Entity entity = m_Scene->CreateEntity(name);
        if (parent)
            m_Scene->SetParent(entity, parent, {}, false);
        SetSelected(entity);
        return entity;
    }

    void HierarchyPanel::StartRename(Entity entity)
    {
        if (entity.HasComponent<PrefabOwnedComponent>() &&
            !m_Scene->GetPrefabInstanceRoot(entity).GetComponent<PrefabInstanceComponent>().Authored)
            return;
        m_Renaming = entity.GetUUID();
        m_RenameBuffer.fill(0);
        const auto& name = entity.GetComponent<TagComponent>().Tag;
        std::copy_n(name.begin(), std::min(name.size(), m_RenameBuffer.size() - 1), m_RenameBuffer.begin());
        m_RenameFocus = true;
        m_Selection.Set(m_Renaming);
    }

    void HierarchyPanel::CommitRename()
    {
        if (!m_Renaming)
            return;
        if (Entity entity = m_Scene->GetEntityByUUID(m_Renaming); entity && m_RenameBuffer[0])
            entity.PatchComponent<TagComponent>([&](auto& value) { value.Tag = m_RenameBuffer.data(); });
        m_Renaming = 0;
    }

    void HierarchyPanel::HandleKeyboard()
    {
        const ImGuiIO& io = ImGui::GetIO();
        if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || io.WantTextInput || m_Renaming)
            return;
        if (TransformCaptured && TransformCaptured())
        {
            if (ImGui::IsKeyDown(ImGuiKey_Delete) || (io.KeyCtrl && ImGui::IsKeyDown(ImGuiKey_X)))
                ImGui::SetTooltip("Finish or cancel the transform before deleting.");
            return;
        }
        Entity selected = GetSelected();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false))
            Paste(); // Also works with nothing selected.
        if (!io.KeyCtrl && io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_H, false))
            ShowAll();
        if (!selected)
            return;
        if (!io.KeyCtrl && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_H, false))
        {
            if (io.KeyShift)
                ToggleSelectionActive();
            else
                ToggleSelectionVisibility();
            return;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_F2, false))
            StartRename(selected);
        else if (ImGui::IsKeyPressed(ImGuiKey_Delete, false))
            DeleteSelection();
        else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false))
            DuplicateSelection();
        else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false))
            CopySelection();
        else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_X, false))
            CutSelection();
        else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) || ImGui::IsKeyPressed(ImGuiKey_DownArrow))
        {
            // Move through the entities as shown.
            const auto at = std::find(m_Order.begin(), m_Order.end(), m_Selection.Primary());
            if (at == m_Order.end())
                return;
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) && at != m_Order.begin())
                m_Selection.Set(*(at - 1));
            else if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) && at + 1 != m_Order.end())
                m_Selection.Set(*(at + 1));
        }
    }
} // namespace Kans
