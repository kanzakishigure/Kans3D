#include "AssetEditorWindow.h"
#include <algorithm>
#include <cfloat>
#include <cstring>
#include <optional>
#include "Kans3D/Core/WindowGeometry.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/ImGui/PlatformWindowFrames.h"
#include "EditorIcons.h"
#include "Widgets.h"

namespace Kans
{
    namespace
    {
        constexpr const char* WindowTag = "###KansAssetEditor.";

        // Frame padding that makes the menu bar the titlebar's band, with centred labels (as the main window's).
        ImVec2 BandPadding() { return {EditorTheme::Px(10.0f), (Titlebar::BandHeight() - ImGui::GetFontSize()) * 0.5f}; }

        ImVec2 FirstSize(ImVec2 workSize) { return {std::min(1280.0f, workSize.x - 80.0f), std::min(800.0f, workSize.y - 80.0f)}; }
        ImVec2 MinimumSize() { return {640.0f, 420.0f}; }

        bool SameFile(const std::filesystem::path& a, const std::filesystem::path& b)
        {
            std::error_code ea, eb;
            const auto      left  = std::filesystem::weakly_canonical(a, ea);
            const auto      right = std::filesystem::weakly_canonical(b, eb);
            return (ea ? a.lexically_normal() : left) == (eb ? b.lexically_normal() : right);
        }

        const char* ActionIcon(AssetEditorWindow::Action action)
        {
            switch (action)
            {
                case AssetEditorWindow::Action::Save:
                    return ICON_FA_FLOPPY_DISK;
                case AssetEditorWindow::Action::Revert:
                    return ICON_FA_CLOCK_ROTATE_LEFT;
                case AssetEditorWindow::Action::Undo:
                    return ICON_FA_ROTATE_LEFT;
                case AssetEditorWindow::Action::Redo:
                    return ICON_FA_ROTATE_RIGHT;
                case AssetEditorWindow::Action::FindInContentBrowser:
                    return ICON_FA_FOLDER_OPEN;
            }
            return "";
        }
    } // namespace

    const char* AssetEditorWindow::ActionName(Action action)
    {
        switch (action)
        {
            case Action::Save:
                return "Save";
            case Action::Revert:
                return "Revert";
            case Action::Undo:
                return "Undo";
            case Action::Redo:
                return "Redo";
            case Action::FindInContentBrowser:
                return "Find in Content Browser";
        }
        return "";
    }

    AssetEditorWindow::AssetEditorWindow(Config config) : m_Config(std::move(config))
    {
        m_WindowName = m_Config.Title + WindowTag + m_Config.Kind;
        m_Class      = ImHashStr(("KansAssetEditor." + m_Config.Kind).c_str());
        m_DockSpace  = ImHashStr(("KansAssetEditor." + m_Config.Kind + ".DockSpace").c_str());
        m_Panels.SetWindowClass(m_Class);
        m_Panels.SetNamePrefix("Kans" + m_Config.Kind);
        m_Panels.SetDefaultShares(m_Config.LeftShare, m_Config.RightShare, m_Config.BottomShare);
        for (const auto& inner : m_Config.Panels)
        {
            PanelSpec spec;
            spec.ID       = inner.ID;
            spec.Title    = inner.Title;
            spec.Icon     = inner.Icon;
            spec.Category = PanelCategory::Assets;
            spec.Dock     = inner.Dock;
            spec.Closable = inner.Closable;
            spec.Flags    = inner.Flags;
            m_Panels.Register(spec, [this, id = inner.ID] {
                if (AssetEditorDocument* document = Active())
                {
                    ImGui::PushID(document);
                    document->DrawPanel(id);
                    ImGui::PopID();
                }
            });
        }
    }

    AssetEditorWindow::~AssetEditorWindow() = default;

    void AssetEditorWindow::AddDrawer(const PanelSpec& spec, std::function<void()> draw, ImGuiKeyChord shortcut)
    {
        PanelSpec drawer  = spec;
        drawer.DrawerOnly = true; // A main-window panel: shown here as its drawer only, never docked.
        m_Panels.Register(drawer, std::move(draw));
        m_Panels.RegisterDrawer(drawer.ID, shortcut);
    }

