#include "MainWindowCommands.h"
#include <algorithm>

namespace Kans::MainWindowCommands
{
    AssetRoute RouteAssetShortcuts(MajorTabs& tabs, const std::vector<AssetEditorWindow*>& editors, bool otherEditorFocused)
    {
        // Who has the keyboard is resolved now, not from the last frame.
        const bool windowKeys =
            std::any_of(editors.begin(), editors.end(), [](const AssetEditorWindow* editor) { return editor->HasFocus(); });
        AssetRoute route;
        route.AssetTab    = tabs.HandleShortcuts(otherEditorFocused || windowKeys);
        route.OwnsKeys    = windowKeys || otherEditorFocused || route.AssetTab;
        route.OwnsDrawers = windowKeys || route.AssetTab; // The editors handle their own drawers.
        return route;
    }

    void RouteSceneShortcuts(const AssetRoute& route, PanelManager& scenePanels, const SceneCommands& commands)
    {
        const ImGuiIO& io = ImGui::GetIO();
        if (!io.KeyCtrl || commands.CaptureActive)
            return;
        const auto pressed = [&](ImGuiKey key, bool repeat) {
            return ImGui::IsKeyPressed(key, repeat) && !(commands.Captured && commands.Captured(key));
        };
        const auto run = [](const std::function<void()>& command) {
            if (command)
                command();
        };
        if (pressed(ImGuiKey_N, false))
            run(commands.NewScene);
        if (pressed(ImGuiKey_O, false))
            run(commands.OpenScene);
        if (!route.OwnsKeys && pressed(ImGuiKey_S, false))
            run(io.KeyShift ? commands.SaveSceneAs : commands.SaveScene);
        if (!route.OwnsDrawers)
            scenePanels.HandleDrawerShortcuts(); // Ctrl+Space: the Content Browser drawer.
        // Undo and redo reach the VFX asset edited in the viewport too (UndoRouting).
        if (!route.OwnsKeys && pressed(ImGuiKey_Z, true))
            run(io.KeyShift ? commands.RedoScene : commands.UndoScene);
        if (!route.OwnsKeys && pressed(ImGuiKey_Y, true))
            run(commands.RedoScene);
        if (pressed(ImGuiKey_P, false))
        {
            if (io.KeyShift)
                run(commands.TogglePause);
            else if (commands.Playing && commands.Playing())
                run(commands.StopPlay);
            else
                run(commands.StartPlay);
        }
    }

    bool RequestClose(const CloseRequest& request)
    {
        // The asset editors first: each closes every tab of both hosts, asking about each unsaved one; then the
        // request starts over (the next editor, or the scene).
        for (AssetEditorWindow* editor : request.Editors)
            if (editor->HasUnsavedChanges())
            {
                editor->CloseAll([request] {
                    if (RequestClose(request))
                        request.Close();
                });
                return false;
            }
        if (!request.SceneModified || !request.SceneModified())
        {
            for (AssetEditorWindow* editor : request.Editors)
                editor->CloseAll();
            return true;
        }
        request.ConfirmScene([request] {
            // An import can edit a tab during the scene prompt. Check the tabs again
            // without repeating the scene decision, and wait for any further answers.
            auto remaining = request;
            remaining.SceneModified = {};
            if (RequestClose(remaining))
                remaining.Close();
        });
        return false;
    }
} // namespace Kans::MainWindowCommands
