#include <imgui.h>
#include <algorithm>
#include "ComponentEditors.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Scene/Components.h"
#include "Kans3D/Scene/Scene.h"
#include "UI/EditorIcons.h"
#include "UI/PropertyGrid.h"

namespace Kans::ComponentEditors
{
    namespace
    {
        void ListEntities(Scene&                             scene,
                          Entity                             entity,
                          int                                depth,
                          uint64_t&                          id,
                          bool&                              changed,
                          const std::function<bool(Entity)>& accept)
        {
            const uint64_t uuid = uint64_t(entity.GetUUID());
            if (!accept || accept(entity))
            {
                ImGui::PushID(reinterpret_cast<const void*>(uuid));
                ImGui::Indent(float(depth) * 10.0f);
                const auto& name = entity.GetComponent<TagComponent>().Tag;
                if (ImGui::Selectable(name.c_str(), id == uuid))
                    id = uuid, changed = true;
                // The parent tells entities of the same name apart, as the root and a node of a model.
                const Entity      parent = scene.GetParent(entity);
                const std::string owner  = parent ? "in " + parent.GetComponent<TagComponent>().Tag : std::string();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
                    ImGui::SetTooltip("%s  %s", name.c_str(), owner.c_str());
                if (parent)
                {
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", owner.c_str());
                }
                ImGui::Unindent(float(depth) * 10.0f);
                ImGui::PopID();
            }
            for (Entity child : scene.GetChildren(entity))
                ListEntities(scene, child, depth + 1, id, changed, accept);
        }

        bool InputParameter(std::string& value)
        {
            char buffer[128] = {};
            value.copy(buffer, sizeof(buffer) - 1);
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (!ImGui::InputText("##parameter", buffer, sizeof(buffer)))
                return false;
            value = buffer;
            return true;
        }
    } // namespace

    bool EntityField(const char* label, uint64_t& id, Scene* scene)
    {
        return EntityField(label, id, scene, {}, "(none)");
    }

    bool EntityCombo(const char*                        label,
                     uint64_t&                          id,
                     Scene*                             scene,
                     const std::function<bool(Entity)>& accept,
                     const char*                        none,
                     const char*                        refused,
                     ImGuiTextFilter*                   search,
                     float                              reserve)
    {
        Entity      target  = scene && id ? scene->GetEntityByUUID(UUID(id)) : Entity {};
        std::string current = !id ? none : target ? target.GetComponent<TagComponent>().Tag : "(missing)";
        if (const Entity parent = target ? scene->GetParent(target) : Entity {};
            parent && parent.GetComponent<TagComponent>().Tag == current)
            current += " (in " + current + ")";
        if (target && accept && !accept(target))
            current += refused;
        bool changed = false;
        ImGui::PushID(label);
        // Keep the grid's width when it already reserved space for row controls.
        if (reserve > 0) ImGui::SetNextItemWidth(-reserve);
        // Long names end at the edge of the list (their tooltip shows them) instead of widening it.
        const auto& style = ImGui::GetStyle();
        ImGui::SetNextWindowSizeConstraints(
            {0, 0},
            {std::max(ImGui::CalcItemWidth(), EditorTheme::Px(420.0f)),
             ImGui::GetTextLineHeightWithSpacing() * 20 - style.ItemSpacing.y + style.WindowPadding.y * 2});
        if (ImGui::BeginCombo("##entity", current.c_str()))
        {
            static ImGuiTextFilter shared; // One list is open at a time.
            if (!search)
                search = &shared;
            if (ImGui::IsWindowAppearing())
            {
                search->Clear();
                ImGui::SetKeyboardFocusHere();
            }
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::InputTextWithHint("##Search", "Search hierarchy", search->InputBuf, sizeof(search->InputBuf)))
                search->Build();
            ImGui::Separator();
            if (ImGui::Selectable(none, id == 0))
                id = 0, changed = true;
            if (scene)
                for (Entity root : scene->GetRootEntities())
                    ListEntities(*scene, root, 0, id, changed, [&](Entity e) {
                        return (!accept || accept(e)) &&
                               search->PassFilter(e.GetComponent<TagComponent>().Tag.c_str());
                    });
            ImGui::EndCombo();
        }
        if (ImGui::BeginDragDropTarget())
        {
            if (const auto* payload = ImGui::AcceptDragDropPayload("entity_payload");
                payload && payload->DataSize == sizeof(uint64_t))
            {
                const uint64_t dropped = *static_cast<const uint64_t*>(payload->Data);
                Entity         entity  = scene ? scene->GetEntityByUUID(UUID(dropped)) : Entity {};
                if (!accept || (entity && accept(entity)))
                    id = dropped, changed = true;
            }
            ImGui::EndDragDropTarget();
        }
        ImGui::PopID();
        return changed;
    }

    bool EntityField(const char*                        label,
                     uint64_t&                          id,
                     Scene*                             scene,
                     const std::function<bool(Entity)>& accept,
                     const char*                        none,
                     ImGuiTextFilter*                   search)
    {
        return PropertyGrid::Row(label) && EntityCombo(label, id, scene, accept, none, "", search);
    }

    bool EntityActionField(const char* label, uint64_t& id, Scene* scene, const char* action)
    {
        if (!PropertyGrid::Row(label))
            return false;
        const auto& style   = ImGui::GetStyle();
        float       reserve = ImGui::CalcTextSize(action).x + 2 * style.FramePadding.x + style.ItemSpacing.x;
        EntityCombo(label, id, scene, {}, "(none)", "", nullptr, reserve);
        ImGui::SameLine();
        ImGui::BeginDisabled(!scene || !id || !scene->GetEntityByUUID(UUID(id)));
        bool pressed = ImGui::Button(action);
        ImGui::EndDisabled();
        return pressed;
    }

    void DrawMaterialParameterDrivers(Entity entity, ComponentUI& ui)
    {
        ImGui::TextDisabled("Writes a vec3/vec4 parameter of this model's materials every frame,\n"
                            "from another entity's transform (e.g. one attached to a bone).");
        entity.PatchComponent<MaterialParameterDriversComponent>([&](MaterialParameterDriversComponent& c) {
            const char* quantities[] = {"World position", "World forward (+Z)", "World up (+Y)", "World right (+X)"};
            for (size_t i = 0; i < c.Bindings.size(); ++i)
            {
                auto& binding = c.Bindings[i];
                ImGui::PushID(int(i));
                if (PropertyGrid::Begin("##Driver"))
                {
                    if (PropertyGrid::Row("Parameter", "A vec3 or vec4 uniform declared by the material's shader"))
                        InputParameter(binding.Parameter);
                    uint64_t source = uint64_t(binding.SourceEntity);
                    if (EntityField("Source", source, ui.GetScene()))
                        binding.SourceEntity = UUID(source);
                    int quantity = int(binding.Quantity);
                    if (PropertyGrid::Combo("Value", quantities, 4, quantity))
                        binding.Quantity = MaterialParameterQuantity(quantity);
                    PropertyGrid::End();
                }
                if (ImGui::SmallButton(ICON_FA_TRASH " Remove"))
                    c.Bindings.erase(c.Bindings.begin() + long(i)), --i;
                ImGui::Separator();
                ImGui::PopID();
            }
            if (ImGui::SmallButton(ICON_FA_PLUS " Binding"))
                c.Bindings.push_back({});
        });
    }
} // namespace Kans::ComponentEditors
