#include "kspch.h"
#include "KansUI.h"

namespace Kans::UI
{
    namespace
    {
        ImFont* BoldFont()
        {
            auto& fonts = ImGui::GetIO().Fonts->Fonts;
            return fonts.Size > 1 ? fonts[1] : ImGui::GetFont();
        }
    } // namespace

    void DrawVec4Control(const std::string& label,
                         glm::vec4&         value,
                         float              resetvalue /*= 0.0f*/,
                         float              columwidth /*= 100.0f*/)
    {
        auto boldFont = BoldFont();
        // label
        ImGui::PushID(label.c_str());
        ImGui::Columns(2);
        ImGui::SetColumnWidth(0, columwidth);
        ImGui::TextUnformatted(label.c_str());
        ImGui::NextColumn();

        // value
        ImGui::PushMultiItemsWidths(4, ImGui::CalcItemWidth());
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
        float  lineHeight = ImGui::GetFontSize() + GImGui->Style.FramePadding.y * 2.0f;
        ImVec2 buttonsize = {lineHeight + 3.0f, lineHeight};
        // X
        {

            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(250 / 256.0f, 82 / 256.0f, 82 / 256.0f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(250 / 256.0f, 82 / 256.0f, 82 / 256.0f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(224 / 256.0f, 49 / 256.0f, 49 / 256.0f, 1.0f));

            ImGui::PushFont(boldFont, 16.0f);
            if (ImGui::Button("X", buttonsize))
                value.x = resetvalue;
            ImGui::PopFont();

            ImGui::SameLine();
            ImGui::DragFloat("##X", &value.x, 0.1f, 0.0f, 0.0f, "%.2f");
            ImGui::PopItemWidth();
            ImGui::SameLine();
            ImGui::PopStyleColor(3);
        }
        // Y
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(64 / 256.0f, 192 / 256.0f, 87 / 256.0f, 0.8f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(43 / 256.0f, 138 / 256.0f, 62 / 256.0f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(43 / 256.0f, 138 / 256.0f, 62 / 256.0f, 1.0f));

            ImGui::PushFont(boldFont, 16.0f);
            if (ImGui::Button("Y", buttonsize))
                value.y = resetvalue;
            ImGui::PopFont();

            ImGui::SameLine();

            ImGui::DragFloat("##Y", &value.y, 0.1f, 0.0f, 0.0f, "%.2f");
            ImGui::PopItemWidth();
            ImGui::SameLine();
            ImGui::PopStyleColor(3);
        }

        // Z
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(51 / 256.0f, 154 / 256.0f, 240 / 256.0f, 0.8f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(24 / 256.0f, 100 / 256.0f, 171 / 256.0f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(24 / 256.0f, 100 / 256.0f, 171 / 256.0f, 1.0f));

            ImGui::PushFont(boldFont, 16.0f);
            if (ImGui::Button("Z", buttonsize))
                value.z = resetvalue;
            ImGui::PopFont();

            ImGui::SameLine();
            ImGui::DragFloat("##Z", &value.z, 0.1f, 0.0f, 0.0f, "%.2f");
            ImGui::PopItemWidth();
            ImGui::PopStyleColor(3);
        }
        // W
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(18 / 256.0f, 186 / 256.0f, 190 / 256.0f, 0.8f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(18 / 256.0f, 186 / 256.0f, 190 / 256.0f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(22 / 256.0f, 229 / 256.0f, 228 / 256.0f, 1.0f));

            ImGui::PushFont(boldFont, 16.0f);
            if (ImGui::Button("W", buttonsize))
                value.w = resetvalue;
            ImGui::PopFont();

            ImGui::SameLine();
            ImGui::DragFloat("##W", &value.w, 0.1f, 0.0f, 0.0f, "%.2f");
            ImGui::PopItemWidth();
            ImGui::PopStyleColor(3);
        }

        ImGui::PopStyleVar();
        ImGui::Columns(1);
        ImGui::PopID();
    }
    void DrawVec3Control(const std::string& label,
                         glm::vec3&         value,
                         float              resetvalue /*= 0.0f*/,
                         float              columwidth /*= 100.0f*/)
    {

        auto boldFont = BoldFont();
        // label
        ImGui::PushID(label.c_str());
        ImGui::Columns(2);
        ImGui::SetColumnWidth(0, columwidth);
        ImGui::TextUnformatted(label.c_str());
        ImGui::NextColumn();

        // value
        ImGui::PushMultiItemsWidths(3, ImGui::CalcItemWidth());
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
        float  lineHeight = ImGui::GetFontSize() + GImGui->Style.FramePadding.y * 2.0f;
        ImVec2 buttonsize = {lineHeight + 3.0f, lineHeight};
        // X
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(250 / 256.0f, 82 / 256.0f, 82 / 256.0f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(250 / 256.0f, 82 / 256.0f, 82 / 256.0f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(224 / 256.0f, 49 / 256.0f, 49 / 256.0f, 1.0f));

            ImGui::PushFont(boldFont, 16.0f);
            if (ImGui::Button("X", buttonsize))
                value.x = resetvalue;
            ImGui::PopFont();

            ImGui::SameLine();
            ImGui::DragFloat("##X", &value.x, 0.1f, 0.0f, 0.0f, "%.2f");
            ImGui::PopItemWidth();
            ImGui::SameLine();
            ImGui::PopStyleColor(3);
        }
        // Y
        {

            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(64 / 256.0f, 192 / 256.0f, 87 / 256.0f, 0.8f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(43 / 256.0f, 138 / 256.0f, 62 / 256.0f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(43 / 256.0f, 138 / 256.0f, 62 / 256.0f, 1.0f));

            ImGui::PushFont(boldFont, 16.0f);
            if (ImGui::Button("Y", buttonsize))
                value.y = resetvalue;
            ImGui::PopFont();

            ImGui::SameLine();

            ImGui::DragFloat("##Y", &value.y, 0.1f, 0.0f, 0.0f, "%.2f");
            ImGui::PopItemWidth();
            ImGui::SameLine();
            ImGui::PopStyleColor(3);
        }

        // Z
        {

            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(51 / 256.0f, 154 / 256.0f, 240 / 256.0f, 0.8f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(24 / 256.0f, 100 / 256.0f, 171 / 256.0f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(24 / 256.0f, 100 / 256.0f, 171 / 256.0f, 1.0f));

            ImGui::PushFont(boldFont, 16.0f);
            if (ImGui::Button("Z", buttonsize))
                value.z = resetvalue;
            ImGui::PopFont();

            ImGui::SameLine();
            ImGui::DragFloat("##Z", &value.z, 0.1f, 0.0f, 0.0f, "%.2f");
            ImGui::PopItemWidth();
            ImGui::PopStyleColor(3);
        }

        ImGui::PopStyleVar();
        ImGui::Columns(1);
        ImGui::PopID();
    }
    void DrawVec2Control(const std::string& label,
                         glm::vec2&         value,
                         float              resetvalue /*= 0.0f*/,
                         float              columwidth /*= 100.0f*/)
    {
        auto boldFont = BoldFont();
        // label
        ImGui::PushID(label.c_str());
        ImGui::Columns(2);
        ImGui::SetColumnWidth(0, columwidth);
        ImGui::TextUnformatted(label.c_str());
        ImGui::NextColumn();

        // value
        ImGui::PushMultiItemsWidths(2, ImGui::CalcItemWidth());
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
        float  lineHeight = ImGui::GetFontSize() + GImGui->Style.FramePadding.y * 2.0f;
        ImVec2 buttonsize = {lineHeight + 3.0f, lineHeight};
        // X
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(250 / 256.0f, 82 / 256.0f, 82 / 256.0f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(250 / 256.0f, 82 / 256.0f, 82 / 256.0f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(224 / 256.0f, 49 / 256.0f, 49 / 256.0f, 1.0f));

            ImGui::PushFont(boldFont, 16.0f);
            if (ImGui::Button("X", buttonsize))
                value.x = resetvalue;
            ImGui::PopFont();

            ImGui::SameLine();
            ImGui::DragFloat("##X", &value.x, 0.005f, 0.0f, 0.0f, "%.2f");
            ImGui::PopItemWidth();
            ImGui::SameLine();
            ImGui::PopStyleColor(3);
        }
        // Y
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(64 / 256.0f, 192 / 256.0f, 87 / 256.0f, 0.8f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(43 / 256.0f, 138 / 256.0f, 62 / 256.0f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(43 / 256.0f, 138 / 256.0f, 62 / 256.0f, 1.0f));

            ImGui::PushFont(boldFont, 16.0f);
            if (ImGui::Button("Y", buttonsize))
                value.y = resetvalue;
            ImGui::PopFont();

            ImGui::SameLine();

            ImGui::DragFloat("##Y", &value.y, 0.005f, 0.0f, 0.0f, "%.2f");
            ImGui::PopItemWidth();
            ImGui::SameLine();
            ImGui::PopStyleColor(3);
        }
        ImGui::PopStyleVar();
        ImGui::Columns(1);
        ImGui::PopID();
    }
    void
    DrawFloatControl(const std::string& label, float& value, float resetvalue /*= 0.0f*/, float columwidth /*= 100.0f*/)
    {
        auto boldFont = BoldFont();
        // label
        ImGui::PushID(label.c_str());
        ImGui::Columns(2);

        ImGui::TextUnformatted(label.c_str());
        if (columwidth > 0.0f && std::isfinite(columwidth))
        {
            const double labelWidth = ImGui::GetItemRectSize().x;
            const double width      = std::ceil((std::max)(1.0, labelWidth / columwidth)) * columwidth;
            ImGui::SetColumnWidth(0, static_cast<float>((std::min)(width, double(ImGui::GetWindowWidth()))));
        }
        ImGui::NextColumn();

        // value
        ImGui::PushMultiItemsWidths(1, ImGui::CalcItemWidth());
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
        float  lineHeight = ImGui::GetFontSize() + GImGui->Style.FramePadding.y * 2.0f;
        ImVec2 buttonsize = {ImGui::CalcItemWidth() / 2, lineHeight};
        // X
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(250 / 256.0f, 82 / 256.0f, 82 / 256.0f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(250 / 256.0f, 82 / 256.0f, 82 / 256.0f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(224 / 256.0f, 49 / 256.0f, 49 / 256.0f, 1.0f));

            ImGui::PushFont(boldFont, 16.0f);
            if (ImGui::Button("Value", buttonsize))
                value = resetvalue;
            ImGui::PopFont();
            ImGui::SameLine();
            ImGui::DragFloat("##Value", &value, 0.001f, -10.0f, 10.0f, "%.3f");
            ImGui::PopItemWidth();
            ImGui::SameLine();
            ImGui::PopStyleColor(3);
        }

        ImGui::PopStyleVar();
        ImGui::Columns(1);
        ImGui::PopID();
    }
    void DrawIntControl(const std::string& label, int& value, int resetvalue /*= 0.0f*/, float columwidth /*= 100.0f*/)
    {
        auto boldFont = BoldFont();
        // label
        ImGui::PushID(label.c_str());
        ImGui::Columns(2);
        ImGui::SetColumnWidth(0, columwidth);
        ImGui::TextUnformatted(label.c_str());
        ImGui::NextColumn();

        // value
        ImGui::PushMultiItemsWidths(1, ImGui::CalcItemWidth());
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
        float  lineHeight = ImGui::GetFontSize() + GImGui->Style.FramePadding.y * 2.0f;
        ImVec2 buttonsize = {lineHeight + 3.0f, lineHeight};
        // X
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(250 / 256.0f, 82 / 256.0f, 82 / 256.0f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(250 / 256.0f, 82 / 256.0f, 82 / 256.0f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(224 / 256.0f, 49 / 256.0f, 49 / 256.0f, 1.0f));

            ImGui::PushFont(boldFont, 16.0f);
            if (ImGui::Button("Value", buttonsize))
                value = resetvalue;
            ImGui::PopFont();

            ImGui::SameLine();
            ImGui::DragInt("##Value", &value, 1.0f, 0.0f, 0.0f, "%d");
            ImGui::PopItemWidth();
            ImGui::SameLine();
            ImGui::PopStyleColor(3);
        }

        ImGui::PopStyleVar();
        ImGui::Columns(1);
        ImGui::PopID();
    }

} // namespace Kans::UI
