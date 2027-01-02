#include "EditorPreferencesPanel.h"
#include <imgui.h>
#include <algorithm>
#include <iterator>
#include "Kans3D/ImGui/EditorTheme.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/PropertyGrid.h"

namespace Kans
{
    void EditorPreferencesPanel::Draw()
    {
        if (!m_Store)
        {
            ImGui::TextDisabled("No preferences.");
            return;
        }
        // Pages on the left, the page on the right (as Project Settings).
        const float list = EditorTheme::Px(140.0f);
        if (ImGui::BeginChild("##Pages", {list, 0}, ImGuiChildFlags_Borders))
        {
            if (ImGui::Selectable(ICON_FA_GEAR "  General", m_Page == Page::General))
                m_Page = Page::General;
            if (ImGui::Selectable(ICON_FA_PLAY "  Play", m_Page == Page::Play))
                m_Page = Page::Play;
            if (ImGui::Selectable(ICON_FA_VIDEO "  Viewports", m_Page == Page::Viewports))
                m_Page = Page::Viewports;
        }
        ImGui::EndChild();
        ImGui::SameLine();
        auto preferences = m_Store->Get();
        if (ImGui::BeginChild("##Page", {0, 0}))
        {
            if (!m_Status.empty())
                ImGui::TextColored(EditorTheme::Colors().Danger, ICON_FA_TRIANGLE_EXCLAMATION "  %s", m_Status.c_str());
            ImGui::TextDisabled("Saved for this user in %s, not in the project.",
                                m_Store->File().filename().u8string().c_str());
            if (m_Page == Page::General)
            {
                const float width = ImGui::GetContentRegionAvail().x;
                PropertyGrid::Begin("General", width >= EditorTheme::Px(440.0f) ? 205.0f : 0.0f);
                DrawGeneral(preferences);
                PropertyGrid::End();
            }
            else if (m_Page == Page::Play)
                DrawPlay(preferences);
            else
                DrawViewports(preferences);
        }
        ImGui::EndChild();
        m_Store->Set(preferences);
        // Written once the edit ends, so a drag saves once.
        if (m_Store->IsDirty() && !ImGui::IsAnyItemActive())
            m_Status = m_Store->Flush() ? std::string() : "Not saved: the preferences file could not be written";
    }