    void AssetEditorWindow::InstallSettingsHandler() { m_Panels.InstallSettingsHandler(); }

    bool AssetEditorWindow::OwnsViewport(const ImGuiViewport* viewport)
    {
        const auto*        owner  = viewport ? static_cast<const ImGuiViewportP*>(viewport) : nullptr;
        const ImGuiWindow* window = owner ? owner->Window : nullptr;
        return window && std::strstr(window->Name, WindowTag) != nullptr;
    }

    ImGuiWindow* AssetEditorWindow::HostWindow() const
    {
        ImGuiWindow* window = ImGui::FindWindowByName(m_WindowName.c_str());
        return window && window->Active ? window : nullptr;
    }

    AssetEditorDocument* AssetEditorWindow::Active() const
    {
        return m_Active < m_Documents.size() ? m_Documents[m_Active].get() : nullptr;
    }

    AssetEditorDocument* AssetEditorWindow::Find(const std::filesystem::path& file) const
    {
        for (const auto& document : m_Documents)
            if (SameFile(document->GetFile(), file))
                return document.get();
        return nullptr;
    }

    bool AssetEditorWindow::Focus(const std::filesystem::path& file)
    {
        for (size_t i = 0; i < m_Documents.size(); ++i)
            if (SameFile(m_Documents[i]->GetFile(), file))
            {
                m_Active    = i;
                m_SelectTab = true;
                m_Focus     = true;
                return true;
            }
        return false;
    }

    AssetEditorDocument& AssetEditorWindow::Open(std::unique_ptr<AssetEditorDocument> document)
    {
        if (Focus(document->GetFile()))
            return *m_Documents[m_Active];
        if (m_Documents.empty())
        {
            m_Appearing = true;
            m_Moving    = false;
            m_Viewport  = nullptr;
        }
        m_Documents.push_back(std::move(document));
        m_Active    = m_Documents.size() - 1;
        m_SelectTab = true;
        m_Focus     = true;
        return *m_Documents.back();
    }

    void AssetEditorWindow::RemoveDocument(size_t index)
    {
        if (index >= m_Documents.size())
            return;
        m_Documents.erase(m_Documents.begin() + long(index));
        if (m_Active > index || m_Active >= m_Documents.size())
            m_Active = m_Active > 0 ? m_Active - 1 : 0;
        if (m_Documents.empty())
        {
            // The last tab closes the window.
            m_Panels.CloseDrawer();
            m_Viewport = nullptr;
            m_Moving   = false;
            m_Focused  = false;
        }
    }

    void AssetEditorWindow::CloseDocument(size_t index)
    {
        if (index >= m_Documents.size() || IsAsking())
            return;
        AssetEditorDocument& document = *m_Documents[index];
        const auto           file     = document.GetFile();
        m_Active                      = index;
        m_PromptFile                  = file.filename().u8string();
        m_Unsaved.Request(document.IsDirty(), "closing it", [this, file] {
            for (size_t i = 0; i < m_Documents.size(); ++i)
                if (m_Documents[i]->GetFile() == file)
                {
                    RemoveDocument(i);
                    return;
                }
        });
        m_PromptRequested = m_Unsaved.Asking();
        if (m_PromptRequested)
            m_Focus = true;
    }

    void AssetEditorWindow::CloseAll(std::function<void()> then)
    {
        m_ClosingAll      = true;
        m_AfterClosingAll = std::move(then);
        ContinueClosingAll();
    }

    void AssetEditorWindow::ContinueClosingAll()
    {
        while (m_ClosingAll && !IsAsking())
        {
            if (m_Documents.empty())
            {
                m_ClosingAll = false;
                if (auto then = std::exchange(m_AfterClosingAll, {}))
                    then();
                return;
            }
            const size_t before = m_Documents.size();
            CloseDocument(0);
            if (m_Documents.size() == before && !IsAsking())
                return; // Nothing closed and nothing asked: try again next frame.
        }
    }

