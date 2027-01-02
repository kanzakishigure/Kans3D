#pragma once
#include <imgui.h>
#include <imgui_internal.h>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include "UI/Windows/AssetEditorWindow.h"
#include "PanelManager.h"
#include "UI/Windows/Titlebar.h"

namespace Kans
{
    class EditorAssetImportService;

    // Each host owns an ordered strip. The main host also owns the detached hosts and drives
    // all changes at the frame boundary, before any editor submits its panel layout.
    class MajorTabs
    {
    public:
        // The editors whose main-window documents get a tab; they must outlive this. From then on Update starts their
        // frames (AssetEditorWindow::BeginFrame).
        void                 AddEditor(AssetEditorWindow& editor);
        void                 InstallSettingsHandler();
        void                 SetSources(const EditorAssetImportService* sources) { m_Sources = sources; }
        void                 Restore(const std::function<void(AssetEditorWindow&, const std::filesystem::path&)>& open);
        std::string          Session() const;
        void                 KeepSession(std::string session) { m_ExitSession = std::move(session); }
        void                 UninstallSettingsHandler() { m_Settings.Detach(); }
        AssetEditorDocument* SceneDocument() const;
        bool                 SceneDetached() const;
        bool                 SceneVisible() const { return SceneActive() || SceneDetached(); }
        void UseScenePanels(AssetEditorWindow& editor) { m_SceneEditor = &editor; }
        void ShowEditor(const std::string& kind);
        // Scene panels never drawn while an asset tab is active, docked in the scene's layout or floating (the
        // viewport: it renders the scene inside its panel).
        void KeepWithScene(std::string panelId) { m_SceneOnly.push_back(std::move(panelId)); }

        struct SceneTab
        {
            std::string Name;
            bool        Modified = false;
            std::string Tooltip;
        };
        void SetScene(SceneTab scene) { m_Scene = std::move(scene); }

        // Once a frame before the band, the frame boundary: follows the documents the editors opened, focused or closed
        // (one opened or focused becomes the active tab and brings the main window to the front), applies the tab
        // Activate asked for during the last frame, and activates Scene when Play starts (`playing` turns true;
        // stopping does not switch back). The active tab and each editor's layout host stay fixed until the next call.
        void Update(bool playing);

        // Tab 0 is Scene; the asset tabs follow in the order they opened.
        size_t               TabCount() const { return First() + m_Entries.size(); }
        size_t               ActiveTab() const { return m_Active ? *m_Active + First() : 0; }
        bool                 SceneActive() const { return !m_Active || ActiveEditor() == m_SceneEditor; }
        AssetEditorWindow*   EditorOf(size_t tab) const;
        AssetEditorDocument* DocumentOf(size_t tab) const;
        AssetEditorWindow*   ActiveEditor() const { return EditorOf(ActiveTab()); }
        AssetEditorDocument* ActiveDocument() const { return DocumentOf(ActiveTab()); }
        // From the next Update (the frame boundary): asked during drawing, a change now would draw the old tab's
        // content and the new one's in the same frame.
        void                 Activate(size_t tab);
        void                 ActivateScene() { Activate(0); }
        // Closes an asset tab (its document asks first when it has unsaved changes).
        void Close(size_t tab);
        // Every asset tab but `keep`'s (none: all of them), one after the other; an unsaved one asks first, and Cancel
        // stops the rest.
        void CloseOthers(const AssetEditorDocument* keep);

        // In the band: the active editor's menus (true), or nothing for Scene (false: the caller draws its menus).
        bool DrawMenus();
        // The tabs between `left` and `right`, each a client region of `titlebar`; they shrink, then scroll, when they
        // do not fit. Returns the right edge of the last tab.
        float DrawStrip(float left, float right, Titlebar& titlebar);
        // Under the band, inside the host window: the scene's layout and status bar, or the active editor's content
        // with the scene's dock space kept alive.
        void DrawContent(PanelManager& scene, ImGuiID sceneDockSpace, bool* toolsStopped = nullptr, const char* worker = "");
        // After the host window: the scene's panels, drawer and sidebar, or (an asset tab) only the scene's panels
        // outside its layout and the editor's inner panels.
        void DrawPanels(PanelManager& scene, ImGuiID sceneDockSpace);
        // Ctrl+S, Ctrl+Z, Ctrl+Y and Ctrl+Space while an asset tab is active: its editor's (unless `keyboardElsewhere`,
        // another editor holding the keyboard). True when the scene must not take them.
        bool HandleShortcuts(bool keyboardElsewhere = false);