    void EditorPreferencesPanel::DrawGeneral(EditorPreferences& p)
    {
        const EditorPreferences defaults;
        if (PropertyGrid::BeginGroup("Recovery"))
        {
            PropertyGrid::Checkbox("Autosave", p.Autosave, &defaults.Autosave);
            ImGui::BeginDisabled(!p.Autosave);
            PropertyGrid::Int("Every (minutes)", p.AutosaveMinutes, 1, 60, &defaults.AutosaveMinutes);
            PropertyGrid::Int("Copies per file", p.AutosaveCopies, 1, 50, &defaults.AutosaveCopies);
            ImGui::EndDisabled();
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("AI Activity"))
        {
            PropertyGrid::Checkbox("Enable local tools", p.EditorTools, &defaults.EditorTools);
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Assets"))
        {
            PropertyGrid::Checkbox("Import new assets", p.AutoImportAssets, &defaults.AutoImportAssets);
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Scripts"))
        {
            PropertyGrid::Checkbox("Build scripts automatically", p.AutoBuildScripts, &defaults.AutoBuildScripts);
            const char* choices[] = {"VS Code", "Visual Studio", "Rider", "Custom"};
            int selected = 0;
            const int initial = 0;
            for (int i = 0; i < 4; ++i)
                if (p.ScriptEditor == choices[i]) selected = i;
            if (PropertyGrid::Combo("Script editor", choices, 4, selected, &initial))
                p.ScriptEditor = choices[selected];
            if (p.ScriptEditor == "Custom")
            {
                PropertyGrid::InputText("Command template", p.ScriptCommand);
                PropertyGrid::Text("Placeholders", "{file} {line} {column} {project}");
            }
            PropertyGrid::EndGroup();
        }
        if (!PropertyGrid::BeginGroup("Asset Editors"))
            return;
        // Where an opened asset (a material, ...) shows: a major tab of the main window or the editor's own window.
        const char* names[] = {"Default", "Always new window", "Always main window"};
        const AssetEditorOpenLocation values[] = {AssetEditorOpenLocation::Default, AssetEditorOpenLocation::NewWindow,
                                                  AssetEditorOpenLocation::MainWindow};
        const bool modified = p.AssetEditorOpen != defaults.AssetEditorOpen;
        if (PropertyGrid::Row("Asset editor open location",
                              "Where an asset editor opens. Default: where that kind of editor was last (a tab of the "
                              "main window the first time)",
                              modified))
        {
            ImGui::PushID("AssetEditorOpenLocation");
            const char* current = names[0];
            for (size_t i = 0; i < std::size(values); ++i)
                if (p.AssetEditorOpen == values[i])
                    current = names[i];
            if (ImGui::BeginCombo("##location", current))
            {
                for (size_t i = 0; i < std::size(values); ++i)
                    if (ImGui::Selectable(names[i], p.AssetEditorOpen == values[i]))
                        p.AssetEditorOpen = values[i];
                ImGui::EndCombo();
            }
            if (PropertyGrid::RowReset(modified))
                p.AssetEditorOpen = defaults.AssetEditorOpen;
            ImGui::PopID();
        }
        PropertyGrid::EndGroup();
    }

    void EditorPreferencesPanel::DrawPlay(EditorPreferences& p)
    {
        const EditorPreferences defaults;
        if (!PropertyGrid::BeginGroup("Game Viewport Settings"))
            return;
        // New Viewport Resolution: the size of Play's New Editor Window (0 x 0: the desktop's).
        const auto& presets = PlayResolutionPresets();
        std::string current = "Custom";
        if (p.NewWindowResolution == glm::uvec2(0))
            current = "Desktop resolution";
        for (const auto& preset : presets)
            if (p.NewWindowResolution == glm::uvec2(preset.Width, preset.Height))
                current = preset.Name;
        const bool resolutionModified = p.NewWindowResolution != defaults.NewWindowResolution;
        if (PropertyGrid::Row("New viewport resolution",
                              "The size of Play's New Editor Window; 0 x 0 is the desktop's resolution",
                              resolutionModified))
        {
            ImGui::PushID("NewViewportResolution");
            if (ImGui::BeginCombo("##preset", current.c_str()))
            {
                for (const auto& preset : presets)
                    if (ImGui::Selectable(preset.Name, current == preset.Name))
                        p.NewWindowResolution = {preset.Width, preset.Height};
                ImGui::EndCombo();
            }
            if (PropertyGrid::RowReset(resolutionModified))
                p.NewWindowResolution = defaults.NewWindowResolution;
            ImGui::PopID();
        }
        int width = int(p.NewWindowResolution.x), height = int(p.NewWindowResolution.y);
        if (PropertyGrid::Int("Window width", width, 0, 16384))
            p.NewWindowResolution.x = uint32_t(width);
        if (PropertyGrid::Int("Window height", height, 0, 16384))
            p.NewWindowResolution.y = uint32_t(height);
        // New Window Position: centred on the desktop, or at a left and top.
        PropertyGrid::Checkbox("Centre new window", p.CentreNewWindow, &defaults.CentreNewWindow);
        ImGui::BeginDisabled(p.CentreNewWindow);
        PropertyGrid::Int("Window left", p.NewWindowPosition.x, -16384, 16384);
        PropertyGrid::Int("Window top", p.NewWindowPosition.y, -16384, 16384);
        ImGui::EndDisabled();
        PropertyGrid::EndGroup();
    }

    void EditorPreferencesPanel::DrawViewports(EditorPreferences& p)
    {
        if (!PropertyGrid::BeginGroup("Grid"))
            return;
        auto&              grid = p.Grid;
        const GridSettings defaults;
        PropertyGrid::Float("Cell size", grid.CellSize, 0.01f, 0.01f, 1000.0f, "%.2f m", &defaults.CellSize);
        int       major        = int(grid.MajorEvery);
        const int majorDefault = int(defaults.MajorEvery);
        if (PropertyGrid::Int("Major every", major, 2, 100, &majorDefault))
            grid.MajorEvery = uint32_t(std::clamp(major, 2, 100));
        float       opacity = grid.MajorColor.a / defaults.MajorColor.a;
        const float one     = 1.0f;
        if (PropertyGrid::Float("Opacity", opacity, 0.01f, 0.0f, 2.0f, "%.2f", &one))
        {
            // One control scales every line's opacity from its default.
            grid.MinorColor.a = std::min(1.0f, defaults.MinorColor.a * opacity);
            grid.MajorColor.a = std::min(1.0f, defaults.MajorColor.a * opacity);
            grid.XAxisColor.a = std::min(1.0f, defaults.XAxisColor.a * opacity);
            grid.YAxisColor.a = std::min(1.0f, defaults.YAxisColor.a * opacity);
            grid.ZAxisColor.a = std::min(1.0f, defaults.ZAxisColor.a * opacity);
        }
        PropertyGrid::Float("Line width", grid.LineWidth, 0.05f, 0.5f, 4.0f, "%.2f px", &defaults.LineWidth);
        PropertyGrid::Float("Fade distance", grid.FadeDistance, 1.0f, 5.0f, 10000.0f, "%.0f m", &defaults.FadeDistance);
        PropertyGrid::EndGroup();
    }
} // namespace Kans
