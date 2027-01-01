#include "PropertiesPanel.h"
#include "KansEditorCore/Plugin/PluginStatus.h"
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cctype>
#include <charconv>
#include <filesystem>
#include <set>
#include "Kans3D/Asset/Runtime/MeshData.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Renderer/Resource/Texture.h"
#include "Kans3D/Renderer/View/RenderLayers.h"
#include "Kans3D/Renderer/View/Sorting.h"
#include "Kans3D/Scene/Prefab/AuthoredPrefab.h"
#include "Kans3D/Scene/Serialization/SceneSnapshot.h"
#include "Kans3D/Tiles/Tilemap.h"
#include "../../Debug/CaptureControls.h"
#include "Components/ScriptList.h"
#include "KansEditorCore/Panels/HierarchyVisibility.h"
#include "KansEditorCore/Physics/PhysicsEditing.h"
#include "KansEditorCore/Scene/EntityNames.h"
#include "KansEditorCore/Scene/SceneOperations.h"
#include "PrefabChanges.inl"
#include "UI/Docking/PanelFocus.h"
#include "UI/Fields/AssetChoiceRow.h"
#include "UI/Fields/MaterialSlotRow.h"
#include "UI/Fields/NormalMapWarning.h"
#include "UI/Fields/PropertyGrid.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Widgets/FileCard.h"

namespace Kans
{
    // ---------------------------------------------------------------------- layout

    bool PropertiesPanel::Draw()
    {
        // Rows set the hover again while drawn; pinned and isolated rows belong to one entity.
        m_HoveredChange = UUID(0);
        m_HoveredSlot.clear();
        if (Scene* scene = m_Hierarchy.GetScene(); scene && m_ChainPicker.IsActive())
            if (Entity owner = SecondaryMotionEditing::FeedChainPicker(m_ChainPicker, *scene, m_Hierarchy.GetSelected()))
                m_Hierarchy.SetSelected(owner);
        const Entity selected = m_Hierarchy.GetSelected();
        const UUID   owner    = selected ? selected.GetUUID() : UUID(0);
        if (owner != m_SlotsOwner)
        {
            m_SlotsOwner = owner;
            m_HighlightedSlots.clear();
            m_IsolatedSlot.clear();
        }
        if (selected)
            PropertyGrid::DrawSearch(m_Search, m_ModifiedOnly);
        PropertyGrid::SetFilter(m_Search, m_ModifiedOnly);
        PropertyGrid::SetSubject(uint64_t(owner));
        bool edited = false;
        if (ImGui::BeginChild("##Cards", {0, 0}, ImGuiChildFlags_None))
        {
            // Cards (including plugins) can edit a reference in place. Compare authored
            // values once per panel, even for changes delivered after an asset pick.
            std::optional<EntitySnapshot> before;
            if (selected && (selected.HasComponent<PrefabOwnedComponent>() ||
                             (selected.HasComponent<PrefabInstanceComponent>() &&
                              selected.GetComponent<PrefabInstanceComponent>().Authored)))
                before = CaptureComponentValues(selected);
            DrawContents();
            if (before && GetScene() && GetScene()->GetEntityByUUID(owner) == selected &&
                !(*before == CaptureComponentValues(selected)))
            {
                selected.QueuePrefabEdit();
                edited = true;
            }
            if (selected && PropertyGrid::IsFiltering() && !PropertyGrid::HasMatches())
                ImGui::TextDisabled("No properties match");
        }
        ImGui::EndChild();
        auto payload = ImGui::GetDragDropPayload();
        if (selected && DropScript && payload && payload->IsDataType("asset_payload"))
        {
            auto file = std::filesystem::u8path(
                std::string(static_cast<const char*>(payload->Data), size_t(payload->DataSize)));
            if (file.extension() == ".cs" &&
                ImGui::BeginDragDropTargetCustom(ImGui::GetCurrentWindow()->InnerRect, ImGui::GetID("##ScriptDrop")))
            {
                if (Kans::AcceptPanelDrop("asset_payload"))
                    DropScript(file);
                ImGui::EndDragDropTarget();
            }
        }
        PropertyGrid::ClearSubject();
        PropertyGrid::ClearFilter();
        if (m_ChangeCommand)
            std::exchange(m_ChangeCommand, {})();
        return edited;
    }

    void PropertiesPanel::DrawContents()
    {
        Entity entity = m_Hierarchy.GetSelected();
        if (!entity)
        {
            ImGui::TextWrapped("Select an entity in the hierarchy to edit its components.");
            if (OpenSceneSettings && ImGui::Button("Open Scene Settings"))
                OpenSceneSettings();
            return;
        }
        if (m_Search.empty())
        {
            DrawHeader(entity);
            ImGui::Spacing();
        }
        std::vector<std::string> removed;
        if (const auto* edit = ChangesOn(*GetScene(), entity))
            for (const auto& field : edit->Fields)
                if (field.Path.size() == 1 && field.Value.empty())
                    removed.push_back(field.Path.front());
        for (const auto& component : ComponentRegistry::Get().Entries())
        {
            if (component.Has(entity))
            {
                if (component.Type != typeid(PrefabInstanceComponent) ||
                    !entity.GetComponent<PrefabInstanceComponent>().Authored)
                    DrawSection(entity, component);
            }
            else if (!removed.empty() &&
                     std::find(removed.begin(), removed.end(), SceneOperations::ComponentKey(component.Type)) !=
                         removed.end())
                DrawSection(entity, component);
        }
        ImGui::Spacing();
        if (m_Search.empty())
            DrawAddComponent(entity);
    }

