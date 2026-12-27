#include "MajorTabs.h"
#include <algorithm>
#include <utility>
#include "Kans3D/ImGui/EditorTheme.h"
#include "EditorIcons.h"
#include "Widgets.h"

namespace Kans
{
    void MajorTabs::AddEditor(AssetEditorWindow& editor)
    {
        if (std::find(m_Editors.begin(), m_Editors.end(), &editor) == m_Editors.end())
            m_Editors.push_back(&editor);
        editor.SetFrameDriven(true);
    }

    std::optional<size_t> MajorTabs::IndexIn(const AssetEditorWindow& editor, const AssetEditorDocument* document)
    {
        for (size_t i = 0; i < editor.MainDocumentCount(); ++i)
            if (&editor.GetMainDocument(i) == document)
                return i;
        return std::nullopt;
    }

    AssetEditorWindow* MajorTabs::EditorOf(size_t tab) const
    {
        return tab > 0 && tab <= m_Entries.size() ? m_Entries[tab - 1].Editor : nullptr;
    }

    AssetEditorDocument* MajorTabs::DocumentOf(size_t tab) const
    {
        return tab > 0 && tab <= m_Entries.size() ? m_Entries[tab - 1].Document : nullptr;
    }

    void MajorTabs::ShowEditor(const std::string& kind)
    {
        for (auto* editor : m_Editors)
            if (editor->GetConfig().Kind == kind)
                editor->ShowEditor();
    }

    void MajorTabs::Sync()
    {
        // A start page filled since the last frame keeps its place among other kinds.
        for (auto& entry : m_Entries)
            if (entry.Document == entry.Editor->m_ReplacedPage)
                entry.Document = entry.Editor->m_Replacement;
        const std::optional<Entry> active = m_Active ? std::optional<Entry>(m_Entries[*m_Active]) : std::nullopt;
        const size_t               was    = m_Active.value_or(0);
        // Closed documents leave the strip; documents opened since join it at its end.
        m_Entries.erase(std::remove_if(m_Entries.begin(), m_Entries.end(),
                                       [](const Entry& entry) { return !IndexIn(*entry.Editor, entry.Document); }),
                        m_Entries.end());
        // A tab held by the mouse whose document closed or left the strip: its drag ends.
        if (m_Tabs.Held && std::none_of(m_Entries.begin(), m_Entries.end(), [&](const Entry& entry) { return entry.Document == m_Tabs.Held; }))
        {
            m_Tabs.Held     = nullptr;
            m_Tabs.Detached = false;
        }
        for (AssetEditorWindow* editor : m_Editors)
            for (size_t i = 0; i < editor->MainDocumentCount(); ++i)
            {
                AssetEditorDocument* document = &editor->GetMainDocument(i);
                if (std::any_of(m_Entries.begin(), m_Entries.end(), [&](const Entry& entry) { return entry.Document == document; }))
                    continue;
                // One dropped from its window joins the strip where it was dropped.
                const auto placed = std::find_if(m_Placements.begin(), m_Placements.end(),
                                                 [&](const auto& placement) { return placement.first == document; });
                const size_t at = placed != m_Placements.end() ? std::min(placed->second, m_Entries.size()) : m_Entries.size();
                m_Entries.insert(m_Entries.begin() + long(at), Entry {editor, document});
            }
        m_Placements.clear();
        if (!active)
            return;
        m_Active.reset();
        for (size_t i = 0; i < m_Entries.size(); ++i)
            if (m_Entries[i].Document == active->Document)
                m_Active = i;
        // The active tab closed: the tab on its left (Scene for the first).
        if (!m_Active && was > 0 && !m_Entries.empty())
            m_Active = std::min(was - 1, m_Entries.size() - 1);
    }

    void MajorTabs::Show()
    {
        const Entry* active = m_Active ? &m_Entries[*m_Active] : nullptr;
        for (AssetEditorWindow* editor : m_Editors)
        {
            const bool shown = active && active->Editor == editor;
            if (shown)
                if (const auto index = IndexIn(*editor, active->Document))
                    editor->SetMainActive(*index);
            editor->ShowInMain(shown);
        }
    }

