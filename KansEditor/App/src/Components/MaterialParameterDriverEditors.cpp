#include <imgui.h>
#include "UI/Docking/PanelFocus.h"
#include <algorithm>
#include <cmath>
#include "ComponentEditors.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Scene/Components/Components.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Scene/Components/ComponentRegistry.h"
#include "KansEditorCore/Scene/EntityNames.h"
#include "KansEditorCore/Script/ScriptTools.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/Picker.h"
#include "UI/Fields/PropertyGrid.h"

namespace Kans::ComponentEditors
{
    namespace
    {
        // The names of the parents, outermost first: they tell the many entities called "Joint" apart.
        std::string PathOf(const Scene& scene, Entity entity)
        {
            std::string path;
            for (Entity parent = scene.GetParent(entity); parent; parent = scene.GetParent(parent))
                path = EntityLabel(parent) + (path.empty() ? "" : " / " + path);
            return path;
        }
        struct EntityList
        {
            Scene&                             In;
            const std::function<bool(Entity)>& Accept;
            uint64_t&                          Chosen;
            bool                               Changed = false;
            size_t                             Rows = 0, Hidden = 0;

            void Add(Entity entity, bool parts)
            {
                Row(entity, parts);
                for (Entity child : In.GetChildren(entity))
                    Add(child, parts);
            }
            void Row(Entity entity, bool parts)
            {
                const uint64_t id   = uint64_t(entity.GetUUID());
                const auto     name = EntityLabel(entity);
                if ((Accept && !Accept(entity)) || !Picker::Matches(name))
                    return;
                // The inner nodes of a model; the chosen one always shows.
                if (!parts && id != Chosen && entity.HasComponent<PrefabOwnedComponent>())
                {
                    ++Hidden;
                    return;
                }
                ++Rows;
                const auto path = PathOf(In, entity);
                ImGui::PushID(reinterpret_cast<const void*>(uintptr_t(id)));
                const auto label = std::string(ComponentRegistry::Get().IconFor(entity)) + "  " + name;
                if (Picker::Row((label + "###entity").c_str(), Chosen == id))
                    Chosen = id, Changed = true;
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
                    ImGui::SetTooltip("%s%s%s", path.c_str(), path.empty() ? "" : " / ", name.c_str());
                if (!path.empty())
                {
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", path.c_str());
                }
                ImGui::PopID();
            }
        };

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
                     float                              reserve)
    {
        Entity      target  = scene && id ? scene->GetEntityByUUID(UUID(id)) : Entity {};
        std::string current = !id ? none : target ? EntityLabel(target) : "(missing)";
        if (const Entity parent = target ? scene->GetParent(target) : Entity {}; parent && EntityLabel(parent) == current)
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
            static bool parts = false; // As it was left in the last list.
            Picker::Filter();
            if (Picker::None(none, id == 0))
                id = 0, changed = true;
            if (scene)
            {
                EntityList list {*scene, accept, id};
                for (Entity root : scene->GetRootEntities())
                    list.Add(root, parts);
                changed |= list.Changed;
                if (!list.Rows)
                    ImGui::TextDisabled(list.Hidden ? "Only parts of models match" :
                                        Picker::Empty() ? "The scene has none" : "Nothing matches");
                if (list.Hidden || parts)
                {
                    ImGui::Separator();
                    ImGui::Checkbox("Parts of models", &parts);
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Also lists the nodes inside models and prefabs");
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::BeginDragDropTarget())
        {
            if (const auto* payload = ImGui::GetDragDropPayload();
                payload && payload->IsDataType("entity_payload") && payload->DataSize == sizeof(uint64_t))
            {
                const uint64_t dropped = *static_cast<const uint64_t*>(payload->Data);
                Entity         entity  = scene ? scene->GetEntityByUUID(UUID(dropped)) : Entity {};
                if (accept && !(entity && accept(entity)))
                    ImGui::SetTooltip("%s%s",
                                      entity ? EntityLabel(entity).c_str() : "(missing)",
                                      *refused ? refused : "  (cannot be used here)");
                else if (Kans::AcceptPanelDrop("entity_payload"))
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
                     const char*                        none)
    {
        return PropertyGrid::Row(label) && EntityCombo(label, id, scene, accept, none);
    }

    bool ScriptReferenceCombo(const char*                     label,
                              uint64_t&                       id,
                              uint64_t&                       slot,
                              Scene*                          scene,
                              const std::string&              type,
                              const std::vector<std::string>& classes)
    {
        const auto  shortName = [](const std::string& name) { return name.substr(name.rfind('.') + 1); };
        const auto  refused   = "  (no " + shortName(type) + ")";
        const auto  accept    = [&](Entity entity) { return ScriptTools::CanReference(entity, type, classes); };
        const auto  target    = scene && id ? scene->GetEntityByUUID(UUID(id)) : Entity {};
        const auto  scripts   = target ? ScriptTools::ReferencedScripts(target, type, classes) :
                                         std::vector<const ScriptEntry*> {};
        const bool  several   = scripts.size() > 1;
        const float width     = ImGui::CalcItemWidth(), gap = ImGui::GetStyle().ItemInnerSpacing.x;
        const float second    = several ? std::floor(width * 0.45f) : 0.0f;
        const float reserve   = several ? ImGui::GetContentRegionAvail().x - width + second + gap : 0.0f;
        if (EntityCombo(label, id, scene, accept, "(none)", refused.c_str(), reserve))
        {
            slot = 0;
            return true;
        }
        if (!several)
            return false;
        // The number is the one that the script has on its card.
        const auto& all  = target.GetComponent<ScriptComponent>().Entries;
        const auto  name = [&](const ScriptEntry* script) {
            return shortName(script->ClassName) + "  (Script " + std::to_string(script - all.data() + 1) + ")";
        };
        const auto chosen = std::find_if(scripts.begin(), scripts.end(), [&](const auto* s) { return s->InstanceID == slot; });
        const auto* current = chosen == scripts.end() ? scripts.front() : *chosen;
        bool        changed = false;
        ImGui::SameLine(0, gap);
        ImGui::SetNextItemWidth(second);
        ImGui::PushID(label);
        if (ImGui::BeginCombo("##script", name(current).c_str()))
        {
            for (const auto* script : scripts)
                if (ImGui::Selectable(name(script).c_str(), script == current) && script->InstanceID != slot)
                    slot = script->InstanceID, changed = true;
            ImGui::EndCombo();
        }
        ImGui::PopID();
        return changed;
    }

    bool EntityActionField(const char* label, uint64_t& id, Scene* scene, const char* action)
    {
        if (!PropertyGrid::Row(label))
            return false;
        const auto& style   = ImGui::GetStyle();
        float       reserve = ImGui::CalcTextSize(action).x + 2 * style.FramePadding.x + style.ItemSpacing.x;
        EntityCombo(label, id, scene, {}, "(none)", "", reserve);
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
