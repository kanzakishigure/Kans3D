#include "MajorTabs.h"
#include "KansEditorCore/EditorAssetImportService.h"
#include <algorithm>
#include <sstream>
#include <utility>
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "EditorIcons.h"
#include "Widgets.h"

namespace Kans
{
    MajorTabs& MajorTabs::Host(unsigned id)
    {
        if (!id)
            id = ++m_NextID;
        m_NextID = std::max(id, m_NextID);
        for (auto& window : m_Windows)
            if (window->m_ID == id)
                return *window;
        auto& window        = *m_Windows.emplace_back(std::make_unique<MajorTabs>());
        window.m_Root       = this;
        window.m_ID         = id;
        window.m_WindowName = "Editors###KansAssetEditor.Window" + std::to_string(id);
        return window;
    }

    std::string MajorTabs::Session() const
    {
        ImGuiTextBuffer buffer;
        for (const auto& [kind, id] : m_Last)
            buffer.appendf("Last=%u %s\n", id, kind.c_str());
        for (const auto& window : m_Windows)
            for (const auto& entry : window->m_Entries)
                if (window->IndexIn(*entry.Editor, entry.Document) && !entry.Document->IsStartPage() && m_Sources &&
                    !entry.Document->GetFile().empty())
                {
                    const auto path = m_Sources->LogicalSourcePath(entry.Document->GetFile());
                    if (!path.IsValid())
                        continue;
                    buffer.appendf("Tab=%u %d %s %s\n",
                                   window->m_ID,
                                   entry.Document == window->ActiveDocument(),
                                   entry.Editor->GetConfig().Kind.c_str(),
                                   path.ToString().c_str());
                }
        return buffer.c_str();
    }

    void MajorTabs::InstallSettingsHandler()
    {
        m_Settings.Install(
            "EditorWindows",
            [this](const char* key, const char* value) {
                std::istringstream line(value);
                SavedTab           tab {};
                std::string        file;
                if (std::string_view(key) == "Last" && line >> tab.Window >> tab.Kind)
                    m_Last[tab.Kind] = tab.Window;
                else if (std::string_view(key) == "Tab" && line >> tab.Window >> tab.Active >> tab.Kind && tab.Window &&
                         std::getline(line >> std::ws, file))
                {
                    tab.File = std::move(file);
                    m_Restore.push_back(tab);
                }
                m_NextID = std::max(m_NextID, tab.Window);
            },
            [this](ImGuiTextBuffer& buffer) {
                buffer.append(m_ExitSession ? m_ExitSession->c_str() : Session().c_str());
            });
    }

    void MajorTabs::Restore(const std::function<void(AssetEditorWindow&, const std::filesystem::path&)>& open)
    {
        for (const auto& tab : std::exchange(m_Restore, {}))
        {
            if (!m_Sources)
                continue;
            try
            {
                const AssetPath path(std::filesystem::u8path(tab.File));
                if (!path.IsValid())
                    continue;
                const auto      file = m_Sources->ResolveSourcePath(path);
                std::error_code error;
                if (!std::filesystem::is_regular_file(file, error))
                {
                    if (error && error != std::errc::no_such_file_or_directory)
                        CORE_ERROR("Cannot reopen {}: {}", tab.File, error.message());
                    continue;
                }
                // Check the canonical destination too, in case a link now leaves the mount.
                if (m_Sources->LogicalSourcePath(std::filesystem::canonical(file)).ToString() != path.ToString())
                    continue;
                for (auto* editor : m_Editors)
                {
                    if (editor->GetConfig().Kind != tab.Kind || editor->Find(file))
                        continue;
                    m_Restoring = tab.Window;
                    open(*editor, file);
                    m_Restoring.reset();
                    if (auto* doc = editor->Find(file); doc && doc->m_Window)
                    {
                        auto& window = *doc->m_Window;
                        window.m_Request.reset();
                        window.m_Focus      = false;
                        window.m_Background = true;
                        if (tab.Active)
                        {
                            window.m_Active = window.m_Entries.size() - 1;
                            if (editor == m_SceneEditor)
                                m_LevelSelected = false;
                        }
                    }
                    break;
                }
            }
            catch (const std::exception& e)
            {
                m_Restoring.reset();
                CORE_ERROR("Cannot reopen {}: {}", tab.File, e.what());
            }
        }
    }

    void MajorTabs::AddEditor(AssetEditorWindow& editor)
    {
        if (std::find(m_Editors.begin(), m_Editors.end(), &editor) == m_Editors.end())
            m_Editors.push_back(&editor);
        editor.SetFrameDriven(true);
        editor.m_Root = this;
    }

