#pragma once
#include "Kans3D/UI/UIAsset.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "UI/AssetChoiceRow.h"
#include "UI/PropertyGrid.h"
namespace Kans
{
    // Undefined means no edit, null means remove the authored key.
    inline YAML::Node DrawUIStyleValue(const std::string& key, const char* label, const YAML::Node& v, bool set,
                                      const std::vector<EditorAssetChoice>& Choices, const char* origin = nullptr)
    {
        if (!PropertyGrid::Row(label, origin, set))
            return YAML::Node(YAML::NodeType::Undefined);
        if (origin)
            ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().TextDim);
        ImGui::PushID(key.c_str());
        YAML::Node result;
        if (key == "Font" || key == "Texture")
        {
            const auto id = v ? AssetID::FromString(v.Scalar()) : AssetID();
            auto type = key == "Font" ? AssetType::Font : AssetType::Texture;
            std::string title = "(none)";
            for (const auto& choice : Choices)
                if (choice.ID == id)
                    title = choice.Name;
            if (ImGui::BeginCombo("##asset", title.c_str()))
            {
                if (ImGui::Selectable("(none)", !id.IsValid()))
                    result = "";
                for (const auto& choice : Choices)
                    if (choice.Type == type && AssetChoiceRow(choice, choice.ID == id))
                        result = choice.ID.ToString();
                ImGui::EndCombo();
            }
        }
        else if (key.find("Color") != std::string::npos)
        {
            auto value = UIVec4(v, glm::vec4(1));
            if (PropertyGrid::Color4Value(value, set))
                result = UIEncode(value);
        }
        else if (key == "PreserveAspect")
        {
            bool value = v && v.as<bool>();
            if (ImGui::Checkbox("##value", &value))
                result = value;
        }
        else if (key == "CornerMode" || key == "DrawMode" || key == "HorizontalAlignment" || key == "VerticalAlignment")
        {
            std::vector<const char*> items;
            if (key == "CornerMode")
                items = {"Fixed", "HalfHeight"};
            else if (key == "DrawMode")
                items = {"Simple", "Sliced", "Tiled"};
            else if (key == "HorizontalAlignment")
                items = {"Left", "Center", "Right"};
            else
                items = {"Top", "Center", "Bottom"};
            int index = 0;
            for (int i = 0; i < int(items.size()); ++i)
                if (v && v.Scalar() == items[i])
                    index = i;
            if (key == "CornerMode")
                items[1] = "Half height";
            if (ImGui::Combo("##value", &index, items.data(), int(items.size())))
                result = key == "CornerMode" && index ? "HalfHeight" : items[index];
        }
        else if (key == "ShadowOffset")
        {
            auto value = UIVec2(v);
            if (ImGui::DragFloat2("##value", &value.x, .01f))
                result = UIEncode(value);
        }
        else if (key == "Padding" || key == "Borders" || key == "UVRect" || key == "CornerRadius")
        {
            auto value = UIVec4(v, key == "UVRect" ? glm::vec4(0, 0, 1, 1) : glm::vec4(0));
            if (ImGui::DragFloat4("##value", &value.x, key == "UVRect" ? .01f : .25f))
                result = UIEncode(value);
        }
        else
        {
            float value = v ? v.as<float>() : key == "Size" ? 16.f : key == "LineSpacing" ? 1.f : 0.f;
            if (ImGui::DragFloat("##value", &value, .02f, key == "LetterSpacing" ? -1000.f : 0.f, 16384.f,
                                 "%.2f", ImGuiSliderFlags_AlwaysClamp))
                result = value;
        }
        if (origin)
        {
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", origin);
        }
        const bool clear = PropertyGrid::RowReset(set);
        ImGui::PopID();
        if (clear)
            return YAML::Node(YAML::NodeType::Null);
        return result.IsNull() ? YAML::Node(YAML::NodeType::Undefined) : result;
    }
}