    void MajorTabs::Update(bool playing)
    {
        // A tab of an editor's window dropped on the strip in the last frame joins it there; then the moves asked for
        // (drops, context menus) are applied, at this frame boundary.
        for (AssetEditorWindow* editor : m_Editors)
            if (const auto drop = editor->TakeTabDrop())
                if (m_Tabs.Area.Contains(drop->At) && drop->Over && drop->Over == m_StripWindow)
                {
                    m_Placements.push_back({drop->Document, BandTabsInsertIndex(m_Tabs, std::nullopt, drop->At.x, 1) - 1});
                    editor->Move(drop->Document, AssetEditorHost::MainWindow);
                }
        for (AssetEditorWindow* editor : m_Editors)
            editor->ApplyMoves();
        Sync();
        // An asset tab dragged along the strip takes its new place; the active tab stays the active one.
        if (const auto reorder = std::exchange(m_Reorder, std::nullopt))
        {
            const AssetEditorDocument* active = m_Active ? m_Entries[*m_Active].Document : nullptr;
            const auto found = std::find_if(m_Entries.begin(), m_Entries.end(), [&](const Entry& entry) { return entry.Document == reorder->first; });
            if (found != m_Entries.end())
            {
                const Entry moved = *found;
                m_Entries.erase(found);
                m_Entries.insert(m_Entries.begin() + long(std::min(reorder->second, m_Entries.size())), moved);
                for (size_t i = 0; i < m_Entries.size(); ++i)
                    if (m_Entries[i].Document == active)
                        m_Active = i;
            }
        }
        bool front = false;
        for (AssetEditorWindow* editor : m_Editors)
            if (editor->TakeMainActivation())
                if (AssetEditorDocument* document = editor->MainActive())
                    for (size_t i = 0; i < m_Entries.size(); ++i)
                        if (m_Entries[i].Document == document)
                        {
                            m_Active = i;
                            front    = true;
                        }
        // The tab asked for during the last frame (a click on the strip, Used By selecting in the scene).
        if (const auto request = std::exchange(m_Request, std::nullopt))
        {
            if (!*request)
                m_Active.reset();
            for (size_t i = 0; i < m_Entries.size(); ++i)
                if (m_Entries[i].Document == *request)
                {
                    m_Active = i;
                    // Turning to the tab brings its editor's inner layout here.
                    m_Entries[i].Editor->ShowLayoutIn(AssetEditorHost::MainWindow);
                }
        }
        // Play shows the scene; stopping leaves the tab the user is on.
        if (playing && !m_Playing)
            m_Active.reset();
        m_Playing = playing;
        Show();
        // Closed documents are freed only now that the strip no longer holds them; each layout's host is fixed.
        for (AssetEditorWindow* editor : m_Editors)
            editor->BeginFrame();
        // An asset opened or focused in the main window brings the main window to the front.
        ImGuiViewport* main = ImGui::GetMainViewport();
        if (front && main->PlatformWindowCreated && ImGui::GetPlatformIO().Platform_SetWindowFocus)
            ImGui::GetPlatformIO().Platform_SetWindowFocus(main);
    }

    void MajorTabs::Activate(size_t tab) { m_Request = DocumentOf(tab); }

    void MajorTabs::Close(size_t tab)
    {
        AssetEditorWindow*         editor   = EditorOf(tab);
        const AssetEditorDocument* document = DocumentOf(tab);
        if (!editor)
            return;
        if (const auto index = IndexIn(*editor, document))
            editor->CloseDocument(AssetEditorHost::MainWindow, *index);
    }

    bool MajorTabs::Asking() const
    {
        return std::any_of(m_Editors.begin(), m_Editors.end(), [](const AssetEditorWindow* editor) { return editor->IsAsking(); });
    }

    void MajorTabs::CloseOthers(const AssetEditorDocument* keep) { CloseOthersFrom(0, keep); }

    void MajorTabs::CloseOthersFrom(size_t editor, const AssetEditorDocument* keep)
    {
        // Each editor's main-window tabs in turn; the next editor starts once the last one closed all of its (not
        // after a Cancel).
        if (editor < m_Editors.size())
            m_Editors[editor]->CloseOthers(AssetEditorHost::MainWindow, keep, [this, editor, keep] { CloseOthersFrom(editor + 1, keep); });
    }

    bool MajorTabs::DrawMenus()
    {
        AssetEditorWindow* editor = ActiveEditor();
        if (SceneActive() || (editor->MainActive() && editor->MainActive()->IsStartPage()))
            return false;
        editor->DrawMainMenus();
        return true;
    }