    bool AssetEditorWindow::HasUnsavedChanges() const
    {
        return std::any_of(m_Documents.begin(), m_Documents.end(), [](const auto& document) { return document->IsDirty(); });
    }

    void AssetEditorWindow::Run(Action action)
    {
        AssetEditorDocument* document = Active();
        if (!document)
            return;
        switch (action)
        {
            case Action::Save:
                document->Save();
                break;
            case Action::Revert:
                document->Revert();
                break;
            case Action::Undo:
                document->Undo();
                break;
            case Action::Redo:
                document->Redo();
                break;
            case Action::FindInContentBrowser:
                if (m_Find)
                    m_Find(document->GetFile());
                break;
        }
    }

    void AssetEditorWindow::SaveAll()
    {
        for (const auto& document : m_Documents)
            if (document->IsDirty())
                document->Save();
    }

    void AssetEditorWindow::HandleShortcuts()
    {
        const ImGuiIO& io = ImGui::GetIO();
        if (!m_Focused || io.WantTextInput || IsAsking() || !io.KeyCtrl)
            return;
        if (ImGui::IsKeyPressed(ImGuiKey_S, false) && !io.KeyShift)
            Run(Action::Save);
        else if (ImGui::IsKeyPressed(ImGuiKey_Z, true))
            Run(io.KeyShift ? Action::Redo : Action::Undo);
        else if (ImGui::IsKeyPressed(ImGuiKey_Y, true))
            Run(Action::Redo);
        m_Panels.HandleDrawerShortcuts();
    }

    ImRect AssetEditorWindow::TabRect(size_t index) const { return index < m_Tabs.size() ? m_Tabs[index].first : ImRect {}; }
    ImRect AssetEditorWindow::TabCloseRect(size_t index) const { return index < m_Tabs.size() ? m_Tabs[index].second : ImRect {}; }

    void AssetEditorWindow::Draw()
    {
        using EditorTheme::Px;
        m_Buttons.clear();
        m_Tabs.clear();
        if (m_Documents.empty())
        {
            m_Viewport   = nullptr;
            m_Focused    = false;
            m_PromptOpen = false;
            ContinueClosingAll();
            return;
        }
        HandleShortcuts();
        // A platform window of its own without the OS's decoration: the Kans3D titlebar is its menu bar.
        ImGuiWindowClass windowClass;
        windowClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge | ImGuiViewportFlags_NoDecoration;
        ImGui::SetNextWindowClass(&windowClass);
        const ImGuiViewport* main = ImGui::GetMainViewport();
        ImGui::SetNextWindowSize(FirstSize(main->WorkSize), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowPos(main->GetCenter(), ImGuiCond_FirstUseEver, {0.5f, 0.5f});
        ImGui::SetNextWindowSizeConstraints(MinimumSize(), {FLT_MAX, FLT_MAX});
        const ImGuiIO& io = ImGui::GetIO();
        if (m_Focus)
            ImGui::SetNextWindowFocus();
        if (m_Moving)
            ImGui::SetNextWindowPos({io.MousePos.x - m_Grab.x, io.MousePos.y - m_Grab.y});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, BandPadding()); // The menu bar is the band's height.
        ImGui::PushStyleColor(ImGuiCol_WindowBg, EditorTheme::Colors().App);
        ImGui::PushStyleColor(ImGuiCol_MenuBarBg, EditorTheme::Colors().App);
        const bool shown = ImGui::Begin(m_WindowName.c_str(),
                                        nullptr,
                                        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking |
                                            ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                                            ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_MenuBar);
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(4);
        if (shown)
        {
            if (m_Appearing)
            {
                PlaceOnMonitor();
                m_Appearing = false;
            }
            m_Viewport           = ImGui::GetWindowViewport();
            const bool owned     = m_Viewport && m_Viewport != main;
            const bool native    = owned && PlatformWindowFrames::HasNativeFrame(m_Viewport);
            const bool maximized = owned && PlatformWindowFrames::IsMaximized(m_Viewport);
            // Opened again (another document, or one already open): the OS window comes to the front too.
            if (m_Focus && owned && m_Viewport->PlatformWindowCreated && ImGui::GetPlatformIO().Platform_SetWindowFocus)
                ImGui::GetPlatformIO().Platform_SetWindowFocus(m_Viewport);
            DrawTitleRow(owned, native, maximized);
            if (!m_Documents.empty())
            {
                DrawToolbar();
                // The inner layout under the toolbar, inset by the layout gap, above the status bar.
                m_Panels.DrawDockSpace(m_DockSpace);
                m_Panels.DrawStatusBar();
            }
            DrawPrompt();
        }
        ImGui::End();
        m_Focus = false;
        if (!m_Documents.empty())
        {
            m_Panels.Draw();
            m_Panels.DrawDrawer();
            m_Panels.DrawSidebar();
            if (AssetEditorDocument* document = Active())
                document->Update();
        }
        // The keyboard is here while the window, one of its panels (docked or floating) or its drawer has it.
        const ImGuiWindow* nav  = GImGui->NavWindow;
        const ImGuiWindow* host = HostWindow();
        m_Focused = host && nav &&
                    (nav->RootWindowDockTree == host || nav->RootWindow == host ||
                     nav->RootWindow->WindowClass.ClassId == m_Class || nav->RootWindow == m_Panels.DrawerWindow() ||
                     nav->RootWindow == m_Panels.SidebarWindow());
        ContinueClosingAll();
    }

