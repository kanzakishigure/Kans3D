#include "VfxEditorWindows.h"
#include "UI/Widgets/EditorIcons.h"

namespace Kans
{
    namespace
    {
        constexpr ImGuiWindowFlags Fixed = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

        AssetEditorWindow::InnerPanel Under(AssetEditorWindow::InnerPanel panel, const char* above, float share)
        {
            panel.Under      = above;
            panel.UnderShare = share;
            return panel;
        }
    } // namespace

    AssetEditorWindow::Config VfxModuleEditorWindow::WindowConfig()
    {
        using Panel = VfxModuleEditorPanel;
        AssetEditorWindow::Config config;
        config.Kind         = "VfxModule";
        config.Title        = "VFX Module";
        config.DocumentIcon = ICON_FA_DIAGRAM_PROJECT;
        config.Panels       = {
            {Panel::InputsPanel, "Inputs", ICON_FA_LIST, PanelDock::Left, true, 0},
            Under({Panel::ParametersPanel, "Parameters", ICON_FA_SLIDERS, PanelDock::Left, true, 0}, Panel::InputsPanel, 0.5f),
            {Panel::GraphPanel, "Graph", ICON_FA_DIAGRAM_PROJECT, PanelDock::Center, false, Fixed},
            {Panel::DetailsPanel, "Details", ICON_FA_CIRCLE_INFO, PanelDock::Right, true, 0},
            {Panel::DiagnosticsPanel, "Diagnostics", ICON_FA_TRIANGLE_EXCLAMATION, PanelDock::Bottom, true, 0},
        };
        config.LeftShare   = 0.2f;
        config.RightShare  = 0.24f;
        config.BottomShare = 0.2f;
        return config;
    }

    AssetEditorWindow::Config VfxSystemEditorWindow::WindowConfig()
    {
        using Panel = VfxSystemEditorPanel;
        AssetEditorWindow::Config config;
        config.Kind         = "VfxSystem";
        config.Title        = "VFX System";
        config.DocumentIcon = ICON_FA_WAND_MAGIC_SPARKLES;
        // The centre is the left column (the Overview over the Stack); the bottom tabs lie under it.
        config.Panels = {
            {Panel::OverviewPanel, "Overview", ICON_FA_DIAGRAM_PROJECT, PanelDock::Center, false, Fixed},
            Under({Panel::StackPanel, "Stack", ICON_FA_LAYER_GROUP, PanelDock::Center, true, 0}, Panel::OverviewPanel, 0.7f),
            {Panel::PreviewPanel, "Preview", ICON_FA_VIDEO, PanelDock::Right, true, Fixed},
            Under({Panel::ParametersPanel, "Parameters", ICON_FA_SLIDERS, PanelDock::Right, true, 0}, Panel::PreviewPanel, 0.42f),
            {Panel::OutputPanel, "Output", ICON_FA_TERMINAL, PanelDock::Bottom, true, 0},
            {Panel::SpreadsheetPanel, "Spreadsheet", ICON_FA_TABLE_COLUMNS, PanelDock::Bottom, true, 0},
        };
        config.LeftShare   = 0.0f;
        config.RightShare  = 0.38f;
        config.BottomShare = 0.2f;
        return config;
    }

    void VfxSystemEditorWindow::Prepare(VfxSystemDocument& document)
    {
        // A capture brings the Spreadsheet's tab to the front, wherever the layout is.
        document.SetShowPanel([this](const std::string& panel) { Window().Panels().Open(panel); });
    }
} // namespace Kans