    float MajorTabs::DrawStrip(float left, float right, Titlebar& titlebar)
    {
        // Scene cannot move; the asset tabs drag along the strip and off it (not while an unsaved prompt waits).
        std::vector<BandTab> tabs;
        tabs.push_back({ICON_FA_CUBE, m_Scene.Name + (m_Scene.Modified ? " *" : ""), m_Scene.Tooltip, false, &m_Scene, false});
        for (const Entry& entry : m_Entries)
            tabs.push_back({entry.Editor->GetConfig().DocumentIcon, entry.Document->GetName() + (entry.Document->IsDirty() ? " *" : ""),
                            entry.Document->GetFile().u8string(), true, entry.Document, entry.Editor != m_SceneEditor});
        const ImRect band    = ImGui::GetCurrentWindow()->MenuBarRect();
        const float  top     = band.Min.y + EditorTheme::Px(6.0f);
        const bool   canDrag = !Asking() && !ImGui::GetTopMostPopupModal();
        m_StripWindow        = ImGui::GetCurrentWindow()->RootWindowDockTree;
        ImGui::PushID("##MajorTabs");
        const auto result = DrawBandTabs(tabs, ActiveTab(), top, band.Max.y, left, std::max(left, right), titlebar, m_Tabs,
                                         BandTabsFit::ShrinkThenScroll, true, canDrag);
        m_Strip = {left, top, std::max(left, result.Right), band.Max.y};
        if (result.Activated)
            Activate(*result.Activated);
        if (result.Closed)
            Close(*result.Closed);
        if (result.Reordered)
            m_Reorder = std::pair {DocumentOf(result.Reordered->first), result.Reordered->second - 1};
        // Off the strip: into its editor's window, at the place in its row under the mouse, else at its end (the
        // window opens at the cursor when it was closed).
        if (result.Dropped)
            if (AssetEditorWindow* editor = EditorOf(*result.Dropped))
                editor->Move(DocumentOf(*result.Dropped), AssetEditorHost::NewWindow, editor->WindowTabDropIndex(result.DropAt),
                             result.DropAt);
        // A tab dragged off its editor's window over the strip: where it would join, in the drop overlay's look. The
        // window whose kind has a tab dragged off the strip shows the same over its row.
        const AssetEditorDocument* detached = DetachedTab();
        const ImVec2               mouse    = ImGui::GetIO().MousePos;
        m_DropTarget                        = false;
        for (AssetEditorWindow* editor : m_Editors)
        {
            editor->SetIncomingTab(detached && editor->Find(detached->GetFile()) == detached);
            if (editor->DetachedTab() && m_Tabs.Area.Contains(mouse) && BandTabsHoveredWindow() == m_StripWindow)
                m_DropTarget = true;
        }
        if (m_DropTarget)
            DrawBandTabsDropTarget(m_Tabs, BandTabsInsertIndex(m_Tabs, std::nullopt, mouse.x, 1));
        if (result.ContextMenu)
        {
            m_MenuDocument = DocumentOf(*result.ContextMenu);
            ImGui::OpenPopup("##MajorTabMenu");
        }
        DrawTabMenu();
        ImGui::PopID();
        return result.Right;
    }

    void MajorTabs::DrawTabMenu()
    {
        // An asset tab: Move to New Window, Close, Close Others, Close All. Scene: Close Others only (it never moves or
        // closes). Every unsaved document asks first.
        if (!ImGui::BeginPopup("##MajorTabMenu"))
        {
            m_MenuItems.clear();
            return;
        }
        const AssetEditorDocument* document = m_MenuDocument;
        AssetEditorWindow*         editor   = nullptr;
        size_t                     tab      = 0;
        for (size_t i = 0; i < m_Entries.size(); ++i)
            if (m_Entries[i].Document == document)
            {
                editor = m_Entries[i].Editor;
                tab    = i + 1;
            }
        Widgets::PushMenuStyle();
        BandTabMenu menu;
        if (document && editor != m_SceneEditor)
        {
            menu.MoveIcon  = ICON_FA_UP_RIGHT_FROM_SQUARE;
            menu.MoveLabel = "Move to New Window";
        }
        menu.Closable = document != nullptr;
        menu.Enabled  = !Asking() && (!document || editor);
        const BandTabCommand command = DrawBandTabMenu(menu, m_MenuItems);
        Widgets::PopMenuStyle();
        ImGui::EndPopup();
        switch (command)
        {
            case BandTabCommand::Move:
                if (editor)
                    editor->Move(document, AssetEditorHost::NewWindow);
                break;
            case BandTabCommand::Close:
                Close(tab);
                break;
            case BandTabCommand::CloseOthers:
                CloseOthers(document);
                break;
            case BandTabCommand::CloseAll:
                CloseOthers(nullptr);
                break;
            case BandTabCommand::None:
                break;
        }
    }

    void MajorTabs::DrawContent(PanelManager& scene, ImGuiID sceneDockSpace, bool* toolsStopped, const char* worker)
    {
        AssetEditorWindow* editor = ActiveEditor();
        if (SceneActive())
        {
            scene.DrawDockSpace(sceneDockSpace);
            scene.DrawStatusBar(toolsStopped, worker);
            return;
        }
        // The scene's layout stays, unseen: its panels keep their docking. Before the scene has been shown there is no
        // layout yet: the scene builds its default one when it shows.
        if (ImGui::DockBuilderGetNode(sceneDockSpace))
            ImGui::DockSpace(sceneDockSpace, {0.0f, 0.0f}, ImGuiDockNodeFlags_KeepAliveOnly);
        editor->DrawMainContent();
    }

    void MajorTabs::DrawPanels(PanelManager& scene, ImGuiID sceneDockSpace)
    {
        AssetEditorWindow* editor = ActiveEditor();
        if (SceneActive())
        {
            scene.Draw();
            scene.DrawDrawer();
            scene.DrawSidebar();
            return;
        }
        // The scene's panels in its layout do no work; floating ones stay, but for those kept with the scene (the
        // viewport). Before the scene first showed, it has no layout yet: none of its panels draws.
        if (ImGui::DockBuilderGetNode(sceneDockSpace))
            scene.Draw(sceneDockSpace, m_SceneOnly);
        editor->DrawMainPanels();
    }

    bool MajorTabs::HandleShortcuts(bool keyboardElsewhere)
    {
        AssetEditorWindow* editor = ActiveEditor();
        if (SceneActive())
            return false;
        if (!keyboardElsewhere)
            editor->HandleMainShortcuts();
        return true;
    }
} // namespace Kans