        // For tests: the tabs as the last frame drew them (screen pixels; empty when scrolled out of view).
        ImRect TabRect(size_t tab) const { return tab < m_Tabs.Rects.size() ? m_Tabs.Rects[tab].first : ImRect {}; }
        ImRect TabCloseRect(size_t tab) const { return tab < m_Tabs.Rects.size() ? m_Tabs.Rects[tab].second : ImRect {}; }
        ImRect StripRect() const { return m_Strip; }
        // The row the strip may fill (a tab dropped there joins it).
        ImRect StripArea() const { return m_Tabs.Area; }
        // The asset tab dragged off the strip now (its ghost follows the mouse).
        const AssetEditorDocument* DetachedTab() const { return static_cast<const AssetEditorDocument*>(m_Tabs.DetachedKey()); }
        // A tab of an editor's window over the strip this frame: the strip showed where it would join.
        bool ShowsDropTarget() const { return m_DropTarget; }
        // The tab context menu's item with `label` while it is open (empty otherwise).
        ImRect TabMenuItem(const std::string& label) const { return BandTabMenuItem(m_MenuItems, label); }

    private:
        friend class AssetEditorWindow;
        const EditorAssetImportService* m_Sources = nullptr;
        struct SavedTab
        {
            unsigned    Window;
            bool        Active;
            std::string Kind;
            std::string File;
        };
        std::map<std::string, unsigned>         m_Last;
        std::vector<SavedTab>                   m_Restore;
        std::optional<std::string>              m_ExitSession;
        unsigned                                m_ID = 0, m_NextID = 0;
        std::optional<unsigned>                 m_Restoring;
        MajorTabs&                              Host(unsigned id);
        PanelManager*                           m_ScenePanels   = nullptr;
        ImGuiID                                 m_SceneDock     = 0;
        bool                                    m_LevelSelected = true;
        MajorTabs*                              m_Root = nullptr; // A detached strip belongs to the main strip.
        std::vector<std::unique_ptr<MajorTabs>> m_Windows;
        std::string                             m_WindowName;
        ImGuiViewport*                          m_Viewport = nullptr;
        Titlebar                                m_Titlebar;
        bool   m_Appearing = true, m_Focus = false, m_Focused = false, m_Moving = false, m_Background = false;
        ImVec2 m_Grab {};
        ImRect m_Band;
        std::optional<ImVec2> m_OpenAt;
        void                  DrawWindow(AssetEditorWindow& editor);
        void                  DrawTitleRow(AssetEditorWindow& editor, bool owned, bool native, bool maximized);
        void                  PlaceOnMonitor();
        void                  UpdateStrip();
        size_t                First() const { return m_WindowName.empty() ? 1 : 0; }
        void                  Drop(size_t tab, ImVec2 at);
        void                  CloseWindow();
        struct Entry
        {
            AssetEditorWindow*   Editor   = nullptr;
            AssetEditorDocument* Document = nullptr;
        };
        std::optional<size_t> IndexIn(const AssetEditorWindow& editor, const AssetEditorDocument* document) const;
        // Entries for the documents opened since, none for those closed; the active one stays, or its left neighbour.
        void Sync();
        // Tells each editor whether its tab is the active one, and which of its documents it shows.
        void Show();
        // Whether an editor waits for an answer about unsaved changes (no tab drags meanwhile).
        bool Asking() const;
        void CloseOthersFrom(size_t editor, const AssetEditorDocument* keep);
        void DrawTabMenu();

        std::vector<AssetEditorWindow*> m_Editors;
        std::vector<std::string>        m_SceneOnly;
        // The tab Activate asked for: its document, or null for Scene.
        std::optional<const AssetEditorDocument*> m_Request;
        std::vector<Entry>              m_Entries;
        std::optional<size_t>           m_Active; // Into m_Entries; none: Scene.
        AssetEditorWindow*              m_SceneEditor = nullptr;
        SceneTab                        m_Scene;
        bool                            m_Playing = false;
        BandTabsState                   m_Tabs;
        ImRect                          m_Strip;
        const ImGuiWindow*              m_StripWindow = nullptr; // The window the strip is drawn in (its root).
        // Applied at the next Update: an asset tab dragged to another place in the strip (its index among the asset
        // tabs), and where documents dropped from an editor's window join it.
        std::optional<std::pair<const AssetEditorDocument*, size_t>> m_Reorder;
        std::vector<std::pair<const AssetEditorDocument*, size_t>>  m_Placements;
        bool                                                         m_DropTarget = false;
        // The tab whose context menu is open: its document, or null for Scene.
        const AssetEditorDocument* m_MenuDocument = nullptr;
        BandTabMenuItems           m_MenuItems;
        IniSection                 m_Settings;
    };
} // namespace Kans