    void PropertiesPanel::DrawHeader(Entity entity)
    {
        auto& tag = entity.GetComponent<TagComponent>().Tag;
        // Active state applies at runtime. With several
        // entities selected it sets all of them, as one undo step; mixed states show a dash.
        {
            const auto selection = m_Hierarchy.GetSelection();
            bool       active    = HierarchyVisibility::IsSelfActive(entity);
            const bool mixed     = std::any_of(selection.begin(), selection.end(), [&](Entity e) {
                return HierarchyVisibility::IsSelfActive(e) != active;
            });
            ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, mixed);
            if (ImGui::Checkbox("##Active", &active) && GetScene())
                HierarchyVisibility::SetActive(*GetScene(), selection, active);
            ImGui::PopItemFlag();
            if (ImGui::IsItemHovered())
            {
                const bool byParent = GetScene() && HierarchyVisibility::ResolveActive(*GetScene(), entity) ==
                                                        HierarchyVisibility::Activity::InactiveByParent;
                ImGui::SetTooltip("Active (Shift+H): inactive entities and their children are not drawn, simulated or "
                                  "scripted%s",
                                  byParent ? "\nInactive now through a parent" : "");
            }
        }
        ImGui::SameLine();
        const auto& layers = KansFileSystem::RenderLayers();
        if (GetScene() && layers.Known() != 1)
        {
            const auto  selection = m_Hierarchy.GetSelection();
            const auto  effective = GetScene()->EffectiveRenderLayers(entity);
            const bool  inherited = !entity.GetComponent<TransformComponent>().RenderLayers;
            std::string label     = inherited ? "Inherited" : "Layers";
            if (ImGui::SmallButton((label + "##RenderLayers").c_str()))
                ImGui::OpenPopup("Render layers");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Render layers");
            if (ImGui::BeginPopup("Render layers"))
            {
                if (ImGui::Selectable("Inherit", inherited))
                    for (auto item : selection)
                        item.PatchComponent<TransformComponent>([](auto& c) { c.RenderLayers = 0; });
                for (unsigned slot : layers.Order)
                {
                    if (layers.Names[slot].empty())
                        continue;
                    uint32_t bit     = 1u << slot;
                    bool     checked = (effective & bit) != 0;
                    bool     mixed   = std::any_of(selection.begin(), selection.end(), [&](Entity item) {
                        return bool(GetScene()->EffectiveRenderLayers(item) & bit) != checked;
                    });
                    ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, mixed);
                    if (ImGui::Checkbox(layers.Names[slot].c_str(), &checked))
                        for (auto item : selection)
                        {
                            uint32_t mask = GetScene()->EffectiveRenderLayers(item);
                            item.PatchComponent<TransformComponent>(
                                [&](auto& c) { c.RenderLayers = checked ? mask | bit : mask & ~bit; });
                        }
                    ImGui::PopItemFlag();
                }
                ImGui::EndPopup();
            }
            ImGui::SameLine();
        }
        char       name[256] = {};
        const auto label     = EntityLabel(entity);
        // A part of a mesh shows what it is; its stored name is the key it is found by.
        const bool key = label != tag ||
                         (entity.HasComponent<PrefabOwnedComponent>() &&
                          !GetScene()->GetPrefabInstanceRoot(entity).GetComponent<PrefabInstanceComponent>().Authored);
        label.copy(name, sizeof(name) - 1);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputText("##Name", name, sizeof(name), key ? ImGuiInputTextFlags_ReadOnly : 0) && !key)
            entity.PatchComponent<TagComponent>([&](auto& value) { value.Tag = name; });
        if (key && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tag.c_str());
        // With several entities selected, Properties edits the primary one (the last clicked).
        if (ImGui::IsItemActive())
            Editing = {uint64_t(entity.GetUUID()), "TagComponent", ImGui::GetFrameCount()};
        if (const size_t count = m_Hierarchy.SelectionSize(); count > 1)
            ImGui::TextColored(EditorTheme::Colors().AccentHover, ICON_FA_LAYER_GROUP "  %zu selected  |  editing %s", count,
                               label.c_str());
        DrawPrefabPart(entity);
        if (entity.HasComponent<IDComponent>())
        {
            const auto id = std::to_string(static_cast<uint64_t>(entity.GetUUID()));
            const float room  = ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize("ID " ICON_FA_COPY).x -
                                2 * ImGui::GetStyle().FramePadding.x - ImGui::GetStyle().ItemSpacing.x;
            const auto  shown = FileCard::Ellipsis(id, room);
            ImGui::TextDisabled("ID %s", shown.c_str());
            if (shown != id && ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", id.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton(ICON_FA_COPY "##CopyID"))
                ImGui::SetClipboardText(id.c_str());
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Copy the entity ID");
        }
    }

    template<class T, class M>
    static T* SortingOwnerType(M T::*);

    static void DrawSorting(Entity entity, const ComponentEntry& component, const std::vector<Entity>& selection)
    {
        const auto& type     = component.Type;
        const bool  sprite   = type == typeid(SpriteRendererComponent);
        const bool  mask     = type == typeid(SpriteMaskComponent);
        const bool  group    = type == typeid(SortingGroupComponent);
        const bool  line     = type == typeid(LineComponent) || type == typeid(TrailComponent);
        const bool  camera   = type == typeid(CameraComponent);
        const bool  receives = sprite || type == typeid(TilemapComponent) || type == typeid(TextComponent) ||
                               type == typeid(ParticleSystemComponent);
        if (!camera && !mask && !group && !line && !receives && type != typeid(MeshComponent) &&
            type != typeid(EditableMeshComponent) && type != typeid(UIWorldComponent))
            return;
        if (!PropertyGrid::BeginGroup(mask ? "Coverage" : "Sorting"))
            return;
        const auto edit = [&](auto member, auto widget) {
            auto field = [&](Entity item) -> decltype(auto) {
                using Owner = std::remove_pointer_t<decltype(SortingOwnerType(member))>;
                if constexpr (std::is_same_v<Owner, SpriteRendererComponent>)
                    if (mask)
                        return (item.GetComponent<SpriteMaskComponent>().*member);
                return (item.GetComponent<Owner>().*member);
            };
            auto       value = field(entity);
            const bool mixed = std::any_of(selection.begin(), selection.end(), [&](Entity item) {
                return item && component.Has(item) && field(item) != value;
            });
            if (widget(value, mixed))
                for (auto item : selection)
                    if (item && component.Has(item))
                    {
                        using Owner      = std::remove_pointer_t<decltype(SortingOwnerType(member))>;
                        const auto patch = [&](auto& data) { data.*member = value; };
                        if constexpr (std::is_same_v<Owner, SpriteRendererComponent>)
                            if (mask)
                            {
                                item.PatchComponent<SpriteMaskComponent>(patch);
                                continue;
                            }
                        item.PatchComponent<Owner>(patch);
                    }
        };
        const auto layer = [](const char* label) {
            return [label](uint32_t& id, bool mixed) {
                const auto& settings = KansFileSystem::Sorting();
                bool        changed  = false;
                if (PropertyGrid::Row(label) &&
                    ImGui::BeginCombo((std::string("##") + label).c_str(),
                                      mixed ? "Mixed" : settings.Layers[settings.Rank(id)].Name.c_str()))
                {
                    for (const auto& entry : settings.Layers)
                        if (ImGui::Selectable(entry.Name.c_str(), !mixed && entry.ID == id))
                            id = entry.ID, changed = true;
                    ImGui::EndCombo();
                }
                return changed;
            };
        };
        const auto order = [group](int& value, bool mixed) {
            if (!PropertyGrid::Row(group ? "Group order" : "Order"))
                return false;
            if (!mixed)
                return ImGui::InputInt("##Order", &value);
            char input[32] {};
            if (!ImGui::InputTextWithHint("##Order", "Mixed", input, sizeof(input), ImGuiInputTextFlags_CharsDecimal))
                return false;
            const auto end    = input + std::strlen(input);
            const auto parsed = std::from_chars(input, end, value);
            return parsed.ec == std::errc {} && parsed.ptr == end;
        };
        const auto choices = [](const char* label, const char* const* names, int count, int& value, bool mixed) {
            bool changed = false;
            if (PropertyGrid::Row(label) &&
                ImGui::BeginCombo((std::string("##") + label).c_str(),
                                  !mixed && value >= 0 && value < count ? names[value] : "Mixed"))
            {
                for (int i = 0; i < count; ++i)
                    if (ImGui::Selectable(names[i], !mixed && value == i))
                    {
                        value   = i;
                        changed = true;
                    }
                ImGui::EndCombo();
            }
            return changed;
        };
        const auto interaction = [&](int& value, bool mixed) {
            const char* options[] = {"None", "Visible inside", "Visible outside"};
            return choices("Mask", options, 3, value, mixed);
        };
        if (camera)
        {
            edit(&TransformComponent::SortingOverride, [&](int& mode, bool mixed) {
                const char* modes[] = {"Project", "Distance", "View depth", "Custom axis"};
                return choices("Sort by", modes, 4, mode, mixed);
            });
            if (entity.GetComponent<TransformComponent>().SortingOverride == 3)
                edit(&TransformComponent::SortingAxis,
                     [](auto& axis, bool) { return PropertyGrid::Vec3("Axis", axis, 0, .01f); });
        }
        else if (mask)
        {
            edit(&SpriteRendererComponent::MaskThreshold, [](float& v, bool mixed) {
                if (!mixed)
                    return PropertyGrid::Float("Threshold", v, .01f, 0, 1, "%.2f");
                char input[32] {};
                if (!PropertyGrid::Row("Threshold") ||
                    !ImGui::InputTextWithHint("##Threshold",
                                              "Mixed",
                                              input,
                                              sizeof(input),
                                              ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_EnterReturnsTrue))
                    return false;
                const auto end    = input + std::strlen(input);
                const auto parsed = std::from_chars(input, end, v);
                return parsed.ec == std::errc {} && parsed.ptr == end && v >= 0 && v <= 1;
            });
            edit(&SpriteRendererComponent::LimitMask, [](bool& v, bool mixed) {
                ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, mixed);
                const bool changed = PropertyGrid::Checkbox("Limit layers", v);
                ImGui::PopItemFlag();
                return changed;
            });
            if (entity.GetComponent<SpriteMaskComponent>().LimitMask)
            {
                edit(&SpriteRendererComponent::MaskFrom, layer("From"));
                edit(&SpriteRendererComponent::MaskTo, layer("To"));
            }
        }
        else if (group)
        {
            edit(&SortingGroupComponent::SortingLayer, layer("Layer"));
            edit(&SortingGroupComponent::SortingOrder, order);
        }
        else if (line)
        {
            if (type == typeid(LineComponent))
            {
                edit(static_cast<uint32_t LineComponent::*>(&RibbonStyle::SortingLayer), layer("Layer"));
                edit(static_cast<int LineComponent::*>(&RibbonStyle::SortingOrder), order);
                edit(static_cast<int LineComponent::*>(&RibbonStyle::MaskInteraction), interaction);
            }
            else
            {
                edit(static_cast<uint32_t TrailComponent::*>(&RibbonStyle::SortingLayer), layer("Layer"));
                edit(static_cast<int TrailComponent::*>(&RibbonStyle::SortingOrder), order);
                edit(static_cast<int TrailComponent::*>(&RibbonStyle::MaskInteraction), interaction);
            }
        }
        else if (type == typeid(MeshComponent))
        {
            edit(&MeshComponent::SortingLayer, layer("Layer"));
            edit(&MeshComponent::SortingOrder, order);
        }
        else if (type == typeid(EditableMeshComponent))
        {
            edit(&EditableMeshComponent::SortingLayer, layer("Layer"));
            edit(&EditableMeshComponent::SortingOrder, order);
        }
        else if (type == typeid(TilemapComponent))
        {
            edit(&TilemapComponent::SortingLayer, layer("Layer"));
            edit(&TilemapComponent::SortingOrder, order);
            edit(&TilemapComponent::MaskInteraction, interaction);
        }
        else if (type == typeid(TextComponent))
        {
            edit(&TextComponent::SortingLayer, layer("Layer"));
            edit(&TextComponent::SortingOrder, order);
            edit(&TextComponent::MaskInteraction, interaction);
        }
        else if (type == typeid(UIWorldComponent))
        {
            edit(&UIWorldComponent::SortingLayer, layer("Layer"));
            edit(&UIWorldComponent::SortingOrder, order);
        }
        else if (type == typeid(ParticleSystemComponent))
        {
            edit(&ParticleSystemComponent::SortingLayer, layer("Layer"));
            edit(&ParticleSystemComponent::SortingOrder, order);
            edit(&ParticleSystemComponent::MaskInteraction, interaction);
        }
        else if (sprite)
        {
            edit(&SpriteRendererComponent::SortingLayer, layer("Layer"));
            edit(&SpriteRendererComponent::SortingOrder, order);
            edit(&SpriteRendererComponent::MaskInteraction, interaction);
            edit(&SpriteRendererComponent::SortByCentre, [&](bool& v, bool mixed) {
                if (!mixed)
                    return PropertyGrid::Checkbox("Use centre", v);
                const char* options[] = {"Off", "On"};
                int         index     = int(v);
                if (!choices("Use centre", options, 2, index, true))
                    return false;
                v = index != 0;
                return true;
            });
        }
        PropertyGrid::EndGroup();
    }

    void PropertiesPanel::DrawSection(Entity entity, const ComponentEntry& component)
    {
        Scene*     scene      = GetScene();
        const auto componentKey = SceneOperations::ComponentKey(component.Type);
        const auto selection    = GetSelection();
        auto       menu         = [&](const char* label, bool drawMenu) {
            if (!scene || componentKey.empty())
                return false;
            PrefabArgs                                      revert = PrefabArgs::array();
            std::vector<std::pair<std::string, PrefabArgs>> apply;
            std::map<std::string, std::string>              reasons;
            for (auto item : selection)
            {
                const auto* edit = ChangesOn(*scene, item);
                if (!edit)
                    continue;
                std::string path;
                for (const auto& field : edit->Fields)
                {
                    if (field.Path.empty() || field.Path.front() != componentKey)
                        continue;
                    if (!label)
                    {
                        path = componentKey;
                        break;
                    }
                    if (field.Path.size() < 2 ||
                        (std::strchr(label, '.') ? FieldPath(field) != label :
                                                   LabelKey(field.Path.back()) != LabelKey(label)))
                        continue;
                    if (!path.empty())
                    {
                        path.clear();
                        break;
                    }
                    path = FieldPath(field);
                }
                if (edit->LocalTransform && componentKey == "TransformComponent" &&
                    item.HasComponent<PrefabOwnedComponent>())
                {
                    const auto& owned = item.GetComponent<PrefabOwnedComponent>();
                    auto        owner = scene->GetEntityByUUID(owned.Instance);
                    const auto& nodes = owner.GetComponent<PrefabInstanceComponent>().Nodes;
                    if (!label)
                        path = componentKey;
                    else if (auto state = nodes.find(owned.NodeKey); state != nodes.end())
                    {
                        const auto&       base = state->second.BaseTransform;
                        const auto&       here = *edit->LocalTransform;
                        const std::string name(label);
                        if ((name == "Position" && here.Position != base.Position) ||
                            (name == "Rotation" && here.Rotation != base.Rotation) ||
                            (name == "Scale" && here.Scale != base.Scale))
                            path = componentKey + "." + name;
                    }
                }
                if (!edit->Materials.empty() && componentKey == "MeshComponent")
                {
                    if (!label && !drawMenu)
                        return true;
                    for (const auto& pair : edit->Materials)
                    {
                        auto slot = componentKey + ".Materials." + std::to_string(pair.first);
                        if (label && slot == label)
                            path = slot;
                        if (!label)
                            revert.push_back(ChangeStep(*scene,
                                                        scene->GetPrefabInstanceRoot(item),
                                                        item.GetComponent<PrefabOwnedComponent>().NodeKey,
                                                        slot,
                                                        {}));
                    }
                }
                if (path.empty())
                    continue;
                if (!drawMenu)
                    return true;
                auto              levels = PrefabLevels(*scene, item);
                const std::string key =
                    item == levels.front() ? "@" : item.GetComponent<PrefabOwnedComponent>().NodeKey;
                revert.push_back(ChangeStep(*scene, levels.front(), key, path, {}));
                if (!levels.front().GetComponent<PrefabInstanceComponent>().Authored)
                    continue;
                for (auto level : levels)
                {
                    const auto& link = level.GetComponent<PrefabInstanceComponent>();
                    if (!link.Definition || link.Missing)
                        continue;
                    const auto name = "Apply to Prefab \"" + PrefabName(level) + "\"##" + link.Prefab.ToString();
                    auto       group =
                        std::find_if(apply.begin(), apply.end(), [&](const auto& pair) { return pair.first == name; });
                    if (group == apply.end())
                        group = apply.emplace(apply.end(), name, PrefabArgs::array());
                    for (const auto& field : edit->Fields)
                        if (!field.Path.empty() && field.Path.front() == componentKey &&
                            (!label || FieldPath(field) == path) && reasons[name].empty())
                            reasons[name] = ApplyReason(*scene, level, field);
                    group->second.push_back(ChangeStep(*scene, levels.front(), key, path, level));
                }
            }
            if (revert.empty())
                return false;
            auto action = [&](const char* name, const PrefabArgs& steps) {
                CaptureControls::Record(name);
                if (ImGui::MenuItem(name))
                    m_ChangeCommand = [this, steps] {
                        if (m_Hierarchy.PrefabCommand)
                            m_Hierarchy.PrefabCommand("batch", {{"steps", steps}});
                    };
            };
            action("Revert to Prefab", revert);
            for (const auto& group : apply)
            {
                const auto& reason = reasons[group.first];
                ImGui::BeginDisabled(!reason.empty());
                action(group.first.c_str(), group.second);
                ImGui::EndDisabled();
                if (!reason.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("%s", reason.c_str());
            }
            return true;
        };
        const bool changed = menu(nullptr, false);
        if (!component.Has(entity))
        {
            PropertyGrid::CardOptions removed;
            removed.Overridden = true;
            removed.Menu       = [&] { menu(nullptr, true); };
            const auto title   = component.Name + " (removed)";
            if (PropertyGrid::BeginCard(component.Name.c_str(), component.Icon, title.c_str(), removed))
                ImGui::TextDisabled("Removed in this scene");
            PropertyGrid::EndCard();
            return;
        }
        const bool overridden = changed || (scene && component.Overridden && component.Overridden(entity, *scene));
        bool       remove     = false;
        PropertyGrid::CardOptions options;
        // A prefab part's card that carries an override gets the accent bar, as the Hierarchy tints it.
        options.Overridden = overridden;
        options.Note       = overridden ? "Overridden" : nullptr;
        options.Menu       = [&] {
            const auto cancelPicks = [&] {
                for (auto it = m_FilePicks.begin(); it != m_FilePicks.end();)
                {
                    const auto& [playing, owner, field] = it->first;
                    if (playing == m_Playing && owner == uint64_t(entity.GetUUID()) && it->second.Component == component.Type)
                        it = m_FilePicks.erase(it);
                    else
                        ++it;
                }
            };
            bool any = changed && menu(nullptr, true);
            if (component.Type == typeid(ScriptComponent) && EditScript)
            {
                const auto& entries = entity.GetComponent<ScriptComponent>().Entries;
                for (const auto& script : entries)
                {
                    ImGui::PushID(&script);
                    if (ImGui::MenuItem(
                            ("Edit script  " + script.ClassName).c_str(), nullptr, false, !script.ClassName.empty()))
                        EditScript(script.ClassName);
                    ImGui::PopID();
                    any = true;
                }
            }
            const bool canReset = component.Reset &&
                                  !(component.Type == typeid(PrefabInstanceComponent) && entity.HasComponent<PrefabOwnedComponent>());
            if (canReset && ImGui::MenuItem(ICON_FA_ROTATE_RIGHT "  Reset"))
            {
                cancelPicks();
                component.Reset(entity);
            }
            any |= canReset;
            if (component.Copy)
            {
                if (ImGui::MenuItem(ICON_FA_COPY "  Copy values"))
                {
                    m_Clipboard     = component.Copy(entity);
                    m_ClipboardType = component.Type;
                }
                if (ImGui::MenuItem(ICON_FA_PASTE "  Paste values", nullptr, false,
                                    component.Paste && m_ClipboardType == component.Type))
                {
                    cancelPicks();
                    component.Paste(entity, m_Clipboard);
                }
                any = true;
            }
            if (!changed && component.Revert &&
                ImGui::MenuItem(ICON_FA_ROTATE_LEFT "  Revert to prefab", nullptr, false, overridden))
            {
                cancelPicks();
                component.Revert(entity, *scene);
            }
            any |= overridden;
            const bool removable = component.CanRemove && component.CanRemove(entity);
            if (removable)
            {
                if (any)
                    ImGui::Separator();
                if (ImGui::MenuItem(ICON_FA_TRASH "  Remove Component"))
                {
                    cancelPicks();
                    remove = true;
                }
            }
            if (!removable && component.Type == typeid(AnimatorComponent))
                ImGui::TextDisabled("This model needs its Animator.");
            else if (!any && !removable)
                ImGui::TextDisabled("No actions");
        };
        if (PropertyGrid::BeginCard(component.Name.c_str(), component.Icon, component.Name.c_str(), options))
        {
            ImGui::BeginGroup();
            m_DrawnComponent = component.Type;
            if (changed)
                PropertyGrid::SetChangeMenu(menu);
            if (component.Draw)
                component.Draw(entity, *this);
            else
                ImGui::TextDisabled("This component has no editable fields.");
            DrawSorting(entity, component, selection);
            PropertyGrid::SetChangeMenu({});
            m_DrawnComponent = typeid(void);
            ImGui::EndGroup();
            if (ImGui::IsItemActive())
                Editing = {uint64_t(entity.GetUUID()), SceneOperations::ComponentKey(component.Type), ImGui::GetFrameCount()};
        }
        PropertyGrid::EndCard();
        if (remove)
            component.Remove(entity);
    }

    void PropertiesPanel::DrawAddComponent(Entity entity)
    {
        if (entity.HasComponent<MissingPluginComponents>())
            for (const auto& [name, payload] : entity.GetComponent<MissingPluginComponents>().Values)
                ImGui::TextWrapped("%s", MissingPluginLabel(name, payload.first).c_str());
        const auto& components = ComponentRegistry::Get().Entries();
        const auto  addable    = [&](const ComponentEntry& c) {
            return c.Add && !c.Has(entity) && (!c.CanAdd || c.CanAdd(entity));
        };
        const bool available = NewScript || AddScript || std::any_of(components.begin(), components.end(), addable);
        ImGui::BeginDisabled(!available);
        if (ImGui::Button(ICON_FA_PLUS "  Add Component", {-FLT_MIN, 0.0f}))
            ImGui::OpenPopup("##AddComponent");
        ImGui::EndDisabled();
        const ImVec2 top = ImGui::GetItemRectMin();
        const ImVec2 bottom = ImGui::GetItemRectMax();
        const auto* viewport = ImGui::GetWindowViewport();
        const float width = std::min(bottom.x - top.x, viewport->Size.x);
        const float x = std::clamp(top.x, viewport->Pos.x, viewport->Pos.x + viewport->Size.x - width);
        const float below = viewport->Pos.y + viewport->Size.y - bottom.y;
        const float above = top.y - viewport->Pos.y;
        const bool flip = below < 400.0f && above > below;
        const float height = std::min(400.0f, flip ? above : below);
        ImGui::SetNextWindowViewport(viewport->ID);
        ImGui::SetNextWindowPos({x, flip ? top.y : bottom.y}, ImGuiCond_Always, {0, flip ? 1.0f : 0.0f});
        ImGui::SetNextWindowSizeConstraints({width, 0.0f}, {width, height});
        if (!ImGui::BeginPopup("##AddComponent"))
            return;
        if (Picker::Filter() || ImGui::IsWindowAppearing())
            ScriptError.clear();
        // Grouped by category, in the order the categories first appear.
        std::vector<std::string> categories;
        for (const auto& c : components)
            if (std::find(categories.begin(), categories.end(), c.Category) == categories.end())
                categories.push_back(c.Category);
        for (const auto& category : categories)
        {
            bool heading = false;
            for (const auto& c : components)
            {
                if (c.Category != category || !addable(c) || !Picker::Matches(c.Name))
                    continue;
                if (!heading)
                {
                    ImGui::Separator();
                    ImGui::TextDisabled("%s", category.c_str());
                    heading = true;
                }
                if (Picker::Row((std::string(c.Icon) + "  " + c.Name).c_str(), false))
                {
                    if (!PhysicsEditing::AddPrimitiveCollider(*GetScene(), entity, c.Type))
                        c.Add(entity);
                    ImGui::CloseCurrentPopup();
                }
            }
        }
        if (AddScript && ScriptClasses)
        {
            ImGui::Separator();
            ImGui::TextDisabled("Scripts");
            if (auto name = ScriptList(ScriptClasses(), Picker::Text(), {}); !name.empty())
                AddScript(name);
        }
        if(NewScript)NewScriptItem(*this,Picker::Text());
        ImGui::EndPopup();
    }

    // ---------------------------------------------------------------------- prefab parts

    void PropertiesPanel::DrawPrefabPart(Entity entity)
    {
        auto&      scene  = *GetScene();
        const auto levels = PrefabLevels(scene, entity);
        if (levels.empty())
            return;
        auto        root  = levels.front();
        const auto& link  = root.GetComponent<PrefabInstanceComponent>();
        const bool  inner = root != entity;
        const auto  name  = PrefabName(root);
        const auto* local = ChangesOn(scene, entity);
        const auto& added = m_Hierarchy.AddedObjects(root.GetUUID());
        size_t      count = link.Authored && !inner ? added.size() : 0;
        if (inner)
            count = local ? ChangeCount(*local) : 0;
        else
            for (const auto& [key, edit] : link.Overrides)
                count += ChangeCount(edit);
        const auto changes = "Changes (" + std::to_string(count) + ")";
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(EditorTheme::Px(4), ImGui::GetStyle().ItemSpacing.y));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(EditorTheme::Px(3), 0));
        const bool  narrow  = ImGui::GetContentRegionAvail().x < ImGui::GetFontSize() * 15;
        const auto  action  = inner ? ICON_FA_ARROW_UP : narrow ? ICON_FA_FOLDER_OPEN : "Open";
        const float fixed   = ImGui::CalcTextSize(action).x + ImGui::CalcTextSize(changes.c_str()).x +
                              ImGui::GetStyle().FramePadding.x * 6 + ImGui::GetStyle().ItemSpacing.x * 3;
        const bool  compact = ImGui::GetContentRegionAvail().x < fixed + ImGui::CalcTextSize("Prefab   Coin").x;
        ImGui::TextDisabled("%s", compact ? ICON_FA_CUBES : inner ? "Part of" : "Prefab");
        ImGui::SameLine();
        const float available = ImGui::GetContentRegionAvail().x - fixed + ImGui::GetStyle().ItemSpacing.x;
        if (link.Missing)
            ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().Warning);
        if (ImGui::Button((FileCard::Ellipsis(name, available) + "##Source").c_str(),
                          {std::max(1.f, available + ImGui::GetStyle().FramePadding.x * 2), 0}) &&
            m_Hierarchy.ShowPrefab)
            m_Hierarchy.ShowPrefab(link.Prefab);
        if (link.Missing)
            ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s%s", link.Missing ? "Missing prefab: " : "", name.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton(action))
        {
            if (inner)
                m_Hierarchy.SetSelected(root);
            else if (m_Hierarchy.OpenPrefab)
                m_Hierarchy.OpenPrefab(root);
        }
        if ((inner || narrow) && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", inner ? "Select instance" : "Open prefab");
        ImGui::SameLine();
        CaptureControls::Record(changes.c_str());
        if (ImGui::SmallButton(changes.c_str()))
        {
            m_ChangeSearch.fill(0);
            ImGui::OpenPopup("##Changes");
        }
        ImGui::PopStyleVar(2);
        ImGui::SetNextWindowSize({EditorTheme::Px(490), 0});
        if (!ImGui::BeginPopup("##Changes"))
            return;

        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##Search", "Search changes", m_ChangeSearch.data(), m_ChangeSearch.size());
        std::vector<ChangeLine> rows;
        auto                    collect = [&](auto&& self, Entity owner, const auto& overrides) -> void {
            for (const auto& [key, edit] : overrides)
            {
                Entity part = key == "@" ? owner : scene.GetEntityByUUID(Scene::PrefabEntityUUID(owner.GetUUID(), key));
                if (inner && part != entity)
                    continue;
                const auto& nodes = owner.GetComponent<PrefabInstanceComponent>().Nodes;
                const auto  state = nodes.find(key);
                if (!edit.Fields.empty())
                {
                    for (const auto& field : edit.Fields)
                    {
                        bool lost   = state == nodes.end();
                        auto base   = lost ? std::string() : PrefabFieldBase(state->second, field, lost);
                        auto path   = FieldPath(field);
                        auto before = base.empty() ? PrefabChangeValue {"Added"} :
                                                     DescribePrefabValue(scene, m_AssetChoices, path, base);
                        auto after  = field.Value.empty() ?
                                          PrefabChangeValue {"Removed"} :
                                          DescribePrefabValue(scene, m_AssetChoices, path, field.Value);
                        rows.push_back({owner,
                                        part,
                                        key,
                                        std::move(path),
                                        before.Text + " " ICON_FA_ARROW_RIGHT " " + after.Text,
                                        lost,
                                        &field,
                                        std::move(base),
                                        before.Color,
                                        after.Color});
                    }
                }
                else if (!edit.Removed && (edit.LocalTransform || !edit.Materials.empty()))
                {
                    if (edit.LocalTransform)
                        rows.push_back({owner, part, key, "TransformComponent", "Transform changed", !part});
                    for (const auto& [slot, material] : edit.Materials)
                    {
                        std::string base = "Default";
                        if (state != nodes.end() && slot < state->second.BaseMesh.Materials.size())
                            base = MaterialName(state->second.BaseMesh.Materials[slot]);
                        rows.push_back({owner,
                                        part,
                                        key,
                                        "MeshComponent.Materials." + std::to_string(slot),
                                        base + " " ICON_FA_ARROW_RIGHT " " + MaterialName(material),
                                        !part});
                    }
                }
                else if (edit.Nested.empty())
                    rows.push_back(
                        {owner, part, key, {}, edit.Removed ? "Removed" : "Part changed", !part && !edit.Removed});
                if (part && part.HasComponent<PrefabInstanceComponent>())
                    self(self, part, edit.Nested);
            }
        };
        collect(collect, root, link.Overrides);
        if (link.Authored && !inner)
            for (auto id : added)
                if (auto object = scene.GetEntityByUUID(id))
                    rows.push_back({root, object, {}, {}, "Added object"});
        std::stable_partition(rows.begin(), rows.end(), [](const ChangeLine& row) { return !row.Lost; });
        auto queue = [&](PrefabArgs step) {
            m_ChangeCommand = [this, step] {
                if (m_Hierarchy.PrefabCommand)
                    m_Hierarchy.PrefabCommand("batch", {{"steps", PrefabArgs::array({step})}});
            };
        };
        std::vector<std::pair<std::string, const ChangeLine*>> visible;
        std::string                                            previous;
        bool                                                   lost = false;
        std::string                                            applyAllReason;
        for (const auto& row : rows)
        {
            lost |= row.Lost;
            if (row.Field && applyAllReason.empty() && !row.Lost)
                applyAllReason = ApplyReason(scene, root, *row.Field);
            auto group = row.Lost ? "Lost targets" : row.Part ? EntityLabel(row.Part) : row.Key;
            auto label = PrefabFieldLabel(row.Path) + "  " + row.Value;
            std::replace(label.begin(), label.end(), '\n', ' ');
            if (m_ChangeSearch[0] && !ImStristr((group + " " + label).c_str(), nullptr, m_ChangeSearch.data(), nullptr))
                continue;
            if (row.Key.empty())
            {
                label = "+ " + group;
                previous.clear();
            }
            else if (previous != group)
                visible.emplace_back(previous = group, nullptr);
            visible.emplace_back(label, &row);
        }
        if (visible.empty())
            ImGui::TextDisabled("No matching changes");
        else
        {
            ImGui::BeginChild("##List",
                              {0, ImGui::GetFrameHeightWithSpacing() * float(std::min<size_t>(12, visible.size()))});
            ImGuiListClipper clipper;
            clipper.Begin(int(visible.size()), ImGui::GetFrameHeightWithSpacing());
            while (clipper.Step())
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                {
                    const auto& [text, row] = visible[i];
                    ImGui::PushID(i);
                    ImGui::AlignTextToFramePadding();
                    if (!row)
                        ImGui::TextColored(EditorTheme::Colors().Accent, "%s", text.c_str());
                    else
                    {
                        const float width = ImGui::GetContentRegionAvail().x - EditorTheme::Px(125);
                        if (row->Before && row->After)
                        {
                            ImGui::BeginGroup();
                            ImGui::TextUnformatted(PrefabFieldLabel(row->Path).c_str());
                            ImGui::SameLine();
                            constexpr auto flags = ImGuiColorEditFlags_NoDragDrop | ImGuiColorEditFlags_NoTooltip;
                            ImGui::ColorButton("##Before", *row->Before, flags);
                            ImGui::SameLine();
                            ImGui::TextUnformatted(ICON_FA_ARROW_RIGHT);
                            ImGui::SameLine();
                            ImGui::ColorButton("##After", *row->After, flags);
                            ImGui::EndGroup();
                        }
                        else if (!DrawCurveChange(*row))
                            ImGui::TextUnformatted(FileCard::Ellipsis(text, width).c_str());
                        if (ImGui::IsItemHovered())
                        {
                            if (ImGui::BeginTooltip())
                            {
                                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 36);
                                ImGui::TextUnformatted(row->Path.c_str());
                                ImGui::TextUnformatted(row->Value.c_str());
                                ImGui::PopTextWrapPos();
                                ImGui::EndTooltip();
                            }
                            if (row->Part)
                                m_HoveredChange = row->Part.GetUUID();
                        }
                        ImGui::SameLine(width);
                        CaptureControls::Record("Revert change");
                        if (ImGui::Button("Revert"))
                        {
                            if (row->Key.empty())
                                queue({{"op", "delete"}, {"entity", ObjectNumber(row->Part)}});
                            else
                                queue(ChangeStep(scene, row->Owner, row->Key, row->Path, {}));
                        }
                        if (!row->Lost && link.Definition && !link.Missing)
                        {
                            ImGui::SameLine();
                            const auto reason = row->Field ? ApplyReason(scene, root, *row->Field) : std::string();
                            ImGui::BeginDisabled(!reason.empty());
                            if (ImGui::Button("Apply"))
                            {
                                auto step = ChangeStep(scene, row->Owner, row->Key, row->Path, root);
                                if (row->Key.empty())
                                    step["addition"] = ObjectNumber(row->Part);
                                queue(step);
                            }
                            ImGui::EndDisabled();
                            if (!reason.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                                ImGui::SetTooltip("%s", reason.c_str());
                        }
                    }
                    ImGui::PopID();
                }
            ImGui::EndChild();
        }
        if (count)
        {
            const std::string key = inner ? entity.GetComponent<PrefabOwnedComponent>().NodeKey : "";
            if (ImGui::Button(inner ? "Revert part" : "Revert All"))
            {
                if (link.Authored || inner)
                    queue(ChangeStep(scene, root, key, {}, {}));
                else
                {
                    auto steps = PrefabArgs::array();
                    for (const auto& pair : link.Overrides)
                        steps.push_back(ChangeStep(scene, root, pair.first, {}, {}));
                    m_ChangeCommand = [this, steps] {
                        if (m_Hierarchy.PrefabCommand)
                            m_Hierarchy.PrefabCommand("batch", {{"steps", steps}});
                    };
                }
            }
            if (!lost && link.Definition && !link.Missing)
            {
                ImGui::SameLine();
                ImGui::BeginDisabled(!applyAllReason.empty());
                const auto action = "Apply All to \"" + name + "\"";
                if (ImGui::Button(FileCard::Ellipsis(
                                      action, ImGui::GetContentRegionAvail().x - 2 * ImGui::GetStyle().FramePadding.x)
                                      .c_str()))
                    queue(ChangeStep(scene, root, key, {}, root));
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("%s", applyAllReason.empty() ? action.c_str() : applyAllReason.c_str());
            }
        }
        if (m_ChangeCommand)
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // ---------------------------------------------------------------------- pickers

    bool PropertiesPanel::AssetPicker(const char* label, AssetType type, AssetID& id)
    {
        return AssetPickerFor(m_Hierarchy.GetSelected(), label, type, id);
    }

    bool PropertiesPanel::FilteredAssetPicker(const char*                                              label,
                                              AssetType                                                type,
                                              AssetID&                                                 id,
                                              const std::function<bool(const std::filesystem::path&)>& accept)
    {
        if (!PropertyGrid::Row(label))
            return false;
        return AssetCombo(label, type, id, accept);
    }

    void PropertiesPanel::ClearPendingPicks()
    {
        for (const auto& entry : m_FilePicks)
            CORE_WARN("Scene changed before assigning {}", entry.second.File.SourcePath.generic_u8string());
        m_FilePicks.clear();
        m_DeferredEdit = false;
        m_Playing      = false;
    }

    void PropertiesPanel::SetPlaying(bool playing)
    {
        if (m_Playing == playing)
            return;
        m_Playing = playing;
        // Stop restores the edit-time snapshot with fresh entity handles. Only those
        // picks that belonged to that snapshot should follow their UUIDs across Stop.
        Scene* scene = GetScene();
        for (auto it = m_FilePicks.begin(); it != m_FilePicks.end();)
        {
            const auto& [runtime, owner, field] = it->first;
            auto&       pick = it->second;
            const Entity entity = scene && owner ? scene->GetEntityByUUID(UUID(owner)) : Entity {};
            if (runtime || pick.Owner != scene || (owner && !entity) ||
                (playing && pick.Handle != static_cast<entt::entity>(entity)))
                it = m_FilePicks.erase(it);
            else
            {
                pick.Handle = static_cast<entt::entity>(entity);
                ++it;
            }
        }
    }

    bool PropertiesPanel::AssetCombo(const char*                                              label,
                                     AssetType                                                type,
                                     AssetID&                                                 id,
                                     const std::function<bool(const std::filesystem::path&)>& accept)
    {
        return AssetComboFor(m_Hierarchy.GetSelected(), label, type, id, accept);
    }

    bool PropertiesPanel::AssetPickerFor(Entity owner, const char* label, AssetType type, AssetID& id)
    {
        return PropertyGrid::Row(label) && AssetComboFor(owner, label, type, id, {});
    }

    static bool MatchesAssetType(AssetType requested, AssetType actual)
    {
        return requested == AssetType::None || requested == actual ||
               (requested == AssetType::Prefab && actual == AssetType::Model);
    }

    bool PropertiesPanel::AssetComboFor(Entity                                                   picked,
                                        const char*                                              label,
                                        AssetType                                                type,
                                        AssetID&                                                 id,
                                        const std::function<bool(const std::filesystem::path&)>& accept)
    {
        ImGui::PushID(label);
        bool        changed = false;
        std::string preview = id.IsValid() ? "(missing) " + id.ToString() : "(none)";
        if (type == AssetType::Material)
            if (auto builtin = GetSpriteMaterialAsset(id))
                preview = builtin->GetData().Name;
        if (type == AssetType::Sprite)
        {
            if (id.IsValid() && OpenSprite)
            {
                if (ImGui::SmallButton("Edit"))
                    OpenSprite(SourceOf(id));
                ImGui::SameLine();
                ImGui::SetNextItemWidth(-FLT_MIN);
            }
            if (auto missing = MissingSprites.find(id); missing != MissingSprites.end())
                preview = "(missing) " + missing->second;
            if (id.IsValid() && m_Thumbnail)
                if (auto texture = m_Thumbnail(id, 128))
                {
                    const float side = ImGui::GetFrameHeight();
                    ImGui::Image(static_cast<ImTextureID>(texture->GetImGuiTextureID()), {side, side}, {0, 1}, {1, 0});
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(-FLT_MIN);
                }
        }
        for (const auto& choice : m_AssetChoices)
            if (choice.ID == id)
                preview = AssetChoiceImport::Get().Label(choice);
        // A file chosen for what it holds: assigned once its import tells, when there is only one answer.
        const PickKey field {m_Playing, picked ? uint64_t(picked.GetUUID()) : 0, ImGui::GetID("##asset")};
        auto          pending = m_FilePicks.find(field);
        if (pending != m_FilePicks.end())
        {
            const auto& pick = pending->second;
            if (pick.Owner != GetScene() || pick.Handle != static_cast<entt::entity>(picked) ||
                pick.Component != m_DrawnComponent || pick.Type != type || pick.Original != id)
            {
                m_FilePicks.erase(pending);
                pending = m_FilePicks.end();
            }
        }
        if (pending != m_FilePicks.end())
        {
            const auto& file = pending->second.File;
            preview = AssetChoiceImport::Get().Label(file);
            std::vector<AssetID> held;
            for (const auto& choice : m_AssetChoices)
                if (MatchesAssetType(type, choice.Type) && choice.SourcePath == file.SourcePath)
                    held.push_back(choice.ID);
            if (!held.empty())
            {
                if (held.size() == 1)
                {
                    changed = held.front() != id;
                    id      = held.front();
                    m_DeferredEdit |= changed;
                }
                m_FilePicks.erase(pending);
            }
        }
        if (ImGui::BeginCombo("##asset", preview.c_str(), ImGuiComboFlags_HeightLarge))
        {
            Picker::Filter();
            if (type == AssetType::Material && !accept &&
                (m_DrawnComponent == typeid(SpriteRendererComponent) || m_DrawnComponent == typeid(TilemapComponent)))
            {
                if (Picker::None("(none)", !id.IsValid()))
                {
                    m_FilePicks.erase(field);
                    changed |= id.IsValid();
                    id = {};
                }
                for (auto key : {SpriteLitMaterialID(), SpriteUnlitMaterialID()})
                {
                    const auto& name = GetSpriteMaterialAsset(key)->GetData().Name;
                    if (Picker::Matches(name) && Picker::Row(name.c_str(), id == key))
                    {
                        m_FilePicks.erase(field);
                        changed |= id != key;
                        id = key;
                    }
                }
            }
            for (const auto& choice : m_AssetChoices)
            {
                if (!MatchesAssetType(type, choice.Type) || !Picker::Matches(choice.Name) ||
                    (accept && !accept(choice.SourcePath)))
                    continue;
                if ((choice.Type == AssetType::Prefab || choice.Type == AssetType::Sprite) && m_Thumbnail)
                {
                    const float side = ImGui::GetTextLineHeight() * 2;
                    const auto at = ImGui::GetCursorScreenPos();
                    ImGui::Dummy({side, side});
                    if (ImGui::IsItemVisible())
                    {
                        if (auto texture = m_Thumbnail(choice.ID, 128))
                            ImGui::GetWindowDrawList()->AddImage(
                                static_cast<ImTextureID>(uintptr_t(texture->GetImGuiTextureID())), at,
                                {at.x + side, at.y + side}, {0, 1}, {1, 0});
                        else
                            ImGui::GetWindowDrawList()->AddText(at, ImGui::GetColorU32(ImGuiCol_TextDisabled), ICON_FA_CUBES);
                    }
                    ImGui::SameLine();
                }
                const bool selected = choice.ID == id;
                if (AssetChoiceRow(choice, selected))
                {
                    m_FilePicks.erase(field);
                    changed |= !selected;
                    id      = choice.ID;
                }
            }
            if (const auto* file = AssetFileRows(type, [&](const std::string& name) {
                    return Picker::Matches(name) && !accept;
                }))
                m_FilePicks.insert_or_assign(field, FilePick {GetScene(), static_cast<entt::entity>(picked),
                                                             m_DrawnComponent, type, id, *file});
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered() && id.IsValid())
            ImGui::SetTooltip("%s\nDrop a source file here to replace it.", preview.c_str());
        // Accept a source file dragged from the content browser.
        if (ImGui::BeginDragDropTarget())
        {
            if (type == AssetType::Sprite)
                if (const auto* payload = Kans::AcceptPanelDrop("sprite_asset"))
                {
                    auto dropped =
                        AssetID::FromString(std::string(static_cast<const char*>(payload->Data), payload->DataSize));
                    if (dropped.IsValid())
                    {
                        m_FilePicks.erase(field);
                        changed |= id != dropped;
                        id = dropped;
                    }
                }
            if (const auto* payload = Kans::AcceptPanelDrop("asset_payload"))
                if (const AssetID dropped = ChoiceFor(std::filesystem::u8path(std::string(
                                                          static_cast<const char*>(payload->Data), payload->DataSize)),
                                                      type);
                    dropped.IsValid() && (!accept || accept(SourceOf(dropped))))
                {
                    m_FilePicks.erase(field);
                    changed |= dropped != id;
                    id      = dropped;
                    AssetChoiceImport::Get().Use(dropped);
                }
            ImGui::EndDragDropTarget();
        }
        ImGui::PopID();
        return changed;
    }

    std::string PropertiesPanel::MaterialName(AssetID material)
    {
        if (!material.IsValid())
            return "(default)";
        for (const auto& choice : m_AssetChoices)
            if (choice.ID == material)
                return AssetChoiceImport::Get().Label(choice);
        std::string name = material.ToString();
        if (m_Assets)
        {
            const auto status = m_Assets->Request<MaterialDataAsset>(material);
            if (status.IsReady())
                name = status.Asset->GetData().Name.empty() ? "(unnamed)" : status.Asset->GetData().Name;
            else if (status.State == AssetLoadState::Loading)
                name = "(loading)";
        }
        return name;
    }

    AssetID PropertiesPanel::ChoiceFor(const std::filesystem::path& file, AssetType type) const
    {
        std::error_code error;
        const auto      path = std::filesystem::weakly_canonical(file, error);
        if (error)
            return {};
        for (const auto& choice : m_AssetChoices)
            if (MatchesAssetType(type, choice.Type) && choice.SourcePath == path)
                return choice.ID;
        return {};
    }

    bool PropertiesPanel::MaterialPicker(const char* label, AssetID imported, AssetID current, AssetID& chosen)
    {
        return PropertyGrid::Row(label) && MaterialCombo(imported, current, chosen);
    }

    bool PropertiesPanel::MaterialCombo(AssetID imported, AssetID current, AssetID& chosen)
    {
        bool       picked     = false;
        const bool overridden = current != imported;
        if (overridden)
            ImGui::PushStyleColor(ImGuiCol_FrameBg, EditorTheme::Colors().Selection);
        const bool open = ImGui::BeginCombo("##material", MaterialName(current).c_str(), ImGuiComboFlags_HeightLarge);
        if (overridden)
            ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(overridden ? "Replaced; imported: %s" : "Imported material: %s",
                              MaterialName(imported).c_str());
        if (!open)
        {
            if (m_Assets && m_Imports && current.IsValid())
            {
                const auto material = m_Assets->Request<MaterialDataAsset>(current);
                if (material.IsReady())
                {
                    std::set<AssetID> shown;
                    for (const auto& binding : material.Asset->GetData().Textures)
                        if (binding.Semantic == uint32_t(MaterialTextureSemantic::Normal) &&
                            shown.insert(binding.Texture).second)
                            Widgets::NormalMapWarning(m_Assets, m_Imports, binding.Texture);
                }
            }
            return false;
        }
        Picker::Filter();
        if (Picker::None(("Imported: " + MaterialName(imported)).c_str(), !overridden))
        {
            chosen = {};
            picked = true;
        }
        ImGui::Separator();
        for (const auto& choice : m_AssetChoices)
        {
            if (choice.Type != AssetType::Material)
                continue;
            const auto& name = choice.Name;
            if (!Picker::Matches(name))
                continue;
            ImGui::PushID(choice.ID.ToString().c_str());
            if (AssetChoiceRow(choice, choice.ID == current))
            {
                chosen = choice.ID;
                picked = true;
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
        return picked;
    }

    Ref<Texture2D> PropertiesPanel::MaterialThumbnail(AssetID material)
    {
        return m_Thumbnail && material.IsValid() ? m_Thumbnail(material, 128) : nullptr;
    }

    Ref<Texture2D> PropertiesPanel::TexturePreview(AssetID texture)
    {
        return m_RenderAssets && texture.IsValid() ? m_RenderAssets->GetTexture(texture) : nullptr;
    }

    std::filesystem::path PropertiesPanel::SourceOf(AssetID asset) const
    {
        for (const auto& choice : m_AssetChoices)
            if (choice.ID == asset)
                return choice.SourcePath;
        return {};
    }

    bool PropertiesPanel::CanOpenMaterial(AssetID material)
    {
        return m_MaterialActions.Open && SourceOf(material).extension() == ".material";
    }

    void PropertiesPanel::OpenMaterial(AssetID material)
    {
        if (CanOpenMaterial(material))
            m_MaterialActions.Open(SourceOf(material));
    }

    void PropertiesPanel::RevealAsset(AssetID asset)
    {
        if (const auto file = SourceOf(asset); !file.empty() && m_MaterialActions.Reveal)
            m_MaterialActions.Reveal(file);
    }

    void PropertiesPanel::CreateMaterialInstance(AssetID parent, const SlotParts& parts)
    {
        if (const auto file = SourceOf(parent); !file.empty() && m_MaterialActions.CreateInstance)
            m_MaterialActions.CreateInstance(parent, file, parts);
    }

    AssetID PropertiesPanel::BrowserMaterial()
    {
        if (!m_BrowserSelection)
            return {};
        // The single selected material; several leave the choice open.
        AssetID found;
        for (const auto& file : m_BrowserSelection())
            if (file.extension() == ".material")
            {
                if (found.IsValid())
                    return {};
                found = ChoiceFor(file, AssetType::Material);
            }
        return found;
    }

    AssetID PropertiesPanel::AcceptMaterialDrop()
    {
        AssetID dropped;
        if (!ImGui::BeginDragDropTarget())
            return dropped;
        // Only materials light the row up; other files are left to the targets that take them.
        const auto* dragged = ImGui::GetDragDropPayload();
        if (dragged && dragged->IsDataType("asset_payload"))
        {
            const auto file =
                std::filesystem::u8path(std::string(static_cast<const char*>(dragged->Data), dragged->DataSize));
            if (file.extension() == ".material" && Kans::AcceptPanelDrop("asset_payload"))
            {
                dropped = ChoiceFor(file, AssetType::Material);
                AssetChoiceImport::Get().Use(dropped);
            }
        }
        ImGui::EndDragDropTarget();
        return dropped;
    }

    bool PropertiesPanel::IsSlotHighlighted(const SlotParts& parts)
    {
        return std::find(m_HighlightedSlots.begin(), m_HighlightedSlots.end(), parts) != m_HighlightedSlots.end();
    }

    void PropertiesPanel::ToggleSlotHighlight(const SlotParts& parts)
    {
        const auto found = std::find(m_HighlightedSlots.begin(), m_HighlightedSlots.end(), parts);
        if (found != m_HighlightedSlots.end())
            m_HighlightedSlots.erase(found);
        else if (!parts.empty())
            m_HighlightedSlots.push_back(parts);
    }

    void PropertiesPanel::ToggleSlotIsolate(const SlotParts& parts)
    {
        m_IsolatedSlot = IsSlotIsolated(parts) ? SlotParts {} : parts;
    }

    void PropertiesPanel::AppendSlotHighlights(ViewHighlights& highlights) const
    {
        if (uint64_t(m_HoveredChange))
            highlights.Selected.push_back(m_HoveredChange);
        const auto add = [&](const SlotParts& parts, glm::vec4 color) {
            for (const auto& [entity, slot] : parts)
                highlights.Highlights.push_back({entity, slot, color});
        };
        for (const auto& parts : m_HighlightedSlots)
            add(parts, Widgets::SlotPinnedColor);
        add(m_HoveredSlot, Widgets::SlotHoverColor);
        highlights.Isolate = m_IsolatedSlot;
    }
} // namespace Kans