    std::optional<size_t> MajorTabs::IndexIn(const AssetEditorWindow& editor, const AssetEditorDocument* document) const
    {
        const auto& docs = First() ? editor.m_MainDocuments : editor.m_Documents;
        for (size_t i = 0; i < docs.size(); ++i)
            if (docs[i].get() == document && (First() || document->m_Window == this))
                return i;
        return std::nullopt;
    }

    AssetEditorWindow* MajorTabs::EditorOf(size_t tab) const
    {
        return tab >= First() && tab < TabCount() ? m_Entries[tab - First()].Editor : nullptr;
    }

    AssetEditorDocument* MajorTabs::DocumentOf(size_t tab) const
    {
        return tab >= First() && tab < TabCount() ? m_Entries[tab - First()].Document : nullptr;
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
        m_Entries.erase(std::remove_if(m_Entries.begin(),
                                       m_Entries.end(),
                                       [this](const Entry& entry) { return !IndexIn(*entry.Editor, entry.Document); }),
                        m_Entries.end());
        // A tab held by the mouse whose document closed or left the strip: its drag ends.
        if (m_Tabs.Held && std::none_of(m_Entries.begin(), m_Entries.end(), [&](const Entry& entry) { return entry.Document == m_Tabs.Held; }))
        {
            m_Tabs.Held     = nullptr;
            m_Tabs.Detached = false;
        }
        if (First())
            for (AssetEditorWindow* editor : m_Editors)
                for (size_t i = 0; i < editor->MainDocumentCount(); ++i)
                {
                    AssetEditorDocument* document = &editor->GetMainDocument(i);
                    if (std::any_of(m_Entries.begin(), m_Entries.end(), [&](const Entry& entry) {
                            return entry.Document == document;
                        }))
                        continue;
                    // One dropped from its window joins the strip where it was dropped.
                    const auto placed =
                        std::find_if(m_Placements.begin(), m_Placements.end(), [&](const auto& placement) {
                            return placement.first == document;
                        });
                    const size_t at =
                        placed != m_Placements.end() ? std::min(placed->second, m_Entries.size()) : m_Entries.size();
                    m_Entries.insert(m_Entries.begin() + long(at), Entry {editor, document});
                }
        m_Placements.clear();
        if (!active)
        {
            if (!First() && !m_Entries.empty())
                m_Active = 0;
            return;
        }
        m_Active.reset();
        for (size_t i = 0; i < m_Entries.size(); ++i)
            if (m_Entries[i].Document == active->Document)
                m_Active = i;
        // The active tab closed: the tab on its left (Scene for the first).
        if (!m_Active && (was > 0 || !First()) && !m_Entries.empty())
            m_Active = std::min(was ? was - 1 : 0, m_Entries.size() - 1);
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

    void MajorTabs::UpdateStrip()
    {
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
        if (!First())
        {
            if (const auto request = std::exchange(m_Request, std::nullopt))
                for (size_t i = 0; i < m_Entries.size(); ++i)
                    if (m_Entries[i].Document == *request)
                    {
                        m_Active                 = i;
                        auto& editor             = *ActiveEditor();
                        editor.m_Active          = *IndexIn(editor, ActiveDocument());
                        editor.m_PreferredLayout = AssetEditorHost::NewWindow;
                        editor.Touch(ActiveDocument());
                        editor.RememberHost(AssetEditorHost::NewWindow);
                        if (m_Root && m_Root->m_SceneEditor == &editor)
                            m_Root->m_LevelSelected = false;
                    }
            // Opening another asset while a close dialog waits cannot hide its question.
            for (size_t i = 0; i < m_Entries.size(); ++i)
                if (m_Entries[i].Editor->IsAsking() && m_Entries[i].Editor->m_PromptDocument == m_Entries[i].Document)
                    m_Active = i;
            if (auto* editor = ActiveEditor())
                editor->m_WindowShown = true;
        }
    }

    void MajorTabs::Update(bool playing)
    {
        for (auto* editor : m_Editors)
        {
            editor->ApplyMoves();
            editor->m_WindowShown = false;
        }
        UpdateStrip();
        for (auto& window : m_Windows)
            window->UpdateStrip();
        m_Windows.erase(std::remove_if(m_Windows.begin(),
                                       m_Windows.end(),
                                       [](const auto& window) { return window->m_Entries.empty(); }),
                        m_Windows.end());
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
            {
                m_Active.reset();
                m_LevelSelected = true;
            }
            for (size_t i = 0; i < m_Entries.size(); ++i)
                if (m_Entries[i].Document == *request)
                {
                    m_Active = i;
                    // Turning to the tab brings its editor's inner layout here.
                    m_Entries[i].Editor->ShowLayoutIn(AssetEditorHost::MainWindow);
                    m_Entries[i].Editor->RememberHost(AssetEditorHost::MainWindow);
                }
        }
        // Play shows the scene; stopping leaves the tab the user is on.
        if (playing && !m_Playing)
        {
            m_Active.reset();
            m_LevelSelected = true;
        }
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
            editor->CloseDocument(First() ? AssetEditorHost::MainWindow : AssetEditorHost::NewWindow, *index);
    }

