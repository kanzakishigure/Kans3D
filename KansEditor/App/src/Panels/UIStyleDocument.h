#pragma once
#include "UIDesignerPanel.h"
#include <imgui_internal.h>
#include "UIStyleValue.h"
#include "Kans3D/UI/UIStyleEdits.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Renderer/Renderer.h"
#include "KansEditorCore/EditorAssetImportService.h"
#include "KansEditorCore/UI/SourceBuild.h"
#include "UI/AssetChoiceRow.h"
#include "UI/EditorIcons.h"
#include "UI/PropertyGrid.h"

namespace Kans
{
    class UIStyleDocument final : public AssetEditorDocument
    {
        inline static constexpr const char* States[] = {"Normal", "Hovered", "Pressed", "Selected", "Disabled"};
        std::filesystem::path m_File;
        YAML::Node m_Source;
        std::string m_Status, m_Saved, m_Current;
        std::vector<std::string> m_Undo, m_Redo;
        int m_State = 0;
        ImGuiID m_Edit = 0;
        UIWidgetType m_Type = UIWidgetType::Button;
        AssetID m_ID;
        std::shared_ptr<Renderer> m_Renderer;
        std::shared_ptr<RenderAssetCache> m_Assets;
        std::unique_ptr<UIPreviewRenderer> m_Previews[5];
        std::shared_ptr<UIInstance> m_Screen;

        void Publish()
        {
            m_Screen.reset();
            if (m_ID.IsValid())
                PublishUIStyleEdit(m_ID, IsDirty() ? CreateRef<UIStyle>(m_Source) : nullptr);
        }
        void Restore(std::vector<std::string>& from, std::vector<std::string>& to)
        {
            if (from.empty())
                return;
            to.push_back(m_Current);
            m_Current = std::move(from.back());
            from.pop_back();
            m_Source.reset(YAML::Load(m_Current));
            RestoreType();
            Publish();
        }
        void Changed()
        {
            auto text = YAML::Dump(m_Source);
            if (text == m_Current)
                return;
            const auto active = ImGui::GetActiveID();
            if (!active || active != m_Edit)
                m_Undo.push_back(m_Current);
            m_Edit = active;
            m_Current = std::move(text);
            m_Redo.clear();
            Publish();
        }
        void DrawPreview()
        {
            if (!m_Renderer)
                return;
            if (!m_Screen)
            {
                UIData data;
                UIWidget w;
                w.Name = "Example";
                w.ID = 1;
                w.Type = m_Type;
                w.Rect.Pivot = {0, 0};
                w.Rect.Position = {6, 8};
                w.Rect.Size = {148, 52};
                auto id = AssetID(SourceAssetID::Generate(), 1);
                w.Properties["Style"] = id.ToString();
                if (m_Type == UIWidgetType::Text || m_Type == UIWidgetType::InputField)
                    w.Properties["Text"] = "Example";
                else if (UIInteractive(m_Type) && m_Type != UIWidgetType::ScrollView)
                {
                    UIWidget label;
                    label.Name = "Caption";
                    label.Type = UIWidgetType::Text;
                    label.ID = 2;
                    label.Rect.Pivot = {0, 0};
                    label.Rect.Position = {12, 10};
                    label.Rect.Size = {124, 36};
                    label.Properties["Text"] = "Example";
                    w.Children.push_back(label);
                }
                data.Widgets.push_back(w);
                auto screen = std::make_shared<UIInstance>(CreateRef<UIAsset>(data));
                screen->SetStyles([id, style = CreateRef<UIStyle>(m_Source)](AssetID key) {
                    return key == id ? style : nullptr;
                });
                auto result = screen->Refresh();
                if (auto error = std::get_if<AssetError>(&result))
                {
                    ImGui::TextWrapped("%s", error->Message.c_str());
                    return;
                }
                m_Screen = screen;
            }
            const UIVisualState states[] = {UIVisualState::Normal, UIVisualState::Hover, UIVisualState::Pressed,
                                            UIVisualState::Selected, UIVisualState::Disabled};
            if (ImGui::BeginTable("##states", 5))
            {
                for (int i = 0; i < 5; ++i)
                {
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(States[i]);
                    if (!m_Previews[i])
                        m_Previews[i] = std::make_unique<UIPreviewRenderer>(m_Renderer, m_Assets);
                    UIPreviewOptions options;
                    options.Background = UIPreviewBackground::Grid {};
                    options.Size = {160, 68};
                    options.StateOverride = UIStateOverride {"Example", states[i]};
                    auto result = m_Previews[i]->Render(m_Screen, options);
                    float width = ImGui::GetContentRegionAvail().x;
                    if (result.Texture && width > 0)
                        ImGui::Image(static_cast<ImTextureID>(m_Renderer->GetDevice()->GetImGuiTextureID(result.Texture)),
                                     {width, width * 68 / 160}, {0, 1}, {1, 0});
                }
                ImGui::EndTable();
            }
        }
        void DrawValue(const std::string& key)
        {
            const auto state = States[m_State];
            const YAML::Node states = std::as_const(m_Source)["States"];
            const YAML::Node block = states[state];
            const bool set = block && block[key];
            std::string label;
            for (char c : key)
            {
                if (!label.empty() && c >= 'A' && c <= 'Z')
                    label += ' ', c = char(c - 'A' + 'a');
                label += c;
            }
            if (key == "UVRect")
                label = "UV rectangle";
            const YAML::Node value = set ? block[key] : YAML::Node(YAML::NodeType::Undefined);
            const YAML::Node result =
                DrawUIStyleValue(key, label.c_str(), value, set, Choices, nullptr, m_Assets.get());
            if (!result)
                return;
            if (result.IsNull())
            {
                m_Source["States"][state].remove(key);
                Changed();
            }
            else
            {
                m_Source["States"][state][key] = result;
                Changed();
            }
        }

