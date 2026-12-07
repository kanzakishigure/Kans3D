#pragma once
#include <imgui.h>
#include <imgui_internal.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "KansEditorCore/UnsavedChanges.h"
#include "PanelManager.h"
#include "Titlebar.h"

namespace Kans
{
    // One asset open in an asset editor window: a document tab with its own state (edits, undo, view).
    class AssetEditorDocument
    {
    public:
        virtual ~AssetEditorDocument() = default;
        virtual const std::filesystem::path& GetFile() const = 0;
        // The tab's name: the file's name without its extension.
        virtual std::string GetName() const { return GetFile().stem().u8string(); }
        virtual bool        IsDirty() const = 0;
        // Writes the asset; false when it could not (the document stays unsaved).
        virtual bool Save()   = 0;
        virtual void Revert() = 0;
        virtual bool CanUndo() const = 0;
        virtual bool CanRedo() const = 0;
        virtual void Undo() = 0;
        virtual void Redo() = 0;
        // The contents of one of the window's inner panels (by its id) for this document.
        virtual void DrawPanel(const std::string& panel) = 0;
        // Once a frame while the document is the window's active tab, after its panels (edit tracking).
        virtual void Update() {}
    };

    // An asset editor window, as Unreal's: an OS window of its own with the Kans3D titlebar (the native frame on
    // Windows), which never docks into the main window and takes none of its panels. Its title row holds the Kans3D
    // icon, the window's menus (File, Edit, Asset, Window), a tab per open document and the window buttons; below it
    // the active document's toolbar, the window's own dock layout of inner panels (they dock, collapse and go to a
    // sidebar as the main window's panels, but only inside this window), and a status bar with the main window's
    // drawers. The inner layout belongs to the window, not to a document, and is saved in imgui.ini.
    // A kind of asset editor gives the inner panels and fills them per document (AssetEditorDocument).
    class AssetEditorWindow
    {
    public:
        struct InnerPanel
        {
            std::string      ID; // Unique in the editor: the window's kind, a dot and the panel's name.
            std::string      Title;
            const char*      Icon     = "";
            PanelDock        Dock     = PanelDock::Center;
            bool             Closable = true;
            ImGuiWindowFlags Flags    = 0;
        };
        struct Config
        {
            std::string             Kind;  // Names the window, its imgui.ini sections and its panels' dock class.
            std::string             Title; // The OS window's title.
            const char*             DocumentIcon = "";
            std::vector<InnerPanel> Panels;
            // The default inner layout's shares (see PanelManager::SetDefaultShares).
            float LeftShare = 0.3f, RightShare = 0.25f, BottomShare = 0.25f;
        };
        // The toolbar's buttons, left to right.
        enum class Action
        {
            Save,
            Revert,
            Undo,
            Redo,
            FindInContentBrowser,
        };
        static const char* ActionName(Action action);

        explicit AssetEditorWindow(Config config);
        ~AssetEditorWindow();
        AssetEditorWindow(const AssetEditorWindow&)            = delete;
        AssetEditorWindow& operator=(const AssetEditorWindow&) = delete;

        // A drawer on the status bar, opening a main-window panel (Content Browser, Console) over this window's
        // layout; it never docks here. Call before InstallSettingsHandler.
        void AddDrawer(const PanelSpec& spec, std::function<void()> draw, ImGuiKeyChord shortcut = 0);
        // Find in Content Browser shows the document's file in the main window's Content Browser.
        void SetFindInContentBrowser(std::function<void(const std::filesystem::path&)> find) { m_Find = std::move(find); }
        // The inner layout in imgui.ini; install before the first frame, uninstall before the window is destroyed.
        void InstallSettingsHandler();
        void UninstallSettingsHandler() { m_Panels.UninstallSettingsHandler(); }

        // Adds the document as a tab of the window (opening the window) and brings the window to the front; a
        // document whose file is open already only focuses its tab. Returns the document shown.
        AssetEditorDocument& Open(std::unique_ptr<AssetEditorDocument> document);
        // Focuses the tab of the open file (and brings the window to the front); false when it is not open.
        bool                 Focus(const std::filesystem::path& file);
        AssetEditorDocument* Find(const std::filesystem::path& file) const;
        bool                 IsOpen() const { return !m_Documents.empty(); }
        size_t               DocumentCount() const { return m_Documents.size(); }
        AssetEditorDocument& GetDocument(size_t index) const { return *m_Documents[index]; }
        AssetEditorDocument* Active() const;
        size_t               ActiveIndex() const { return m_Active; }