    bool MajorTabs::Asking() const
    {
        if (m_Root)
            return m_Root->Asking();
        return std::any_of(m_Editors.begin(), m_Editors.end(), [](const AssetEditorWindow* editor) { return editor->IsAsking(); });
    }

    void MajorTabs::CloseOthers(const AssetEditorDocument* keep)
    {
        if (First())
            CloseOthersFrom(0, keep);
        else
        {
            for (auto entry : m_Entries)
                if (entry.Document != keep && IndexIn(*entry.Editor, entry.Document))
                {
                    entry.Editor->CloseDocument(AssetEditorHost::NewWindow, *IndexIn(*entry.Editor, entry.Document));
                    if (entry.Editor->IsAsking())
                    {
                        entry.Editor->m_AfterClosingAll = [this, keep] { CloseOthers(keep); };
                        return;
                    }
                }
        }
    }

    void MajorTabs::CloseWindow()
    {
        if (Asking())
            return;
        // A single decision covers this window. Keep even clean tabs until it is confirmed.
        std::vector<Entry> dirty;
        for (auto entry : m_Entries)
            if (IndexIn(*entry.Editor, entry.Document) && entry.Document->IsDirty())
                dirty.push_back(entry);
        if (dirty.empty())
            return CloseOthers(nullptr);

        auto& editor             = *dirty.front().Editor;
        auto* document           = dirty.front().Document;
        editor.m_ClosingWindow   = this;
        editor.m_PromptHost      = AssetEditorHost::NewWindow;
        editor.m_PromptDocument  = document;
        editor.m_PromptFile      = dirty.size() == 1 ? document->GetFile().filename().u8string() : "all tabs";
        editor.m_PromptRequested = true;
        editor.m_Unsaved.Request(true, "closing this window", [this, dirty] {
            // A background edit after the prompt was opened has no discard decision.
            for (auto entry : m_Entries)
                if (IndexIn(*entry.Editor, entry.Document) && entry.Document->IsDirty() &&
                    std::none_of(dirty.begin(), dirty.end(), [&](const Entry& asked) {
                        return asked.Document == entry.Document;
                    }))
                    return;
            for (auto entry : m_Entries)
                if (IndexIn(*entry.Editor, entry.Document))
                    entry.Editor->RemoveDocument(entry.Document);
        });
        editor.ActivateDocument(AssetEditorHost::NewWindow, *IndexIn(editor, document));
    }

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
        if (First())
            tabs.push_back({ICON_FA_CUBE, m_Scene.Name, m_Scene.Tooltip, false, &m_Scene, false, m_Scene.Modified});
        for (const Entry& entry : m_Entries)
            tabs.push_back({entry.Editor->GetConfig().DocumentIcon,
                            entry.Document->GetName(),
                            entry.Document->GetFile().u8string(),
                            true,
                            entry.Document,
                            true,
                            entry.Document->IsDirty()});
        const ImRect band    = ImGui::GetCurrentWindow()->MenuBarRect();
        const float  top     = band.Min.y + EditorTheme::Px(6.0f);
        const bool   canDrag = !Asking() && !ImGui::GetTopMostPopupModal();
        m_StripWindow        = ImGui::GetCurrentWindow()->RootWindowDockTree;
        ImGui::PushID("##MajorTabs");
        const auto result =
            DrawBandTabs(tabs, ActiveTab(), top, band.Max.y, left, std::max(left, right), titlebar, m_Tabs, canDrag);
        m_Strip = {left, top, std::max(left, result.Right), band.Max.y};
        if (result.Activated)
            Activate(*result.Activated);
        if (result.Closed)
            Close(*result.Closed);
        if (result.Reordered)
        {
            auto [from, to] = *result.Reordered;
            m_Reorder       = std::pair {DocumentOf(from), to - First()};
            if (!First())
            {
                auto& editor = *EditorOf(from);
                if (EditorOf(to) == &editor)
                    editor.Move(DocumentOf(from), AssetEditorHost::NewWindow, IndexIn(editor, DocumentOf(to)));
            }
        }
        if (result.Dropped)
            Drop(*result.Dropped, result.DropAt);
        const ImVec2 mouse    = ImGui::GetIO().MousePos;
        auto&        root     = m_Root ? *m_Root : *this;
        const bool   incoming = (&root != this && root.DetachedTab()) ||
                                std::any_of(root.m_Windows.begin(), root.m_Windows.end(), [this](const auto& other) {
                                  return other.get() != this && other->DetachedTab();
                                });
        m_DropTarget          = incoming && m_Tabs.Area.Contains(mouse) && BandTabsHoveredWindow() == m_StripWindow;
        if (m_DropTarget)
            DrawBandTabsDropTarget(m_Tabs, BandTabsInsertIndex(m_Tabs, std::nullopt, mouse.x, First()));
        if (result.ContextMenu)
        {
            m_MenuDocument = DocumentOf(*result.ContextMenu);
            ImGui::OpenPopup("##MajorTabMenu");
        }
        DrawTabMenu();
        ImGui::PopID();
        return result.Right;
    }

    void MajorTabs::Drop(size_t tab, ImVec2 at)
    {
        auto& root     = m_Root ? *m_Root : *this;
        auto* editor   = EditorOf(tab);
        auto* document = DocumentOf(tab);
        if (!editor)
            return;
        const auto over = BandTabsHoveredWindow();
        auto       join = [&](MajorTabs& target) {
            if (&target == this || !over || over != target.m_StripWindow || !target.m_Tabs.Area.Contains(at))
                return false;
            const size_t index =
                BandTabsInsertIndex(target.m_Tabs, std::nullopt, at.x, target.First()) - target.First();
            if (target.First())
            {
                target.m_Placements.push_back({document, index});
                editor->Move(document, AssetEditorHost::MainWindow);
            }
            else
                editor->MoveTo(document, target, index);
            return true;
        };
        if (join(root))
            return;
        for (auto& window : root.m_Windows)
            if (join(*window))
                return;
        editor->Move(document, AssetEditorHost::NewWindow, std::nullopt, at);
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
                tab    = i + First();
            }
        Widgets::PushMenuStyle();
        BandTabMenu menu;
        if (document)
        {
            menu.MoveIcon  = First() ? ICON_FA_UP_RIGHT_FROM_SQUARE : ICON_FA_WINDOW_RESTORE;
            menu.MoveLabel = First() ? "Move to New Window" : "Move to Main Window";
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
                    editor->Move(document, First() ? AssetEditorHost::NewWindow : AssetEditorHost::MainWindow);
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

    bool MajorTabs::SceneDetached() const
    {
        return m_SceneEditor && m_SceneEditor->m_WindowShown && !m_LevelSelected &&
               m_SceneEditor->LayoutHost() == AssetEditorHost::NewWindow;
    }

    AssetEditorDocument* MajorTabs::SceneDocument() const
    {
        if (SceneDetached())
            return m_SceneEditor->Active();
        return ActiveEditor() == m_SceneEditor ? ActiveDocument() : nullptr;
    }

    void MajorTabs::DrawContent(PanelManager& scene, ImGuiID sceneDockSpace, bool* toolsStopped, const char* worker)
    {
        AssetEditorWindow* editor = ActiveEditor();
        m_ScenePanels             = &scene;
        m_SceneDock               = sceneDockSpace;
        // The scene owns the drop overlay for every window, even when its dock space isn't drawn.
        if (!SceneActive())
            scene.ApplyPendingDockDrop();
        if (SceneDetached())
        {
            if (SceneActive())
            {
                if (ImGui::Button("Show panels here"))
                    Activate(ActiveTab());
            }
            else
                editor->DrawMainContent();
            return;
        }
        if (SceneActive())
        {
            if (editor)
                editor->m_LayoutFrame = ImGui::GetFrameCount();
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
        if (SceneDetached())
        {
            if (!SceneActive())
                editor->DrawMainPanels();
            return;
        }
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
        if (SceneActive() || (SceneDetached() && m_SceneEditor->KeyboardHere()))
            return false;
        if (!keyboardElsewhere)
            editor->HandleMainShortcuts();
        return true;
    }
} // namespace Kans
