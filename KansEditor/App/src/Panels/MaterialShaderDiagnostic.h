#pragma once
#include "Kans3D/Asset/Runtime/ShaderData.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "UI/PropertyGrid.h"

namespace Kans
{
    inline void DrawMaterialShaderDiagnostic(const std::string& name, const ShaderData& shader)
    {
        if (shader.Domain != ShaderDomain::Surface || !PropertyGrid::BeginGroup("Ray tracing"))
            return;

        PropertyGrid::Text("Shader", name);
        PropertyGrid::Text("Program", shader.HasSurface ? "Surface function" : "Legacy program");
        const bool warning = shader.HasSurface && !shader.RayTracingWarning.empty();
        if (PropertyGrid::Row("Ray tracing"))
        {
            ImGui::AlignTextToFramePadding();
            if (warning)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().Warning);
                ImGui::TextWrapped("Surface not ray-traceable");
                ImGui::PopStyleColor();
                PropertyGrid::BeginFree();
                ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().TextDim);
                ImGui::TextWrapped("%s", shader.RayTracingWarning.c_str());
                ImGui::PopStyleColor();
                PropertyGrid::EndFree();
            }
            else
                ImGui::TextWrapped("%s", shader.HasSurface ? "Compatible" : "Base-colour proxy");
        }
        PropertyGrid::EndGroup();
    }
}
