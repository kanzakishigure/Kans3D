#pragma once
#include <imgui.h>
#include <functional>
#include <vector>
#include "AssetEditorWindow.h"
#include "UI/Docking/MajorTabs.h"
#include "UI/Docking/PanelManager.h"

namespace Kans
{
    // The main window's keyboard shortcuts and its close request, as EditorLayer runs them: the asset editors (their
    // windows and the major tabs) take Ctrl+S, Ctrl+Z and Ctrl+Y first; the scene gets what they leave.
    namespace MainWindowCommands
    {
        struct AssetRoute
        {
            bool OwnsKeys    = false; // Ctrl+S, Ctrl+Z and Ctrl+Y are not the scene's this frame.
            bool OwnsDrawers = false; // Ctrl+Space is not the scene's either.
            bool AssetTab    = false; // An asset's major tab is active.
        };
        // Dispatches the asset editors' shortcuts: the active major tab's editor, unless one of `editors`' own windows
        // or another asset editor (`otherEditorFocused`) has the keyboard now.
        AssetRoute RouteAssetShortcuts(MajorTabs& tabs, const std::vector<AssetEditorWindow*>& editors, bool otherEditorFocused);

        struct SceneCommands
        {
            std::function<void()> NewScene, OpenScene, SaveScene, SaveSceneAs, UndoScene, RedoScene;
            std::function<void()> StartPlay, StopPlay, TogglePause;
            std::function<bool()> Playing;
            // A transform in progress holds the keys: none while active, or `Captured` keys only.
            bool                           CaptureActive = false;
            std::function<bool(ImGuiKey)>  Captured;
        };
        // The scene's Ctrl shortcuts (New, Open, Save, Undo, Redo, Play / Stop with Ctrl+P, Pause with Ctrl+Shift+P)
        // and its drawers, after RouteAssetShortcuts.
        void RouteSceneShortcuts(const AssetRoute& route, PanelManager& scenePanels, const SceneCommands& commands);

        struct CloseRequest
        {
            std::vector<AssetEditorWindow*> Editors;
            std::function<bool()>           SceneModified;
            // Asks about the scene's unsaved changes, running `then` unless cancelled.
            std::function<void(std::function<void()>)> ConfirmScene;
            std::function<void()>                      Close;
        };
        // The window's close button and File > Exit: every unsaved asset of every editor (both hosts) asks first, then
        // the scene. True when the editor may close now; otherwise `Close` runs once everything was answered (never
        // after a Cancel).
        bool RequestClose(const CloseRequest& request);
    } // namespace MainWindowCommands
} // namespace Kans
