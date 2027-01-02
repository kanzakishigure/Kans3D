#pragma once
#include "Kans3D/Renderer/RayTracing/RayTracingScene.h"
#include "Kans3D/Asset/Runtime/ShaderData.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "UI/Fields/PropertyGrid.h"

namespace Kans
{
    inline void DrawMaterialShaderDiagnostic(const std::string& name, const ShaderData& shader)
    {
        if (shader.Domain != ShaderDomain::Surface || !PropertyGrid::BeginGroup("Ray Tracing"))
            return;

        PropertyGrid::Text("Shader", name);
        const auto status = RayTracingScene::HitStatus(shader);
        if (PropertyGrid::Row("Hit group"))
        {
            ImGui::AlignTextToFramePadding();
            const bool error = status.find("Error") == 0;
            if (error)
                ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().Warning);
            ImGui::TextWrapped("%s", status.c_str());
            if (error)
                ImGui::PopStyleColor();
        }
        const bool alternate = shader.DebugName == "Kans3D/Standard" ||
                               shader.RaySurfaceSource.find("#define KANS_EVALUATE SurfaceRayTraced") != std::string::npos;
        PropertyGrid::Text("Surface source", !shader.HasSurface ? "None" : alternate ? "SurfaceRayTraced" : "Surface");
        PropertyGrid::EndGroup();
    }
}
