#include "MajorTabs.h"
#include <algorithm>
#include <utility>
#include "Kans3D/ImGui/EditorTheme.h"
#include "EditorIcons.h"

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

    void MajorTabs::Sync()
    {
        const std::optional<Entry> active = m_Active ? std::optional<Entry>(m_Entries[*m_Active]) : std::nullopt;
        const size_t               was    = m_Active.value_or(0);
        // Closed documents leave the strip; documents opened since join it at its end.
        m_Entries.erase(std::remove_if(m_Entries.begin(), m_Entries.end(),
                                       [](const Entry& entry) { return !IndexIn(*entry.Editor, entry.Document); }),
                        m_Entries.end());
        for (AssetEditorWindow* editor : m_Editors)
            for (size_t i = 0; i < editor->MainDocumentCount(); ++i)
            {
                AssetEditorDocument* document = &editor->GetMainDocument(i);
                if (std::none_of(m_Entries.begin(), m_Entries.end(), [&](const Entry& entry) { return entry.Document == document; }))
                    m_Entries.push_back({editor, document});
            }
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
            editor->ShowInMain(shown);
            if (shown)
                if (const auto index = IndexIn(*editor, active->Document))
                    editor->SetMainActive(*index);
        }
    }

    void MajorTabs::Update(bool playing)
    {
        Sync();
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

    bool MajorTabs::DrawMenus()
    {
        AssetEditorWindow* editor = ActiveEditor();
        if (!editor)
            return false;
        editor->DrawMainMenus();
        return true;
    }

    float MajorTabs::DrawStrip(float left, float right, Titlebar& titlebar)
    {
        std::vector<BandTab> tabs;
        tabs.push_back({ICON_FA_CUBE, m_Scene.Name + (m_Scene.Modified ? " *" : ""), m_Scene.Tooltip, false});
        for (const Entry& entry : m_Entries)
            tabs.push_back({entry.Editor->GetConfig().DocumentIcon, entry.Document->GetName() + (entry.Document->IsDirty() ? " *" : ""),
                            entry.Document->GetFile().u8string(), true});
        const ImRect band   = ImGui::GetCurrentWindow()->MenuBarRect();
        const float  top    = band.Min.y + EditorTheme::Px(6.0f);
        ImGui::PushID("##MajorTabs");
        const auto result = DrawBandTabs(tabs, ActiveTab(), top, band.Max.y, left, std::max(left, right), titlebar, m_Tabs,
                                         BandTabsFit::ShrinkThenScroll, true);
        ImGui::PopID();
        m_Strip = {left, top, std::max(left, result.Right), band.Max.y};
        if (result.Activated)
            Activate(*result.Activated);
        if (result.Closed)
            Close(*result.Closed);
        return result.Right;
    }

    void MajorTabs::DrawContent(PanelManager& scene, ImGuiID sceneDockSpace)
    {
        AssetEditorWindow* editor = ActiveEditor();
        if (!editor)
        {
            scene.DrawDockSpace(sceneDockSpace);
            scene.DrawStatusBar();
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
        if (!editor)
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
        if (!editor)
            return false;
        if (!keyboardElsewhere)
            editor->HandleMainShortcuts();
        return true;
    }
} // namespace Kans
