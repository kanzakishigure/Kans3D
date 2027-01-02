#pragma once
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Scene.h"
#include "ViewportPanel.h"

namespace Kans
{
    inline bool DrawPlaneShape(ViewportPanel& panel, Scene& scene, Entity selected)
    {
        if (!selected || panel.ShowsSceneCamera())
            return false;
        auto light  = selected.HasComponent<Light2DComponent>() ? &selected.GetComponent<Light2DComponent>() : nullptr;
        auto caster = selected.HasComponent<ShadowCaster2DComponent>() ?
                          &selected.GetComponent<ShadowCaster2DComponent>() :
                          nullptr;
        if (!light && !caster)
            return false;
        const auto& image   = panel.GetImageRect();
        auto        clip    = panel.GetCamera().GetViewProjection() * scene.GetWorldTransform(selected);
        auto        project = [&](glm::vec2 point) {
            auto p = clip * glm::vec4(point, 0, 1);
            return image.Position + image.Size * (glm::vec2(.5f) + glm::vec2(p) * glm::vec2(.5f, -.5f) / p.w);
        };
        auto*     draw  = ImGui::GetWindowDrawList();
        auto      mouse = ImGui::GetMousePos();
        glm::vec2 cursor(mouse.x, mouse.y);
        draw->PushClipRect({image.Position.x, image.Position.y},
                           {image.Position.x + image.Size.x, image.Position.y + image.Size.y},
                           true);
        bool changed = false;
        auto polygon = [&](auto& component, ImU32 colour) {
            auto& points = component.Points;
            if (points.empty())
                return;
            auto previous = project(points.back());
            ImGui::PushID(&component);
            auto  id    = ImGui::GetID("Point");
            auto* state = ImGui::GetStateStorage();
            int   index = ImGui::IsKeyDown(ImGuiKey_L) ? state->GetInt(id, -1) : -1;
            for (int i = 0; i < int(points.size()); ++i)
            {
                auto pt = project(points[i]);
                draw->AddLine({previous.x, previous.y}, {pt.x, pt.y}, colour, 2);
                draw->AddCircleFilled({pt.x, pt.y}, 5, colour);
                if (panel.IsHovered() && ImGui::IsKeyPressed(ImGuiKey_L, false) && glm::distance(pt, cursor) < 10)
                    index = i;
                previous = pt;
            }
            state->SetInt(id, index);
            ImGui::PopID();
            if (index < 0 || index >= int(points.size()) || !image.Contains(cursor) || !glm::determinant(clip))
                return;
            glm::vec2 ndc     = ((cursor - image.Position) / image.Size - .5f) * glm::vec2(2, -2);
            auto      inverse = glm::inverse(clip);
            auto      a = inverse * glm::vec4(ndc, 0, 1), b = inverse * glm::vec4(ndc, 1, 1);
            auto      hit = a * b.z - b * a.z;
            if (std::abs(hit.w) < 1e-8f)
                return;
            auto next          = component;
            next.Points[index] = glm::vec2(hit) / hit.w;
            if (!(next == component))
            {
                selected.SetComponent(next);
                changed = true;
            }
        };
        if (light && light->Shape == LightShape2D::Polygon)
            polygon(*light, IM_COL32(255, 212, 92, 255));
        if (caster && caster->Shape == ShadowShape2D::Polygon)
            polygon(*caster, IM_COL32(143, 173, 255, 255));
        if (light && light->Shape == LightShape2D::Point)
        {
            for (float radius : {light->Radius, light->InnerRadius})
            {
                if (radius <= 0)
                    continue;
                for (int i = 0; i <= 64; ++i)
                {
                    float a  = glm::radians(light->Angle) * (float(i) / 64 - .5f);
                    auto  pt = project(radius * glm::vec2(std::cos(a), std::sin(a)));
                    draw->PathLineTo({pt.x, pt.y});
                }
                draw->PathStroke(IM_COL32(255, 212, 92, 220), 0, 1.5f);
            }
        }
        draw->PopClipRect();
        return changed;
    }
} // namespace Kans
