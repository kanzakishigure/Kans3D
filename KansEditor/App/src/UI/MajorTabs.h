#pragma once
#include <imgui.h>
#include <imgui_internal.h>
#include <optional>
#include <string>
#include <vector>
#include "AssetEditorWindow.h"
#include "PanelManager.h"
#include "Titlebar.h"

namespace Kans
{
    // The main window's major tabs, as Unreal's: in the title band after the menus, Scene (the level with every
    // main-window panel; always there, never closed) and a tab per document an asset editor opened in the main window
    // (AssetEditorWindow's main host). The menus, the content under the band and the editing shortcuts follow the active
    // tab. While an asset tab shows, the scene's dock space is kept alive (its panels keep their places) and its docked
    // panels are not drawn.
    class MajorTabs
    {
    public:
        // The editors whose main-window documents get a tab; they must outlive this. From then on Update starts their
        // frames (AssetEditorWindow::BeginFrame).
        void AddEditor(AssetEditorWindow& editor);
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
        size_t               TabCount() const { return 1 + m_Entries.size(); }
        size_t               ActiveTab() const { return m_Active ? *m_Active + 1 : 0; }
        bool                 SceneActive() const { return !m_Active; }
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

        // In the band: the active editor's menus (true), or nothing for Scene (false: the caller draws its menus).
        bool DrawMenus();
        // The tabs between `left` and `right`, each a client region of `titlebar`; they shrink, then scroll, when they
        // do not fit. Returns the right edge of the last tab.
        float DrawStrip(float left, float right, Titlebar& titlebar);
        // Under the band, inside the host window: the scene's layout and status bar, or the active editor's content
        // with the scene's dock space kept alive.
        void DrawContent(PanelManager& scene, ImGuiID sceneDockSpace);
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

    private:
        struct Entry
        {
            AssetEditorWindow*   Editor   = nullptr;
            AssetEditorDocument* Document = nullptr;
        };
        static std::optional<size_t> IndexIn(const AssetEditorWindow& editor, const AssetEditorDocument* document);
        // Entries for the documents opened since, none for those closed; the active one stays, or its left neighbour.
        void Sync();
        // Tells each editor whether its tab is the active one, and which of its documents it shows.
        void Show();

        std::vector<AssetEditorWindow*> m_Editors;
        std::vector<std::string>        m_SceneOnly;
        // The tab Activate asked for: its document, or null for Scene.
        std::optional<const AssetEditorDocument*> m_Request;
        std::vector<Entry>              m_Entries;
        std::optional<size_t>           m_Active; // Into m_Entries; none: Scene.
        SceneTab                        m_Scene;
        bool                            m_Playing = false;
        BandTabsState                   m_Tabs;
        ImRect                          m_Strip;
    };
} // namespace Kans