    public:
        EditorAssetImportService* Service = nullptr;
        std::vector<EditorAssetChoice> Choices;
        explicit UIStyleDocument(const std::filesystem::path& file) : m_File(file) {}
        void SetRenderer(std::shared_ptr<Renderer> renderer, std::shared_ptr<RenderAssetCache> assets)
        {
            for (auto& preview : m_Previews)
                preview.reset();
            m_Renderer = std::move(renderer);
            m_Assets = std::move(assets);
        }
        void BindID()
        {
            for (const auto& choice : Choices)
                if (choice.Type == AssetType::UIStyle && SameEditorSource(choice.SourcePath, m_File))
                {
                    m_ID = choice.ID;
                    Publish();
                    break;
                }
        }
        void Closed() override { PublishUIStyleEdit(m_ID, {}); }
        const std::filesystem::path& GetFile() const override { return m_File; }
        void SetFile(const std::filesystem::path& file) override { m_File = file; }
        bool IsDirty() const override { return m_Current != m_Saved; }
        bool CanUndo() const override { return !m_Undo.empty(); }
        bool CanRedo() const override { return !m_Redo.empty(); }
        void Undo() override { Restore(m_Undo, m_Redo); }
        void Redo() override { Restore(m_Redo, m_Undo); }
        void Revert() override
        {
            auto bytes = ReadProductFile(m_File, 16 * 1024 * 1024);
            if (auto error = std::get_if<AssetError>(&bytes))
            {
                m_Status = error->Message;
                return;
            }
            auto& buffer = std::get<std::vector<std::byte>>(bytes);
            auto source = ParseUIStyle(buffer.data(), buffer.size());
            if (auto error = std::get_if<AssetError>(&source))
            {
                m_Status = error->Message;
                return;
            }
            m_Source.reset(std::get<YAML::Node>(source));
            m_Current = m_Saved = YAML::Dump(m_Source);
            m_Status.clear();
            m_Undo.clear();
            m_Redo.clear();
            RestoreType();
            Publish();
        }
        void RestoreType()
        {
            m_Type = UIWidgetType::Button;
            const YAML::Node types = std::as_const(m_Source)["WidgetTypes"];
            for (int i = 0; types && types.size() && i <= int(UIWidgetType::BackgroundBlur); ++i)
                if (types[0].Scalar() == UITypeName(UIWidgetType(i)))
                    m_Type = UIWidgetType(i);
        }
        bool Save() override
        {
            if (Service && Service->IsReadOnly(m_File))
            {
                m_Status = "Plugin content is read-only.";
                return false;
            }
            auto result = SerializeUIStyle(m_Source);
            if (auto error = std::get_if<AssetError>(&result))
            {
                m_Status = error->Message;
                return false;
            }
            if (auto error = WriteEditorSource(m_File, std::get<std::string>(result)))
            {
                m_Status = error->Message;
                return false;
            }
            m_Saved = m_Current;
            m_Status = BuildSavedSource(Service, m_File);
            return true;
        }
        void Update() override
        {
            if (ImGui::GetActiveID() != m_Edit)
                m_Edit = 0;
        }
        void DrawPanel(const std::string& panel) override
        {
            if (panel == "UIStyle.States")
            {
                const auto last = m_Status;
                UpdateSavedStatus(Service, m_File, m_Status);
                if (m_Status != last && !IsDirty())
                    PublishUIStyleEdit(m_ID, {});
                if (!m_Status.empty())
                    ImGui::TextWrapped("%s", m_Status.c_str());
                for (int i = 0; i < 5; ++i)
                    if (ImGui::Selectable(States[i], m_State == i))
                        m_State = i;
            }
            else if (!m_Current.empty() && panel == "UIStyle.Preview")
                DrawPreview();
            else if (!m_Current.empty() && PropertyGrid::BeginGroup(States[m_State]))
            {
                if (PropertyGrid::Row("Widget type") && ImGui::BeginCombo("##type", UITypeName(m_Type)))
                {
                    for (int i = 0; i <= int(UIWidgetType::BackgroundBlur); ++i)
                    {
                        auto type = UIWidgetType(i);
                        if (type != UIWidgetType::UIInstance && ImGui::Selectable(UITypeName(type), type == m_Type))
                        {
                            m_Type = type;
                            m_Source["WidgetTypes"][0] = UITypeName(type);
                            Changed();
                        }
                    }
                    ImGui::EndCombo();
                }
                for (const auto& key : UIStyleKeys())
                    if (key != "Material" || m_Type != UIWidgetType::Text)
                        DrawValue(key);
                PropertyGrid::EndGroup();
            }
        }
    };
}