        // Closes the tab; a document with unsaved changes asks first (Save, Don't Save, Cancel). The last tab closes
        // the window.
        void CloseDocument(size_t index);
        // Closes every tab, asking about each unsaved one in turn; `then` runs once all are closed (not when one
        // was cancelled). The window's close button and the main editor's closing use it.
        void CloseAll(std::function<void()> then = {});
        bool HasUnsavedChanges() const;
        // Waiting for the user's answer about unsaved changes.
        bool IsAsking() const { return m_PromptRequested || m_Unsaved.Asking(); }

        // Runs an action on the active document (the toolbar's buttons and the menus).
        void Run(Action action);
        void SaveAll();

        // Draws the window and its panels (nothing while no document is open).
        void Draw();
        // The window or one of its panels has the keyboard: Ctrl+S, Ctrl+Z and Ctrl+Y act on the active document,
        // Ctrl+Space toggles the Content Browser drawer here.
        bool HasFocus() const { return m_Focused; }
        void HandleShortcuts();

        // Whether the viewport is the OS window of an asset editor window.
        static bool OwnsViewport(const ImGuiViewport* viewport);
        const std::string& WindowName() const { return m_WindowName; }
        ImGuiViewport*     GetViewport() const { return m_Viewport; }
        ImGuiWindow*       HostWindow() const;
        const Titlebar&    GetTitlebar() const { return m_Titlebar; }
        PanelManager&      Panels() { return m_Panels; }
        const Config&      GetConfig() const { return m_Config; }
        ImGuiID            DockSpace() const { return m_DockSpace; }
        ImGuiID            DockClass() const { return m_Class; }
        // For tests: the toolbar's buttons and the document tabs as the last frame drew them (screen pixels).
        struct Button
        {
            Action Kind;
            ImRect Rect;
            bool   Enabled = true;
        };
        const std::vector<Button>& ToolbarButtons() const { return m_Buttons; }
        ImRect                     TabRect(size_t index) const;
        ImRect                     TabCloseRect(size_t index) const;
        ImRect                     MenuBarRect() const { return m_Band; }
        // The unsaved-changes prompt's Save, Don't Save and Cancel buttons while it is open (empty otherwise).
        ImRect PromptButton(UnsavedChanges::Choice choice) const { return m_PromptButtons[int(choice)]; }
        bool   IsPromptOpen() const { return m_PromptOpen; }

    private:
        void DrawTitleRow(bool owned, bool native, bool maximized);
        void DrawMenus();
        void DrawTabs(float left, float right);
        void DrawToolbar();
        void DrawPrompt();
        void RemoveDocument(size_t index);
        void ContinueClosingAll();
        void PlaceOnMonitor();

        Config                                            m_Config;
        std::string                                       m_WindowName;
        ImGuiID                                           m_DockSpace = 0, m_Class = 0;
        PanelManager                                      m_Panels;
        std::vector<std::unique_ptr<AssetEditorDocument>> m_Documents;
        size_t                                            m_Active = 0;
        std::function<void(const std::filesystem::path&)> m_Find;
        ImGuiViewport*                                    m_Viewport = nullptr;
        Titlebar                                          m_Titlebar;
        bool   m_Appearing = false, m_Focus = false, m_Focused = false, m_Moving = false, m_SelectTab = false;
        ImVec2 m_Grab {};
        ImRect m_Band;
        std::vector<Button>                     m_Buttons;
        std::vector<std::pair<ImRect, ImRect>>  m_Tabs; // Each tab and its close button.
        UnsavedChanges                          m_Unsaved;
        bool                                    m_PromptRequested = false, m_PromptOpen = false;
        ImRect                                  m_PromptButtons[3];
        std::string                             m_PromptFile;
        bool                                    m_ClosingAll = false;
        std::function<void()>                   m_AfterClosingAll;
    };
} // namespace Kans