    void AssetEditorWindow::DrawTitleRow(bool owned, bool native, bool maximized)
    {
        using EditorTheme::Px;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, BandPadding());
        const bool bar = ImGui::BeginMenuBar();
        ImGui::PopStyleVar();
        if (!bar)
            return;
        const ImRect band = ImGui::GetCurrentWindow()->MenuBarRect();
        m_Band            = band;
        m_Titlebar.Begin(band.Min, band.Max, m_Viewport->Pos);
        // The Kans3D icon, the window's menus, a tab per document, the window buttons.
        ImGui::GetCurrentWindow()->DC.CursorPos.x = m_Titlebar.Icon(band.Min.x + Px(EditorTheme::Space3)) + Px(EditorTheme::Space1);
        const float menusLeft = ImGui::GetCursorScreenPos().x;
        DrawMenus();
        const float menusRight = ImGui::GetCursorScreenPos().x;
        m_Titlebar.Client({menusLeft, band.Min.y}, {menusRight, band.Max.y});
        DrawTabs(menusRight + Px(EditorTheme::Space3), m_Titlebar.ButtonsLeft() - Px(EditorTheme::Space2));
        const auto clicked =
            m_Titlebar.WindowButtons(maximized, native ? PlatformWindowFrames::GetButtonState(m_Viewport) : TitlebarButtonState {}, native);
        m_Titlebar.End();
        ImGui::EndMenuBar();
        if (owned)
            PlatformWindowFrames::SetHitTest(m_Viewport, [regions = m_Titlebar.Regions()](int x, int y) {
                return regions.HitTest(float(x), float(y));
            });
        if (clicked == Titlebar::Button::Close)
            CloseAll(); // Each unsaved document asks first.
        else if (clicked == Titlebar::Button::Minimize && owned)
            PlatformWindowFrames::Minimize(m_Viewport);
        else if (clicked == Titlebar::Button::Maximize && owned)
            PlatformWindowFrames::ToggleMaximize(m_Viewport);
        // The blank titlebar moves the window and a double click maximizes it (Windows does both natively).
        const ImGuiIO& io = ImGui::GetIO();
        if (!m_Viewport)
            return;
        const ImVec2 local {io.MousePos.x - m_Viewport->Pos.x, io.MousePos.y - m_Viewport->Pos.y};
        const bool   onBlank = ImGui::IsWindowHovered() && m_Titlebar.Regions().HitTest(local.x, local.y) == TitlebarHit::Caption;
        if (onBlank && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && owned)
            PlatformWindowFrames::ToggleMaximize(m_Viewport);
        else if (onBlank && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !maximized)
        {
            m_Moving             = true;
            const ImVec2 corner = ImGui::GetWindowPos();
            m_Grab              = {io.MousePos.x - corner.x, io.MousePos.y - corner.y};
        }
        if (!io.MouseDown[ImGuiMouseButton_Left])
            m_Moving = false;
    }

    void AssetEditorWindow::DrawMenus()
    {
        AssetEditorDocument* document = Active();
        const bool           asking   = IsAsking();
        if (Widgets::BeginMenu("File"))
        {
            if (Widgets::IconMenuItem(ICON_FA_FLOPPY_DISK, "Save", "Ctrl+S", false, document && document->IsDirty()))
                Run(Action::Save);
            if (Widgets::IconMenuItem("", "Save All", nullptr, false, HasUnsavedChanges()))
                SaveAll();
            ImGui::Separator();
            if (Widgets::IconMenuItem(ICON_FA_XMARK, "Close Tab", nullptr, false, document && !asking))
                CloseDocument(m_Active);
            Widgets::EndMenu();
        }
        if (Widgets::BeginMenu("Edit"))
        {
            if (Widgets::IconMenuItem(ICON_FA_ROTATE_LEFT, "Undo", "Ctrl+Z", false, document && document->CanUndo()))
                Run(Action::Undo);
            if (Widgets::IconMenuItem(ICON_FA_ROTATE_RIGHT, "Redo", "Ctrl+Y", false, document && document->CanRedo()))
                Run(Action::Redo);
            Widgets::EndMenu();
        }
        if (Widgets::BeginMenu("Asset"))
        {
            if (Widgets::IconMenuItem(ICON_FA_FOLDER_OPEN, "Find in Content Browser", nullptr, false, document && m_Find))
                Run(Action::FindInContentBrowser);
            Widgets::EndMenu();
        }
        if (Widgets::BeginMenu("Window"))
        {
            // The window's own panels, and its layout as it first opened.
            for (const auto& inner : m_Config.Panels)
            {
                const bool open = m_Panels.IsOpen(inner.ID);
                if (!Widgets::IconMenuItem(inner.Icon, inner.Title.c_str(), nullptr, open, inner.Closable))
                    continue;
                if (open && !m_Panels.IsHidden(inner.ID)) // Hidden beside another panel: shown, not closed.
                    m_Panels.Close(inner.ID);
                else
                    m_Panels.Open(inner.ID);
            }
            ImGui::Separator();
            if (Widgets::IconMenuItem(ICON_FA_ROTATE_LEFT, "Reset Layout"))
                m_Panels.ResetLayout();
            Widgets::EndMenu();
        }
    }

    void AssetEditorWindow::DrawTabs(float left, float right)
    {
        // A tab per document: its asset icon, its name (a star while unsaved) and a close button.
        using EditorTheme::Px;
        const auto& theme = EditorTheme::Colors();
        ImDrawList* draw  = ImGui::GetWindowDrawList();
        const float top = m_Band.Min.y + Px(6.0f), bottom = m_Band.Max.y;
        const float pad = Px(10.0f), close = Px(18.0f), gap = Px(6.0f);
        float       x   = left;
        std::optional<size_t> closing;
        for (size_t i = 0; i < m_Documents.size(); ++i)
        {
            AssetEditorDocument& document = *m_Documents[i];
            const std::string    name     = document.GetName() + (document.IsDirty() ? " *" : "");
            const float          icon     = ImGui::CalcTextSize(m_Config.DocumentIcon).x;
            const float          width    = std::min(Px(240.0f), pad + icon + gap + ImGui::CalcTextSize(name.c_str()).x + gap + close + pad * 0.5f);
            if (x + width > right)
                break; // No room left in the band.
            const ImRect tab {x, top, x + width, bottom};
            const ImRect cross {tab.Max.x - pad * 0.5f - close, IM_ROUND(tab.GetCenter().y - close * 0.5f), tab.Max.x - pad * 0.5f,
                                IM_ROUND(tab.GetCenter().y + close * 0.5f)};
            m_Tabs.push_back({tab, cross});
            ImGui::PushID(int(i));
            ImGui::SetCursorScreenPos(cross.Min);
            if (ImGui::InvisibleButton("##CloseTab", cross.GetSize()))
                closing = i;
            const bool overClose = ImGui::IsItemHovered();
            ImGui::SetCursorScreenPos(tab.Min);
            ImGui::InvisibleButton("##Tab", {cross.Min.x - tab.Min.x, tab.GetHeight()});
            if (ImGui::IsItemActivated() && m_Active != i)
                m_Active = i;
            const bool hovered = ImGui::IsItemHovered() || overClose;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", document.GetFile().u8string().c_str());
            const bool active = m_Active == i;
            draw->AddRectFilled(tab.Min, tab.Max,
                                ImGui::GetColorU32(active ? ImGuiCol_TabSelected : hovered ? ImGuiCol_TabHovered : ImGuiCol_Tab),
                                ImGui::GetStyle().TabRounding, ImDrawFlags_RoundCornersTop);
            if (active)
                draw->AddLine({tab.Min.x, tab.Min.y + 1.0f}, {tab.Max.x, tab.Min.y + 1.0f}, ImGui::GetColorU32(ImGuiCol_TabSelectedOverline),
                              Px(2.0f));
            const float textY = IM_ROUND(tab.GetCenter().y - ImGui::GetFontSize() * 0.5f);
            draw->AddText({tab.Min.x + pad, textY}, ImGui::GetColorU32(theme.Accent), m_Config.DocumentIcon);
            draw->PushClipRect(tab.Min, {cross.Min.x - Px(2.0f), tab.Max.y}, true);
            draw->AddText({tab.Min.x + pad + icon + gap, textY}, ImGui::GetColorU32(active || hovered ? theme.Text : theme.TextDim),
                          name.c_str());
            draw->PopClipRect();
            if (overClose)
                draw->AddRectFilled(cross.Min, cross.Max, ImGui::GetColorU32(theme.Hover), Px(3.0f));
            Widgets::CenterGlyph(ICON_FA_XMARK, cross.Min, cross.Max, ImGui::GetColorU32(overClose ? theme.Text : theme.TextDim));
            m_Titlebar.Client(tab.Min, tab.Max);
            ImGui::PopID();
            x = tab.Max.x + Px(2.0f);
        }
        m_SelectTab = false;
        if (closing)
            CloseDocument(*closing);
    }

    void AssetEditorWindow::DrawToolbar()
    {
        // The active document's actions, on a row under the title row.
        using EditorTheme::Px;
        AssetEditorDocument* document = Active();
        ImGuiWindow*         window   = ImGui::GetCurrentWindow();
        const float          height   = Px(36.0f);
        const ImVec2         at       = ImGui::GetCursorScreenPos();
        window->DrawList->AddRectFilled(at, {at.x + window->Size.x, at.y + height}, ImGui::GetColorU32(EditorTheme::Colors().Panel));
        ImGui::SetCursorScreenPos({at.x + Px(EditorTheme::Space3), at.y + (height - Px(26.0f)) * 0.5f});
        const Action actions[] = {Action::Save, Action::Revert, Action::Undo, Action::Redo, Action::FindInContentBrowser};
        const char*  tips[]    = {"Save the asset (Ctrl+S)", "Discard the unsaved changes", "Undo (Ctrl+Z)", "Redo (Ctrl+Y)",
                                  "Show the asset in the Content Browser"};
        std::optional<Action> run;
        for (size_t i = 0; i < std::size(actions); ++i)
        {
            const Action action  = actions[i];
            const bool   enabled = document && !IsAsking() &&
                                 (action == Action::Save                 ? document->IsDirty() :
                                  action == Action::Undo                 ? document->CanUndo() :
                                  action == Action::Redo                 ? document->CanRedo() :
                                  action == Action::FindInContentBrowser ? bool(m_Find) :
                                                                           true);
            if (i > 0)
                ImGui::SameLine(0.0f, Px(action == Action::FindInContentBrowser ? 12.0f : 2.0f));
            ImGui::BeginDisabled(!enabled);
            if (Widgets::TextButton(ActionIcon(action), ActionName(action), tips[i]))
                run = action;
            ImGui::EndDisabled();
            m_Buttons.push_back({action, {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()}, enabled});
        }
        ImGui::SetCursorScreenPos({at.x, at.y + height});
        if (run)
            Run(*run);
    }

    void AssetEditorWindow::DrawPrompt()
    {
        // The editor's unsaved-changes prompt, over this window.
        if (m_PromptRequested)
        {
            ImGui::OpenPopup("Unsaved Changes###AssetEditorUnsaved");
            m_PromptRequested = false;
        }
        const ImGuiWindow* host = ImGui::GetCurrentWindow();
        ImGui::SetNextWindowPos(host->Rect().GetCenter(), ImGuiCond_Appearing, {0.5f, 0.5f});
        if (m_Viewport)
            ImGui::SetNextWindowViewport(m_Viewport->ID);
        m_PromptOpen = false;
        for (ImRect& rect : m_PromptButtons)
            rect = {};
        if (!ImGui::BeginPopupModal("Unsaved Changes###AssetEditorUnsaved", nullptr,
                                    ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
            return;
        m_PromptOpen = true;
        const auto keep = [this](UnsavedChanges::Choice choice) {
            m_PromptButtons[int(choice)] = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
        };
        ImGui::Text("Save changes to %s before %s?", m_PromptFile.c_str(), m_Unsaved.What().c_str());
        ImGui::TextDisabled("Your changes will be lost if you don't save them.");
        ImGui::Dummy({0, EditorTheme::Px(8.0f)});
        std::optional<UnsavedChanges::Choice> choice;
        const ImVec2                          button {EditorTheme::Px(110.0f), 0.0f};
        ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::Colors().Accent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::Colors().AccentHover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorTheme::Colors().AccentPressed);
        if (ImGui::Button("Save", button) || ImGui::IsKeyPressed(ImGuiKey_Enter, false))
            choice = UnsavedChanges::Choice::Save;
        keep(UnsavedChanges::Choice::Save);
        ImGui::PopStyleColor(3);
        ImGui::SameLine();
        if (ImGui::Button("Don't Save", button))
            choice = UnsavedChanges::Choice::Discard;
        keep(UnsavedChanges::Choice::Discard);
        ImGui::SameLine();
        if (ImGui::Button("Cancel", button) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            choice = UnsavedChanges::Choice::Cancel;
        keep(UnsavedChanges::Choice::Cancel);
        if (choice)
        {
            ImGui::CloseCurrentPopup();
            const size_t before = m_Documents.size();
            m_Unsaved.Resolve(*choice, [this] {
                AssetEditorDocument* document = Active();
                return document && document->Save() ? UnsavedChanges::SaveResult::Saved : UnsavedChanges::SaveResult::Failed;
            });
            // Cancelled (or a failed save): the document stays, and so does every other one.
            if (m_Documents.size() == before && !m_Unsaved.Asking())
            {
                m_ClosingAll = false;
                m_AfterClosingAll = {};
            }
        }
        ImGui::EndPopup();
    }

    void AssetEditorWindow::PlaceOnMonitor()
    {
        // A window restored from imgui.ini onto a monitor that is gone comes back.
        const auto& monitors = ImGui::GetPlatformIO().Monitors;
        if (!(ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) || monitors.empty())
            return;
        std::vector<MonitorWorkArea> areas;
        for (const ImGuiPlatformMonitor& monitor : monitors)
            areas.push_back({int(monitor.WorkPos.x), int(monitor.WorkPos.y), int(monitor.WorkSize.x), int(monitor.WorkSize.y)});
        const ImVec2    pos  = ImGui::GetWindowPos();
        const ImVec2    size = ImGui::GetWindowSize();
        WindowPlacement placement;
        placement.X                  = int(pos.x);
        placement.Y                  = int(pos.y);
        placement.Width              = int(size.x);
        placement.Height             = int(size.y);
        const WindowPlacement placed = ClampWindowPlacement(placement, areas);
        if (placed.X != placement.X || placed.Y != placement.Y)
            ImGui::SetWindowPos({float(placed.X), float(placed.Y)});
        if (placed.Width != placement.Width || placed.Height != placement.Height)
            ImGui::SetWindowSize({float(placed.Width), float(placed.Height)});
    }
} // namespace Kans
