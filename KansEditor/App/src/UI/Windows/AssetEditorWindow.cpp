#include "AssetEditorWindow.h"
#include <algorithm>
#include <cfloat>
#include <cstring>
#include <optional>
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Core/WindowGeometry.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/ImGui/OffscreenSession.h"
#include "Kans3D/ImGui/PlatformWindowFrames.h"
#include "UI/Docking/DockDropOverlay.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Widgets/FileCard.h"
#include "UI/Docking/MajorTabs.h"
#include "UI/Widgets/Widgets.h"

namespace Kans
{
    namespace
    {
        class StartPage final : public AssetEditorDocument
        {
        public:
            explicit StartPage(std::string title) : m_Title(std::move(title)) {}
            bool IsStartPage() const override { return true; }
            AutosaveSource CaptureAutosave() override { return {}; }
            const std::filesystem::path& GetFile() const override { return m_Empty; }
            void SetFile(const std::filesystem::path&) override {}
            std::string GetName() const override { return m_Title; }
            bool IsDirty() const override { return false; }
            bool Save() override { return false; }
            void Revert() override {}
            bool CanRevert() const override { return false; }
            bool CanUndo() const override { return false; }
            bool CanRedo() const override { return false; }
            void Undo() override {}
            void Redo() override {}
            void DrawPanel(const std::string&) override {}

        private:
            std::string m_Title;
            std::filesystem::path m_Empty;
        };

        constexpr const char* WindowTag = "###KansAssetEditor.";

        // Frame padding that makes the menu bar the titlebar's band, with centred labels (as the main window's).
        ImVec2 BandPadding() { return {EditorTheme::Px(10.0f), (Titlebar::BandHeight() - ImGui::GetFontSize()) * 0.5f}; }

        ImVec2 FirstSize(ImVec2 workSize) { return {std::min(1280.0f, workSize.x - 80.0f), std::min(800.0f, workSize.y - 80.0f)}; }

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

    namespace
    {
        constexpr float TabPad = 10.0f, TabClose = 18.0f, TabGap = 6.0f;

        // A tab's look: its background in the theme's tab colours (the selected one with its overline), its icon, its
        // name and its close button.
        void DrawBandTabLook(ImDrawList* draw, const ImRect& tab, const ImRect& cross, const BandTab& entry, bool selected,
                             bool hovered, bool overClose, bool compact = false)
        {
            using EditorTheme::Px;
            const auto& theme = EditorTheme::Colors();
            const float pad = Px(compact ? 4.f : TabPad), gap = Px(compact ? 3.f : TabGap);
            draw->AddRectFilled(tab.Min, tab.Max,
                                ImGui::GetColorU32(selected ? ImGuiCol_TabSelected : hovered ? ImGuiCol_TabHovered : ImGuiCol_Tab),
                                ImGui::GetStyle().TabRounding, ImDrawFlags_RoundCornersTop);
            if (selected)
                draw->AddLine({tab.Min.x, tab.Min.y + 1.0f}, {tab.Max.x, tab.Min.y + 1.0f}, ImGui::GetColorU32(ImGuiCol_TabSelectedOverline),
                              Px(2.0f));
            const float icon  = ImGui::CalcTextSize(entry.Icon).x;
            const float textY = IM_ROUND(tab.GetCenter().y - ImGui::GetFontSize() * 0.5f);
            draw->AddText({tab.Min.x + pad, textY}, ImGui::GetColorU32(theme.Accent), entry.Icon);
            float end = entry.Closable ? cross.Min.x - Px(2.0f) : tab.Max.x - pad * 0.5f;
            if (entry.Dirty)
            {
                end -= ImGui::CalcTextSize("*").x;
                draw->AddText({end, textY}, ImGui::GetColorU32(theme.Text), "*");
                end -= gap;
            }
            draw->PushClipRect(tab.Min, {end, tab.Max.y}, true);
            draw->AddText({tab.Min.x + pad + icon + gap, textY},
                          ImGui::GetColorU32(selected || hovered ? theme.Text : theme.TextDim),
                          entry.Name.c_str());
            draw->PopClipRect();
            if (entry.Closable)
            {
                if (overClose)
                    draw->AddRectFilled(cross.Min, cross.Max, ImGui::GetColorU32(theme.Hover), Px(3.0f));
                Widgets::CenterGlyph(ICON_FA_XMARK, cross.Min, cross.Max, ImGui::GetColorU32(overClose ? theme.Text : theme.TextDim), draw);
            }
        }

        ImRect CloseRect(const ImRect& tab, bool closable, bool compact = false)
        {
            using EditorTheme::Px;
            const float pad = Px(compact ? 4.f : TabPad), close = Px(TabClose);
            return closable ? ImRect {tab.Max.x - pad * 0.5f - close, IM_ROUND(tab.GetCenter().y - close * 0.5f), tab.Max.x - pad * 0.5f,
                                      IM_ROUND(tab.GetCenter().y + close * 0.5f)} :
                              ImRect {tab.Max.x, tab.Min.y, tab.Max.x, tab.Min.y};
        }

        // The dragged tab off its row: a translucent copy following the mouse, as a dragged panel (DockDropOverlay), in a
        // window of its own above every other that takes no input.
        void DrawBandTabGhost(const BandTab& entry, ImVec2 at, ImVec2 size)
        {
            ImGuiWindowClass ghostClass;
            ghostClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoInputs | ImGuiViewportFlags_NoDecoration |
                                                  ImGuiViewportFlags_NoTaskBarIcon | ImGuiViewportFlags_NoFocusOnAppearing |
                                                  ImGuiViewportFlags_TopMost;
            ImGui::SetNextWindowClass(&ghostClass);
            ImGui::SetNextWindowPos(at);
            ImGui::SetNextWindowSize(size);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.0f, 0.0f});
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, {1.0f, 1.0f});
            ImGui::Begin("##BandTabGhost", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                             ImGuiWindowFlags_NoBackground);
            ImGui::PopStyleVar(3);
            ImGuiWindow* window = ImGui::GetCurrentWindow();
            // An OS window of its own is made translucent whole; inside another window the tab is drawn translucent.
            const bool owned = window->ViewportOwned && window->Viewport;
            if (owned)
                window->Viewport->Alpha = std::min(window->Viewport->Alpha, DockDropGhostAlpha);
            else
                ImGui::PushStyleVar(ImGuiStyleVar_Alpha, DockDropGhostAlpha);
            const ImRect tab {window->Pos, {window->Pos.x + size.x, window->Pos.y + size.y}};
            ImDrawList*  draw = window->DrawList;
            draw->PushClipRectFullScreen();
            DrawBandTabLook(draw, tab, CloseRect(tab, entry.Closable), entry, true, false, false);
            draw->PopClipRect();
            if (!owned)
                ImGui::PopStyleVar();
            ImGui::BringWindowToDisplayFront(window);
            ImGui::End();
        }
    } // namespace

    size_t BandTabsInsertIndex(const BandTabsState& state, std::optional<size_t> held, float x, size_t first)
    {
        // Before every other tab whose middle is right of `x`. Tabs scrolled out of view count by their side.
        size_t index   = 0;
        bool   visible = false;
        for (size_t i = 0; i < state.Rects.size(); ++i)
        {
            const ImRect& rect = state.Rects[i].first;
            const bool    shown = rect.GetWidth() > 0.0f;
            visible = visible || shown;
            if (held && i == *held)
                continue;
            if (shown ? rect.GetCenter().x < x : !visible)
                ++index;
        }
        const size_t count = state.Rects.size() - (held && *held < state.Rects.size() ? 1 : 0);
        return std::max(first, std::min(index, count));
    }

    ImGuiWindow* BandTabsHoveredWindow()
    {
        const ImGuiWindow* hovered = GImGui ? GImGui->HoveredWindow : nullptr;
        return hovered ? hovered->RootWindowDockTree : nullptr;
    }

    void DrawBandTabsDropTarget(const BandTabsState& state, size_t index)
    {
        // Over the whole row, in front of its tabs; the line in the frame's colour and weight.
        using EditorTheme::Px;
        ImDrawList* draw = ImGui::GetForegroundDrawList(ImGui::GetWindowViewport());
        DrawDockDropTabBarTarget(draw, state.Area);
        float x = state.Area.Min.x + Px(2.0f);
        for (size_t i = 0; i < state.Rects.size(); ++i)
        {
            const ImRect& rect = state.Rects[i].first;
            if (rect.GetWidth() <= 0.0f)
                continue;
            if (i < index)
                x = rect.Max.x + Px(1.0f);
            else
            {
                x = std::max(x, rect.Min.x - Px(1.0f));
                break;
            }
        }
        draw->AddLine({x, state.Area.Min.y + Px(3.0f)}, {x, state.Area.Max.y - Px(3.0f)},
                      ImGui::ColorConvertFloat4ToU32(EditorTheme::Colors().Accent), Px(2.0f));
    }

    BandTabCommand DrawBandTabMenu(const BandTabMenu& menu, BandTabMenuItems& items)
    {
        items.clear();
        BandTabCommand chosen = BandTabCommand::None;
        const auto     item   = [&](const char* icon, const char* label, BandTabCommand command) {
            if (Widgets::IconMenuItem(icon, label, nullptr, false, menu.Enabled))
                chosen = command;
            items.push_back({label, {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()}});
        };
        if (menu.MoveLabel)
        {
            item(menu.MoveIcon, menu.MoveLabel, BandTabCommand::Move);
            ImGui::Separator();
        }
        if (menu.Closable)
            item(ICON_FA_XMARK, "Close", BandTabCommand::Close);
        item("", "Close Others", BandTabCommand::CloseOthers);
        if (menu.Closable)
            item("", "Close All", BandTabCommand::CloseAll);
        return chosen;
    }

    ImRect BandTabMenuItem(const BandTabMenuItems& items, const std::string& label)
    {
        for (const auto& [name, rect] : items)
            if (name == label)
                return rect;
        return {};
    }

    BandTabsResult DrawBandTabs(const std::vector<BandTab>& tabs,
                                size_t                      active,
                                float                       top,
                                float                       bottom,
                                float                       left,
                                float                       right,
                                Titlebar&                   titlebar,
                                BandTabsState&              state,
                                bool                        canDrag)
    {
        // A tab per entry: its icon, its name and a close button.
        using EditorTheme::Px;
        ImDrawList* draw  = ImGui::GetWindowDrawList();
        const bool compact = ImGui::GetWindowWidth() < Px(550.f);
        const float pad = Px(compact ? 4.f : TabPad), close = Px(TabClose), gap = Px(compact ? 3.f : TabGap), spacing = Px(2.0f);
        BandTabsResult result;
        result.Right = left;
        state.Rects.clear();
        const bool resized = state.Area.GetWidth() != right - left;
        state.Area = {left, top, std::max(left, right), bottom};
        // The held tab, while it is still there and dragging is allowed (an unsaved prompt ends the drag).
        std::optional<size_t> held;
        for (size_t i = 0; i < tabs.size() && state.Held; ++i)
            if (tabs[i].Key == state.Held)
                held = i;
        if (state.Held && (!held || !canDrag))
        {
            state.Held     = nullptr;
            state.Detached = false;
            held.reset();
        }
        std::vector<float> widths;
        for (const BandTab& tab : tabs)
        {
            const float icon = ImGui::CalcTextSize(tab.Icon).x;
            const float text =
                ImGui::CalcTextSize(tab.Name.c_str()).x + (tab.Dirty ? gap + ImGui::CalcTextSize("*").x : 0.f);
            widths.push_back(
                std::min(Px(240.0f), pad + icon + gap + text + (tab.Closable ? gap + close + pad * 0.5f : pad)));
        }
        float      x       = left;
        {
            const float room  = std::max(0.0f, right - left);
            const auto  total = [&] {
                float sum = 0.0f;
                for (const float width : widths)
                    sum += width;
                return sum + spacing * float(widths.empty() ? 0 : widths.size() - 1);
            };
            if (total() > room)
            {
                // Shrink the widest tabs first, to a common width no narrower than the narrowest tab allowed.
                const auto capped = [&](float limit) {
                    float sum = 0.0f;
                    for (const float width : widths)
                        sum += std::min(width, limit);
                    return sum + spacing * float(widths.size() - 1);
                };
                float lowest = Px(96.0f), highest = Px(240.0f);
                if (capped(lowest) < room)
                    for (int step = 0; step < 24; ++step)
                    {
                        const float middle = (lowest + highest) * 0.5f;
                        (capped(middle) <= room ? lowest : highest) = middle;
                    }
                for (float& width : widths)
                    width = std::min(width, lowest);
            }
            // Reveal a newly selected tab, but allow scrolling away to reach another tab.
            const float overflow = std::max(0.0f, total() - room);
            const ImGuiIO& io    = ImGui::GetIO();
            if (overflow > 0.0f && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect({left, top}, {right, bottom}))
                state.Scroll -= (io.MouseWheel + io.MouseWheelH) * Px(40.0f);
            float start = 0.0f;
            for (size_t i = 0; i < active && i < widths.size(); ++i)
                start += widths[i] + spacing;
            if (active < widths.size() && (resized || state.Selected != tabs[active].Key))
            {
                state.Selected = tabs[active].Key;
                state.Scroll = std::max(state.Scroll, start + widths[active] - room);
                state.Scroll = std::min(state.Scroll, start);
            }
            state.Scroll = std::clamp(state.Scroll, 0.0f, overflow);
            x            = left - state.Scroll;
            ImGui::PushClipRect({left, top}, {right, bottom}, true);
        }
        size_t current = active;
        for (size_t i = 0; i < tabs.size(); ++i)
        {
            const BandTab& entry = tabs[i];
            const float    width = widths[i];
            const ImRect tab {x, top, x + width, bottom};
            const ImRect cross = CloseRect(tab, entry.Closable, compact);
            x = tab.Max.x + spacing;
            ImRect shown = tab, shownCross = cross;
            {
                shown.ClipWith({left, top, right, bottom});
                shownCross.ClipWith({left, top, right, bottom});
                if (shown.GetWidth() <= 0.0f)
                {
                    state.Rects.push_back({{}, {}});
                    continue;
                }
            }
            state.Rects.push_back({shown, entry.Closable ? shownCross : ImRect {}});
            if (entry.Key)
                ImGui::PushID(entry.Key);
            else
                ImGui::PushID(int(i));
            bool overClose = false;
            if (entry.Closable)
            {
                ImGui::SetCursorScreenPos(cross.Min);
                if (ImGui::InvisibleButton("##CloseTab", cross.GetSize()))
                    result.Closed = i;
                overClose = ImGui::IsItemHovered();
            }
            ImGui::SetCursorScreenPos(tab.Min);
            ImGui::InvisibleButton("##Tab", {std::max(1.0f, cross.Min.x - tab.Min.x), tab.GetHeight()},
                                   ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
            const bool pressed = ImGui::IsItemActivated() && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
            if (pressed)
            {
                current          = i;
                result.Activated = i;
            }
            // Held from the press until the release: along the row it reorders, off the row it leaves it.
            if (pressed && canDrag && entry.Movable && entry.Key)
            {
                state.Held     = entry.Key;
                state.Detached = false;
                state.Grab     = {ImGui::GetIO().MousePos.x - tab.Min.x, ImGui::GetIO().MousePos.y - tab.Min.y};
                held           = i;
            }
            if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right))
                result.ContextMenu = i;
            if (entry.Closable && ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Middle))
                result.Closed = i;
            const bool hovered = ImGui::IsItemHovered() || overClose;
            if (ImGui::IsItemHovered() && !entry.Tooltip.empty())
                ImGui::SetTooltip("%s", entry.Tooltip.c_str());
            DrawBandTabLook(draw, tab, cross, entry, current == i, hovered, overClose, compact);
            titlebar.Client(shown.Min, shown.Max);
            ImGui::PopID();
            result.Right = shown.Max.x;
        }
        ImGui::PopClipRect();
        if (!held)
            return result;
        // The held tab: dropped where the mouse is released; along the row it takes the place under the mouse, off
        // the row by more than the undocking threshold it leaves it (back on the row, it is in the row again). The
        // release counts from where it happens. Losing the focus (Alt-Tab) clears the mouse without a release: the drag
        // ends without effect.
        const ImGuiIO& io       = ImGui::GetIO();
        const ImVec2   mouse    = io.MousePos;
        const bool     released = !io.MouseDown[ImGuiMouseButton_Left];
        if (io.AppFocusLost || (released && (!io.MouseReleased[ImGuiMouseButton_Left] || !ImGui::IsMousePosValid(&mouse))))
        {
            state.Held     = nullptr;
            state.Detached = false;
            return result;
        }
        const ImVec2 limit = DockTabDetachThreshold();
        const float  dx    = std::max({state.Area.Min.x - mouse.x, 0.0f, mouse.x - state.Area.Max.x});
        const float  dy    = std::max({state.Area.Min.y - mouse.y, 0.0f, mouse.y - state.Area.Max.y});
        if (!state.Detached && (dx >= limit.x || dy >= limit.y))
            state.Detached = true;
        else if (state.Detached && state.Area.Contains(mouse))
            state.Detached = false;
        size_t first = 0;
        while (first < tabs.size() && !tabs[first].Movable)
            ++first;
        if (released)
        {
            if (state.Detached)
            {
                result.Dropped = *held;
                result.DropAt  = mouse;
            }
            else if (const size_t to = BandTabsInsertIndex(state, held, mouse.x, first); to != *held)
                result.Reordered = std::pair {*held, to};
            state.Held     = nullptr;
            state.Detached = false;
            return result;
        }
        if (state.Detached)
        {
            DrawBandTabGhost(tabs[*held], {mouse.x - state.Grab.x, mouse.y - state.Grab.y}, {widths[*held], bottom - top});
            return result;
        }
        const size_t to = BandTabsInsertIndex(state, held, mouse.x, first);
        if (to != *held)
            result.Reordered = std::pair {*held, to};
        return result;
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
            spec.Under      = inner.Under;
            spec.UnderShare = inner.UnderShare;
            // The panels show the active document of the host the layout is in.
            m_Panels.Register(spec, [this, id = inner.ID] {
                if (AssetEditorDocument* document = ActiveIn(LayoutHost()))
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

    void AssetEditorWindow::InstallSettingsHandler()
    {
        m_Panels.InstallSettingsHandler();
        m_RecentSettings.Install((m_Config.Kind + "RecentFiles").c_str(),
            [this](const char* key, const char* value) {
                if (std::strcmp(key, "File") == 0 && *value && m_Recent.size() < 10)
                {
                    m_Recent.push_back(std::filesystem::u8path(value));
                    m_StartFilesDirty = true;
                }
            },
            [this](ImGuiTextBuffer& buffer) {
                for (const auto& file : m_Recent)
                    buffer.appendf("File=%s\n", file.u8string().c_str());
            });
    }

    void AssetEditorWindow::Touch(AssetEditorDocument* document)
    {
        if (!document)
            return;
        if (document->IsStartPage())
        {
            m_StartFilesDirty = true;
            return;
        }
        document->m_LastUse = ++m_UseCounter;
        const auto& file = document->GetFile();
        std::error_code ec;
        if (file.empty() || (!m_Recent.empty() && m_Recent.front() == file) || !std::filesystem::is_regular_file(file, ec))
            return;
        m_Recent.erase(std::remove(m_Recent.begin(), m_Recent.end(), file), m_Recent.end());
        m_Recent.insert(m_Recent.begin(), file);
        m_StartFilesDirty = true;
        if (m_Recent.size() > 10)
            m_Recent.pop_back();
        if (ImGui::GetCurrentContext())
            ImGui::MarkIniSettingsDirty();
    }

    void AssetEditorWindow::ActivateDocument(AssetEditorHost host, size_t index)
    {
        ActiveSlot(host) = index;
        auto* document   = Documents(host)[index].get();
        Touch(document);
        RememberHost(host);
        m_PreferredLayout = host;
        if (host == AssetEditorHost::MainWindow)
            m_MainActivation = true;
        else
        {
            document->m_Window->m_Request = document;
            document->m_Window->m_Focus   = true;
        }
    }

    void AssetEditorWindow::ShowEditor()
    {
        AssetEditorDocument* latest = nullptr;
        AssetEditorHost target = ChooseHost();
        size_t index = 0;
        for (auto host : {AssetEditorHost::MainWindow, AssetEditorHost::NewWindow})
            for (size_t i = 0; i < Documents(host).size(); ++i)
            {
                auto* doc = Documents(host)[i].get();
                if (!latest || latest->IsStartPage() || doc->m_LastUse > latest->m_LastUse)
                {
                    latest = doc;
                    target = host;
                    index = i;
                }
            }
        if (latest)
            ActivateDocument(target, index);
        else
        {
            m_Browsing = false;
            Open(std::make_unique<StartPage>(m_Config.Title), target);
        }
    }

    void AssetEditorWindow::RefreshStartFiles()
    {
        m_StartFilesDirty = false;
        m_Choices.clear();
        if (m_Browsing)
        {
            const auto& browse = m_PickingModel ? m_Start.Models : m_Start.Browse;
            if (browse)
                m_Choices = browse();
        }
        else
            for (const auto& file : m_Recent)
            {
                std::error_code ec;
                if (std::filesystem::is_regular_file(file, ec))
                    m_Choices.push_back(file);
            }
        // Previews are looked up by canonical path (the Content Browser's form); resolve it once per list, not per frame.
        // Models stay as given: they name the products a ragdoll is generated from.
        if (!m_PickingModel || !m_Browsing)
            for (auto& file : m_Choices)
            {
                std::error_code ec;
                if (auto canonical = std::filesystem::weakly_canonical(file, ec); !ec)
                    file = std::move(canonical);
            }
    }

    void AssetEditorWindow::FilterStartFiles()
    {
        ++m_StartFilterRuns;
        m_StartMatches.clear();
        const auto query = Browser::Lowercase(m_StartSearch.data());
        for (const auto& file : m_Choices)
        {
            auto name = file.filename().u8string();
            if (!query.empty() && Browser::Lowercase(name).find(query) == std::string::npos)
                continue;
            m_StartMatches.push_back({file, std::move(name), Browser::Lowercase(file.extension().u8string()),
                                      false, Browser::KindOf(file, false)});
        }
    }

    void AssetEditorWindow::DrawStartPage()
    {
        using EditorTheme::Px;
        m_StartItems.clear();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(32), Px(28)));
        ImGui::BeginChild("##Start", {}, ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        ImGui::Text("%s  %s", m_Config.DocumentIcon, m_Config.Title.c_str());
        ImGui::Dummy({0, Px(EditorTheme::Space2)});
        const auto remember = [&] { m_StartItems.emplace_back(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()); };
        const bool create = ImGui::Button(ICON_FA_PLUS u8"  New\u2026");
        remember();
        ImGui::SameLine();
        if (ImGui::Button(ICON_FA_FOLDER_OPEN u8"  Open\u2026") && m_Start.Browse)
        {
            m_PickingModel = false;
            m_StartFilesDirty = m_Browsing = true;
        }
        remember();
        ImGui::Dummy({0, Px(EditorTheme::Space2)});
        if (create && m_Start.Models)
        {
            m_PickingModel = m_Browsing = true;
            m_StartFilesDirty = true;
        }
        m_StartBack = {};
        if (m_Browsing)
        {
            if (ImGui::Button(ICON_FA_ARROW_LEFT "  Back"))
            {
                m_Browsing = false;
                m_StartFilesDirty = true;
            }
            m_StartBack = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
        }
        ImGui::SeparatorText(m_Browsing ? (m_PickingModel ? "Choose a model with a skeleton" : "Project Files") : "Recent Files");
        ImGui::SetNextItemWidth(-FLT_MIN);
        const bool edited = ImGui::InputTextWithHint("##search", ICON_FA_MAGNIFYING_GLASS "  Search",
                                                      m_StartSearch.data(), m_StartSearch.size());
        m_StartSearchRect = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
        const bool changed = edited || m_StartFilesDirty;
        if (m_StartFilesDirty)
            RefreshStartFiles();
        if (changed)
        {
            FilterStartFiles();
            ImGui::SetNextWindowScroll({0, 0});
        }

        Path selected;
        if (ImGui::BeginChild("##StartCards"))
        {
            if (m_StartMatches.empty())
            {
                if (m_StartSearch[0])
                    ImGui::TextDisabled("No files match \"%s\".", m_StartSearch.data());
                else
                    ImGui::TextDisabled("%s", m_Browsing ? "No matching files in this project." : "No recent files.");
            }
            const FileCard::Layout layout;
            const int columns = layout.Columns;
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(FileCard::Gap, FileCard::Gap));
            ImGuiListClipper clipper;
            clipper.Begin(int((m_StartMatches.size() + columns - 1) / columns), layout.Height + FileCard::Gap);
            while (clipper.Step())
                for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
                    for (int column = 0; column < columns; ++column)
                    {
                        const size_t index = size_t(row) * columns + column;
                        if (index >= m_StartMatches.size())
                            break;
                        const auto& entry = m_StartMatches[index];
                        if (column)
                            ImGui::SameLine();
                        ImGui::PushID(entry.Path.u8string().c_str());
                        if (ImGui::InvisibleButton("##card", {layout.Width, layout.Height}))
                            selected = entry.Path;
                        ImGui::PopID();
                        if (!ImGui::IsItemVisible())
                            continue;
                        remember();
                        const auto at = ImGui::GetItemRectMin(), end = ImGui::GetItemRectMax();
                        const bool hovered = ImGui::IsItemHovered();
                        FileCard::Background(at, end, hovered);
                        if (m_Start.DrawPreview)
                        {
                            const auto color = m_Start.DrawPreview(entry, layout.IconStart(at), layout.IconEnd(at));
                            FileCard::Edge(at, end, color);
                        }
                        FileCard::Label(layout, at, entry.Name, ImGui::GetColorU32(EditorTheme::Colors().Text));
                        FileCard::Label(layout, at, entry.Path.parent_path().filename().u8string(),
                                        ImGui::GetColorU32(ImGuiCol_TextDisabled), true);
                        if (hovered)
                            ImGui::SetTooltip("%s", entry.Path.u8string().c_str());
                    }
            ImGui::PopStyleVar();
        }
        ImGui::EndChild();
        ImGui::EndChild();
        if (create && m_Start.Create)
            m_Start.Create();
        if (!selected.empty() && m_Browsing && m_PickingModel)
            m_Start.CreateFromModel(selected);
        else if (!selected.empty() && m_Start.Open)
            m_Start.Open(selected);
    }

    bool AssetEditorWindow::OwnsViewport(const ImGuiViewport* viewport)
    {
        const auto*        owner  = viewport ? static_cast<const ImGuiViewportP*>(viewport) : nullptr;
        const ImGuiWindow* window = owner ? owner->Window : nullptr;
        return window && std::strstr(window->Name, WindowTag) != nullptr;
    }

    ImGuiWindow* AssetEditorWindow::HostWindow() const
    {
        if (!IsOpen() || Window().ActiveEditor() != this)
            return nullptr;
        ImGuiWindow* window = ImGui::FindWindowByName(WindowName().c_str());
        return window && window->Active ? window : nullptr;
    }

    MajorTabs* AssetEditorWindow::WindowOf(const AssetEditorDocument* document) const
    {
        return document && Holds(document) ? document->m_Window : nullptr;
    }

    MajorTabs& AssetEditorWindow::Window() const
    {
        if (m_Drawing)
            return *m_Drawing;
        return *m_Documents[m_Active]->m_Window;
    }

    const std::string& AssetEditorWindow::WindowName() const { return IsOpen() ? Window().m_WindowName : m_WindowName; }
    ImGuiViewport*     AssetEditorWindow::GetViewport() const { return IsOpen() ? Window().m_Viewport : nullptr; }
    ImRect             AssetEditorWindow::MenuBarRect() const { return IsOpen() ? Window().m_Band : ImRect {}; }
    ImRect             AssetEditorWindow::TabMenuItem(const std::string& label) const
    {
        return IsOpen() ? Window().TabMenuItem(label) : ImRect {};
    }
    bool AssetEditorWindow::HoldsTab() const { return IsOpen() && Window().m_Tabs.Held; }

    MajorTabs& AssetEditorWindow::NewHost()
    {
        if (!m_Root)
        {
            if (!m_Standalone)
            {
                m_Standalone               = std::make_unique<MajorTabs>();
                m_Standalone->m_WindowName = m_WindowName;
                m_Standalone->m_Editors.push_back(this);
            }
            return *m_Standalone;
        }
        return m_Root->Host(0);
    }

    MajorTabs& AssetEditorWindow::OpenHost()
    {
        if (!m_Root)
            return NewHost();
        if (m_Root->m_Restoring)
            return m_Root->Host(*m_Root->m_Restoring);
        const auto last = m_Root->m_Last.find(m_Config.Kind);
        if (last != m_Root->m_Last.end() && last->second)
            return m_Root->Host(last->second);
        return IsOpen() ? *m_Documents[m_Active]->m_Window : NewHost();
    }

    void AssetEditorWindow::Join(AssetEditorDocument& document, MajorTabs& window, std::optional<size_t> index)
    {
        document.m_Window = &window;
        const size_t at   = std::min(index.value_or(window.m_Entries.size()), window.m_Entries.size());
        if (window.m_Active && *window.m_Active >= at)
            ++*window.m_Active;
        window.m_Entries.insert(window.m_Entries.begin() + long(at), {this, &document});
    }

    void AssetEditorWindow::MoveTo(const AssetEditorDocument* document, MajorTabs& window, size_t index)
    {
        m_Moves.push_back({document, AssetEditorHost::NewWindow, index, {}, &window});
    }

    AssetEditorDocument* AssetEditorWindow::Active() const { return ActiveIn(AssetEditorHost::NewWindow); }
    AssetEditorDocument* AssetEditorWindow::MainActive() const { return ActiveIn(AssetEditorHost::MainWindow); }

    AssetEditorDocument* AssetEditorWindow::ActiveIn(AssetEditorHost host) const
    {
        if (host == AssetEditorHost::NewWindow && m_Drawing)
            return m_Drawing->ActiveDocument();
        const DocumentList& documents = host == AssetEditorHost::MainWindow ? m_MainDocuments : m_Documents;
        const size_t        active    = host == AssetEditorHost::MainWindow ? m_MainActive : m_Active;
        return active < documents.size() ? documents[active].get() : nullptr;
    }

    void AssetEditorWindow::SetMainActive(size_t index)
    {
        if (index < m_MainDocuments.size())
        {
            if (m_MainShown && index != m_MainActive)
                Touch(m_MainDocuments[index].get());
            m_MainActive = index;
        }
    }

    void AssetEditorWindow::ShowInMain(bool shown)
    {
        // The tab the user turns to takes the inner layout.
        if (shown && !m_MainShown)
        {
            Touch(MainActive());
            m_PreferredLayout = AssetEditorHost::MainWindow;
        }
        m_MainShown = shown;
        if (!shown)
        {
            m_MainMenus.clear();
            m_MainButtons.clear();
        }
    }

    AssetEditorHost AssetEditorWindow::LayoutHost() const { return m_FrameLayout ? *m_FrameLayout : ComputeLayoutHost(); }

    AssetEditorHost AssetEditorWindow::ComputeLayoutHost() const
    {
        const bool main   = m_MainShown && !m_MainDocuments.empty();
        const bool window = m_WindowShown && !m_Documents.empty();
        if (main != window)
            return main ? AssetEditorHost::MainWindow : AssetEditorHost::NewWindow;
        return m_PreferredLayout;
    }

    void AssetEditorWindow::BeginFrame()
    {
        // Nothing of last frame holds a closed document any more; the layout's host stays put for this frame (a change
        // during it, as Scene turning active from an inner panel, would submit the dock space in both hosts).
        ApplyMoves();
        if (m_Standalone)
        {
            m_WindowShown = false;
            m_Standalone->UpdateStrip();
            if (!IsOpen())
                m_Standalone.reset();
        }
        m_ReplacedPage = m_Replacement = nullptr;
        m_Closed.clear();
        m_LayoutWindow = nullptr;
        for (size_t i = 0; i < m_Documents.size(); ++i)
        {
            auto* window = m_Documents[i]->m_Window;
            if (window->ActiveDocument() != m_Documents[i].get())
                continue;
            if (!m_LayoutWindow || i == m_Active)
                m_LayoutWindow = window;
            const auto* nav = GImGui->NavWindow;
            if (nav && nav->RootWindowDockTree == window->m_StripWindow && !window->m_Focused && !Window().m_Focus &&
                ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            {
                m_Active          = i;
                m_LayoutWindow    = window;
                m_PreferredLayout = AssetEditorHost::NewWindow;
            }
        }
        if (m_LayoutWindow)
            m_Active = *m_LayoutWindow->IndexIn(*this, m_LayoutWindow->ActiveDocument());
        m_FrameLayout = ComputeLayoutHost();
    }

    void AssetEditorWindow::Move(const AssetEditorDocument* document, AssetEditorHost to, std::optional<size_t> index,
                                 std::optional<ImVec2> openAt)
    {
        if (document)
            m_Moves.push_back({document, to, index, openAt});
    }

    void AssetEditorWindow::ApplyMoves()
    {
        for (const PendingMove& move : std::exchange(m_Moves, {}))
        {
            std::optional<AssetEditorHost> from;
            size_t                         index = 0;
            for (const AssetEditorHost host : {AssetEditorHost::NewWindow, AssetEditorHost::MainWindow})
                for (size_t i = 0; i < Documents(host).size() && !from; ++i)
                    if (Documents(host)[i].get() == move.Document)
                    {
                        from  = host;
                        index = i;
                    }
            // Closed since, or asked about by the prompt, which shows over its host.
            if (!from || (IsAsking() && move.Document == m_PromptDocument))
                continue;
            DocumentList& source = Documents(*from);
            DocumentList& target = Documents(move.To);
            size_t&       active = ActiveSlot(*from);
            if (*from == move.To && !move.Target && (!move.OpenAt || !m_Root))
            {
                // Reordered within the host; its active tab stays the active one.
                if (!move.Index)
                    continue;
                const AssetEditorDocument* shown = ActiveIn(*from);
                auto                       held  = std::move(source[index]);
                source.erase(source.begin() + long(index));
                source.insert(source.begin() + long(std::min(*move.Index, source.size())), std::move(held));
                for (size_t i = 0; i < source.size(); ++i)
                    if (source[i].get() == shown)
                        active = i;
                continue;
            }

            const bool keysHere = KeyboardHere();
            if (*from == AssetEditorHost::NewWindow)
                ReleaseTab(move.Document); // A drag of its tab in this window ends with it.
            auto       held    = std::move(source[index]);
            source.erase(source.begin() + long(index));
            if (active > index || active >= source.size())
                active = active > 0 ? active - 1 : 0;
            if (move.To == AssetEditorHost::NewWindow)
            {
                auto& window = move.Target ? *move.Target : NewHost();
                Join(*held, window, move.Index);
                window.m_OpenAt  = move.OpenAt;
                window.m_Request = held.get();
            }
            else
                held->m_Window = nullptr;
            const size_t at = std::min(move.Index.value_or(target.size()), target.size());
            target.insert(target.begin() + long(at), std::move(held));
            ActiveSlot(move.To) = at;
            Touch(target[at].get());
            // The moved document is the one the user works on: its host shows it, with the inner layout.
            m_PreferredLayout = move.To;
            // The keyboard goes with the document now, before this frame's shortcuts: Ctrl+S right after the move
            // saves it, not what its old host shows.
            if (move.To == AssetEditorHost::MainWindow)
            {
                m_MainActivation = true;
                if (keysHere)
                    ImGui::FocusWindow(m_MainHost);
            }
            else
            {
                m_KeysFrame = ImGui::GetFrameCount();
                if (ImGui::FindWindowByName(WindowName().c_str()))
                    ImGui::FocusWindow(ImGui::FindWindowByName(WindowName().c_str()));
                Window().m_Focus = true;
            }
            RememberHost(move.To);
        }
    }

    void AssetEditorWindow::ReleaseTab(const AssetEditorDocument* document)
    {
        if (auto* window = document->m_Window; window && window->m_Tabs.Held == document)
        {
            window->m_Tabs.Held     = nullptr;
            window->m_Tabs.Detached = false;
        }
    }

    const AssetEditorDocument* AssetEditorWindow::DetachedTab() const
    {
        return IsOpen() ? Window().DetachedTab() : nullptr;
    }

    bool AssetEditorWindow::Holds(const AssetEditorDocument* document) const
    {
        for (const DocumentList* documents : {&m_Documents, &m_MainDocuments})
            for (const auto& held : *documents)
                if (held.get() == document)
                    return true;
        return false;
    }

    ImGuiWindow* AssetEditorWindow::HostWindowAnyFrame() const
    {
        ImGuiWindow* window = ImGui::FindWindowByName(WindowName().c_str());
        return window && (window->Active || window->WasActive) ? window : nullptr;
    }

    bool AssetEditorWindow::HasFocus() const
    {
        // The shared viewport uses the scene command router while editing a prefab.
        return !(m_Root && m_Root->m_SceneEditor == this && m_Root->SceneDetached()) && KeyboardHere();
    }

    bool AssetEditorWindow::KeyboardHere() const
    {
        // The window, or one of its panels (docked or floating) or its drawer while the layout is in this window.
        // A document that moved here this frame brings the keyboard, the window opening or not.
        if (!IsOpen() || Window().ActiveEditor() != this)
            return false;
        if (m_KeysFrame == ImGui::GetFrameCount() && &Window() == m_LayoutWindow)
            return true;
        const ImGuiWindow* nav  = GImGui ? GImGui->NavWindow : nullptr;
        const ImGuiWindow* host = HostWindowAnyFrame();
        if (!host || !nav)
            return false;
        const bool layoutHere = LayoutHost() == AssetEditorHost::NewWindow && &Window() == m_LayoutWindow;
        if (layoutHere && m_Root && m_Root->m_SceneEditor == this && m_Root->SceneDetached() && m_Root->m_ScenePanels &&
            m_Root->m_ScenePanels->OwnsPanel(nav->RootWindow))
            return true;
        return nav->RootWindowDockTree == host || nav->RootWindow == host ||
               (layoutHere &&
                (nav->RootWindow->WindowClass.ClassId == m_Class || nav->RootWindow == m_Panels.DrawerWindow() ||
                 nav->RootWindow == m_Panels.SidebarWindow()));
    }

    bool AssetEditorWindow::TakeShortcutFrame()
    {
        const int frame = ImGui::GetFrameCount();
        if (m_ShortcutFrame == frame)
            return false;
        m_ShortcutFrame = frame;
        return true;
    }

    AssetEditorHost AssetEditorWindow::ChooseHost() const
    {
        if (m_Root && m_Root->m_Restoring)
            return AssetEditorHost::NewWindow;
        if (m_Root && m_Preferences && m_Preferences->Get().AssetEditorOpen == AssetEditorOpenLocation::Default)
        {
            const auto last = m_Root->m_Last.find(m_Config.Kind);
            if (last != m_Root->m_Last.end())
                return last->second ? AssetEditorHost::NewWindow : AssetEditorHost::MainWindow;
        }
        return m_Preferences ? ChooseAssetEditorHost(m_Preferences->Get(), m_Config.Kind) : AssetEditorHost::NewWindow;
    }

    void AssetEditorWindow::RememberHost(AssetEditorHost host)
    {
        if (m_Root)
        {
            if (m_Root->m_Restoring)
                return;
            const unsigned id   = host == AssetEditorHost::MainWindow ? 0 : m_Documents[m_Active]->m_Window->m_ID;
            auto&          last = m_Root->m_Last;
            if (auto found = last.find(m_Config.Kind); found != last.end() && found->second == id)
                return;
            last[m_Config.Kind] = id;
            if (ImGui::GetCurrentContext())
                ImGui::MarkIniSettingsDirty();
        }
        if (!m_Preferences || OffscreenSession::Current)
            return;
        auto preferences                               = m_Preferences->Get();
        preferences.AssetEditorLastHosts[m_Config.Kind] = host;
        m_Preferences->Set(preferences);
        if (!m_Preferences->Flush() && Log::GetCoreLogger())
            CORE_ERROR("Cannot save editor preferences to {}", m_Preferences->File().u8string());
    }

    void AssetEditorWindow::FileMoved(const std::filesystem::path& from, const std::filesystem::path& to)
    {
        for (const auto* list : {&m_Documents, &m_MainDocuments})
            for (const auto& document : *list)
                if (const auto file = Browser::FollowMove(document->GetFile(), from, to))
                    document->SetFile(*file);
    }

    AssetEditorDocument* AssetEditorWindow::Find(const std::filesystem::path& file) const
    {
        for (const DocumentList* documents : {&m_Documents, &m_MainDocuments})
            for (const auto& document : *documents)
                if (!document->IsStartPage() && SameFile(document->GetFile(), file))
                    return document.get();
        return nullptr;
    }

    std::optional<AssetEditorHost> AssetEditorWindow::HostOf(const std::filesystem::path& file) const
    {
        for (const auto& document : m_Documents)
            if (!document->IsStartPage() && SameFile(document->GetFile(), file))
                return AssetEditorHost::NewWindow;
        for (const auto& document : m_MainDocuments)
            if (!document->IsStartPage() && SameFile(document->GetFile(), file))
                return AssetEditorHost::MainWindow;
        return std::nullopt;
    }

    bool AssetEditorWindow::Focus(const std::filesystem::path& file)
    {
        for (size_t i = 0; i < m_Documents.size(); ++i)
            if (!m_Documents[i]->IsStartPage() && SameFile(m_Documents[i]->GetFile(), file))
            {
                ActivateDocument(AssetEditorHost::NewWindow, i);
                return true;
            }
        for (size_t i = 0; i < m_MainDocuments.size(); ++i)
            if (!m_MainDocuments[i]->IsStartPage() && SameFile(m_MainDocuments[i]->GetFile(), file))
            {
                ActivateDocument(AssetEditorHost::MainWindow, i);
                return true;
            }
        return false;
    }

    AssetEditorDocument& AssetEditorWindow::Open(std::unique_ptr<AssetEditorDocument> document)
    {
        return Open(std::move(document), ChooseHost()); // An open file is only focused, where it is.
    }

    AssetEditorDocument& AssetEditorWindow::Open(std::unique_ptr<AssetEditorDocument> document, AssetEditorHost host)
    {
        if (Focus(document->GetFile()))
            return *Find(document->GetFile());
        // Replace in place, even if the user moved the start tab or changed the open preference.
        for (auto location : {AssetEditorHost::MainWindow, AssetEditorHost::NewWindow})
            for (size_t i = 0; i < Documents(location).size(); ++i)
                if (auto& slot = Documents(location)[i]; slot->IsStartPage())
                {
                    document->m_Window = slot->m_Window;
                    m_ReplacedPage     = slot.get();
                    m_Replacement      = document.get();
                    ReleaseTab(slot.get());
                    m_Closed.push_back(std::move(slot));
                    slot = std::move(document);
                    ActivateDocument(location, i);
                    return *slot;
                }
        if (host == AssetEditorHost::MainWindow)
        {
            m_MainDocuments.push_back(std::move(document));
            ActivateDocument(host, m_MainDocuments.size() - 1);
            return *m_MainDocuments.back();
        }
        Join(*document, OpenHost());
        m_Documents.push_back(std::move(document));
        ActivateDocument(host, m_Documents.size() - 1);
        return *m_Documents.back();
    }

    AssetEditorDocument& AssetEditorWindow::OpenInBackground(std::unique_ptr<AssetEditorDocument> document)
    {
        if (AssetEditorDocument* open = Find(document->GetFile()))
            return *open;
        const AssetEditorHost host = ChooseHost();
        DocumentList&         list = Documents(host);
        if (host == AssetEditorHost::NewWindow)
        {
            auto& window = OpenHost();
            if (window.m_Entries.empty())
                window.m_Background = true;
            Join(*document, window);
        }
        list.push_back(std::move(document));
        if (list.size() == 1)
            RememberHost(host);
        return *list.back();
    }

    void AssetEditorWindow::DiscardAll()
    {
        for (const DocumentList* list : {&m_Documents, &m_MainDocuments})
            for (const auto& document : *list)
                ReleaseTab(document.get());
        m_Documents.clear();
        m_MainDocuments.clear();
        m_ReplacedPage = m_Replacement = nullptr;
        m_Closed.clear();
        m_Moves.clear();
        m_Active = m_MainActive = 0;
        m_Unsaved               = {};
        m_PromptRequested = m_PromptOpen = m_ClosingAll = false;
        m_PromptDocument  = nullptr;
        m_ClosingKeep     = nullptr;

        m_AfterClosingAll = {};
        m_ClosingScope.reset();
        m_ClosingWindow = nullptr;
        m_Standalone.reset();
        m_Panels.CloseDrawer();
    }

    void AssetEditorWindow::RemoveDocument(AssetEditorHost host, size_t index)
    {
        DocumentList& documents = Documents(host);
        size_t&       active    = ActiveSlot(host);
        if (index >= documents.size())
            return;
        ReleaseTab(documents[index].get());
        documents[index]->Closed();
        // Kept alive until the next frame boundary: the major tabs and this frame's drawing may still hold it.
        m_Closed.push_back(std::move(documents[index]));
        documents.erase(documents.begin() + long(index));
        if (active > index || active >= documents.size())
            active = active > 0 ? active - 1 : 0;
        if (TotalDocuments() == 0)
            m_Panels.CloseDrawer();
    }

    void AssetEditorWindow::RemoveDocument(const AssetEditorDocument* document)
    {
        for (const AssetEditorHost host : {AssetEditorHost::NewWindow, AssetEditorHost::MainWindow})
        {
            const DocumentList& list = Documents(host);
            for (size_t i = 0; i < list.size(); ++i)
                if (list[i].get() == document)
                {
                    RemoveDocument(host, i);
                    return;
                }
        }
    }

    void AssetEditorWindow::CloseDocument(size_t index) { CloseDocument(AssetEditorHost::NewWindow, index); }

    void AssetEditorWindow::CloseDocument(AssetEditorHost host, size_t index)
    {
        DocumentList& documents = Documents(host);
        if (index >= documents.size() || IsAsking())
            return;
        AssetEditorDocument* document = documents[index].get();
        ActiveSlot(host)              = index;
        m_PromptHost                  = host;
        m_PromptFile                  = document->GetFile().filename().u8string();
        // The answer saves and closes this document, whichever tab is active by then.
        m_PromptDocument = document;
        m_Unsaved.Request(document->IsDirty(), "closing it", [this, document] { RemoveDocument(document); });
        m_PromptRequested = m_Unsaved.Asking();
        if (m_PromptRequested)
        {
            // The prompt shows over the host: its window comes to the front, or its major tab becomes the active one.
            if (host == AssetEditorHost::MainWindow)
                m_MainActivation = true;
            else
                ActivateDocument(host, index);
        }
    }

    void AssetEditorWindow::CloseAll(std::function<void()> then)
    {
        m_ClosingKeep = nullptr;
        m_ClosingScope.reset();
        m_ClosingAll      = true;
        m_AfterClosingAll = std::move(then);
        ContinueClosingAll();
    }

    void AssetEditorWindow::CloseOthers(AssetEditorHost host, const AssetEditorDocument* keep, std::function<void()> then)
    {
        m_ClosingScope    = host;
        m_ClosingKeep     = keep;
        m_ClosingAll      = true;
        m_AfterClosingAll = std::move(then);
        ContinueClosingAll();
    }

    void AssetEditorWindow::CloseAll(AssetEditorHost host, std::function<void()> then)
    {
        m_ClosingKeep     = nullptr;
        m_ClosingScope    = host;
        m_ClosingAll      = true;
        m_AfterClosingAll = std::move(then);
        ContinueClosingAll();
    }

    void AssetEditorWindow::ContinueClosingAll()
    {
        // This window's tabs first, then the main window's (of the one host when closing only its tabs), but the one
        // Close Others keeps.
        const auto next = [this]() -> std::optional<std::pair<AssetEditorHost, size_t>> {
            for (const AssetEditorHost host : {AssetEditorHost::NewWindow, AssetEditorHost::MainWindow})
            {
                if (m_ClosingScope && *m_ClosingScope != host)
                    continue;
                const DocumentList& documents = Documents(host);
                for (size_t i = 0; i < documents.size(); ++i)
                    if (documents[i].get() != m_ClosingKeep)
                        return std::pair {host, i};
            }
            return std::nullopt;
        };
        while (m_ClosingAll && !IsAsking())
        {
            const auto target = next();
            if (!target)
            {
                m_ClosingAll  = false;
                m_ClosingKeep = nullptr;
                if (auto then = std::exchange(m_AfterClosingAll, {}))
                    then();
                return;
            }
            const size_t before = TotalDocuments();
            CloseDocument(target->first, target->second);
            if (TotalDocuments() == before && !IsAsking())
                return; // Nothing closed and nothing asked: try again next frame.
        }
    }

    bool AssetEditorWindow::HasUnsavedChanges() const
    {
        const auto dirty = [](const auto& document) { return document->IsDirty(); };
        return std::any_of(m_Documents.begin(), m_Documents.end(), dirty) ||
               std::any_of(m_MainDocuments.begin(), m_MainDocuments.end(), dirty);
    }

    void AssetEditorWindow::Run(Action action) { Run(AssetEditorHost::NewWindow, action); }

    void AssetEditorWindow::Run(AssetEditorHost host, Action action)
    {
        AssetEditorDocument* document = ActiveIn(host);
        if (!document || document->IsStartPage())
            return;
        m_ActionHost = host;
        switch (action)
        {
            case Action::Save:
                if (document->Save())
                    Touch(document);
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
        for (const DocumentList* documents : {&m_Documents, &m_MainDocuments})
            for (const auto& document : *documents)
                if (document->IsDirty())
                    document->Save();
    }

    void AssetEditorWindow::HandleShortcuts()
    {
        const ImGuiIO& io = ImGui::GetIO();
        if (!KeyboardHere() || io.WantTextInput || IsAsking() || !io.KeyCtrl || !TakeShortcutFrame())
            return;
        if (ImGui::IsKeyPressed(ImGuiKey_S, false) && !io.KeyShift)
            Run(Action::Save);
        else if (ImGui::IsKeyPressed(ImGuiKey_Z, true))
            Run(io.KeyShift ? Action::Redo : Action::Undo);
        else if (ImGui::IsKeyPressed(ImGuiKey_Y, true))
            Run(Action::Redo);
        m_Panels.HandleDrawerShortcuts();
    }

    void AssetEditorWindow::HandleMainShortcuts()
    {
        const ImGuiIO& io = ImGui::GetIO();
        if (!m_MainShown || m_MainDocuments.empty() || KeyboardHere() || io.WantTextInput || IsAsking() || !io.KeyCtrl ||
            !TakeShortcutFrame())
            return;
        if (ImGui::IsKeyPressed(ImGuiKey_S, false) && !io.KeyShift)
            Run(AssetEditorHost::MainWindow, Action::Save);
        else if (ImGui::IsKeyPressed(ImGuiKey_Z, true))
            Run(AssetEditorHost::MainWindow, io.KeyShift ? Action::Redo : Action::Undo);
        else if (ImGui::IsKeyPressed(ImGuiKey_Y, true))
            Run(AssetEditorHost::MainWindow, Action::Redo);
        if (LayoutHost() == AssetEditorHost::MainWindow)
            m_Panels.HandleDrawerShortcuts(); // Ctrl+Space: the drawer of the layout shown here.
    }

    ImRect AssetEditorWindow::TabRect(size_t index) const { return IsOpen() ? Window().TabRect(index) : ImRect {}; }
    ImRect AssetEditorWindow::TabCloseRect(size_t index) const
    {
        return IsOpen() ? Window().TabCloseRect(index) : ImRect {};
    }

    void AssetEditorWindow::Draw()
    {
        if (!m_FrameDriven)
            BeginFrame();
        m_Buttons.clear();
        if (!IsAsking())
            m_PromptOpen = false;
        std::vector<MajorTabs*> visible;
        for (auto& document : m_Documents)
            if (document->m_Window->ActiveDocument() == document.get())
                visible.push_back(document->m_Window);
        for (auto* window : visible)
        {
            m_Drawing = window;
            window->DrawWindow(*this);
            m_Drawing = nullptr;
        }
        DrawMainPrompt();
        ContinueClosingAll();
    }

    void MajorTabs::DrawWindow(AssetEditorWindow& editor)
    {
        using EditorTheme::Px;
        if (!m_Root || m_Root->m_SceneEditor != &editor || !m_Root->SceneDetached())
            editor.HandleShortcuts();
        // A platform window of its own without the OS's decoration: the Kans3D titlebar is its menu bar.
        ImGuiWindowClass windowClass;
        windowClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge | ImGuiViewportFlags_NoDecoration;
        ImGui::SetNextWindowClass(&windowClass);
        const ImGuiViewport* main = ImGui::GetMainViewport();
        ImGui::SetNextWindowSize(FirstSize(main->WorkSize), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowPos(main->GetCenter(), ImGuiCond_FirstUseEver, {0.5f, 0.5f});
        if (!OffscreenSession::Current)
            ImGui::SetNextWindowSizeConstraints(ImVec2(300.f, 420.f), {FLT_MAX, FLT_MAX});
        const ImGuiIO& io = ImGui::GetIO();
        if (m_Focus)
        {
            ImGui::SetNextWindowFocus();
            m_Background = false;
        }
        if (m_Moving)
            ImGui::SetNextWindowPos({io.MousePos.x - m_Grab.x, io.MousePos.y - m_Grab.y});
        // Opened by a tab dropped off the main window's strip: the window's tab row comes under the cursor.
        if (const auto at = std::exchange(m_OpenAt, std::nullopt))
            ImGui::SetNextWindowPos({at->x - Px(240.0f), at->y - Titlebar::BandHeight() * 0.5f});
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
                                            ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_MenuBar |
                                            (m_Background ? ImGuiWindowFlags_NoFocusOnAppearing : 0));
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
            // Alt+F4 and the taskbar close command use the same confirmation as the title bar.
            const bool osClose = owned && std::exchange(m_Viewport->PlatformRequestClose, false);
            const bool native    = owned && PlatformWindowFrames::HasNativeFrame(m_Viewport);
            const bool maximized = owned && PlatformWindowFrames::IsMaximized(m_Viewport);
            // Opened again (another document, or one already open): the OS window comes to the front too.
            if (m_Focus && owned && m_Viewport->PlatformWindowCreated && ImGui::GetPlatformIO().Platform_SetWindowFocus)
                ImGui::GetPlatformIO().Platform_SetWindowFocus(m_Viewport);
            DrawTitleRow(editor, owned, native, maximized);
            if (osClose)
                CloseWindow();
            if (editor.Holds(ActiveDocument()))
            {
                if (ActiveDocument()->IsStartPage())
                    editor.DrawStartPage();
                else
                {
                    editor.DrawToolbar(AssetEditorHost::NewWindow);
                    if (editor.m_LayoutWindow == this && editor.LayoutHost() == AssetEditorHost::NewWindow &&
                        (!m_Root || m_Root->m_SceneEditor != &editor || m_Root->SceneDetached()))
                        editor.DrawLayout(AssetEditorHost::NewWindow);
                    else
                        editor.DrawLayoutElsewhere(AssetEditorHost::NewWindow);
                }
            }
            if (editor.m_PromptHost == AssetEditorHost::NewWindow && editor.m_PromptDocument == ActiveDocument())
                editor.DrawPrompt(m_Viewport, ImGui::GetCurrentWindow()->Rect().GetCenter());
        }
        ImGui::End();
        m_Focus = false;
        if (editor.Holds(ActiveDocument()) && editor.m_LayoutWindow == this &&
            editor.m_LayoutFrame == ImGui::GetFrameCount() && editor.LayoutHost() == AssetEditorHost::NewWindow)
            editor.DrawLayoutPanels();
        const bool focused = m_Focused;
        m_Focused          = editor.KeyboardHere();
        if (m_Focused)
            m_Background = false;
        if (m_Focused && !focused && editor.Holds(ActiveDocument()))
        {
            editor.Touch(ActiveDocument());
            editor.m_PreferredLayout = AssetEditorHost::NewWindow;
            editor.m_Active          = *IndexIn(editor, ActiveDocument());
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                editor.RememberHost(AssetEditorHost::NewWindow);
        }
    }

    void AssetEditorWindow::DrawLayout(AssetEditorHost host)
    {
        if (m_LayoutFrame != ImGui::GetFrameCount())
        {
            m_LayoutFrame = ImGui::GetFrameCount();
            m_LayoutDrawnIn.clear();
        }
        m_LayoutDrawnIn.push_back(host);
        if (m_Root && m_Root->m_SceneEditor == this)
        {
            m_Root->m_ScenePanels->DrawDockSpace(m_Root->m_SceneDock);
            m_Root->m_ScenePanels->DrawStatusBar();
            return;
        }
        m_Panels.DrawDockSpace(m_DockSpace);
        m_Panels.DrawStatusBar();
    }

    void AssetEditorWindow::DrawLayoutPanels()
    {
        if (const auto* document = ActiveIn(LayoutHost()); document && document->IsStartPage())
            return;
        if (m_Root && m_Root->m_SceneEditor == this)
        {
            auto& scene = *m_Root->m_ScenePanels;
            scene.Draw();
            scene.DrawDrawer();
            scene.DrawSidebar();
            return;
        }
        m_Panels.SetFocusOnAppearing(!(m_Drawing && m_Drawing->m_Background));
        m_Panels.Draw();
        m_Panels.DrawDrawer();
        m_Panels.DrawSidebar();
        if (AssetEditorDocument* document = ActiveIn(LayoutHost()))
            document->Update();
    }

    void AssetEditorWindow::DrawLayoutElsewhere(AssetEditorHost host)
    {
        // The space of the inner layout, above where the status bar would be.
        using EditorTheme::Px;
        const ImVec2 at    = ImGui::GetCursorScreenPos();
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const ImRect area {at.x, at.y, at.x + avail.x, at.y + avail.y};
        const std::string note        = m_Config.Title + " panels are in another window.";
        const char* label = ICON_FA_TABLE_COLUMNS "  Show the panels here";
        const float noteWidth   = ImGui::CalcTextSize(note.c_str()).x;
        const float buttonWidth = ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2.0f;
        const float centreY     = area.GetCenter().y;
        ImGui::GetWindowDrawList()->AddText({IM_ROUND(area.GetCenter().x - noteWidth * 0.5f), IM_ROUND(centreY - ImGui::GetFontSize() * 1.5f)},
                                            ImGui::GetColorU32(EditorTheme::Colors().TextDim), note.c_str());
        ImGui::SetCursorScreenPos({IM_ROUND(area.GetCenter().x - buttonWidth * 0.5f), IM_ROUND(centreY)});
        if (ImGui::Button(label))
        {
            m_PreferredLayout = host;
            if (host == AssetEditorHost::MainWindow)
                RememberHost(host);
            if (m_Drawing)
                m_Drawing->Activate(m_Drawing->ActiveTab());
        }
        ImGui::SetCursorScreenPos(at);
        ImGui::Dummy({avail.x, std::max(1.0f, avail.y)});
    }

    void AssetEditorWindow::DrawMainMenus()
    {
        m_MainMenus.clear();
        if (m_MainDocuments.empty())
            return;
        DrawMenus(AssetEditorHost::MainWindow);
    }

    void AssetEditorWindow::DrawMainContent()
    {
        m_MainButtons.clear();
        m_MainHost = ImGui::GetCurrentWindow();
        if (m_MainDocuments.empty())
            return;
        ImGui::PushID(m_Config.Kind.c_str());
        if (MainActive() && MainActive()->IsStartPage())
        {
            DrawStartPage();
            ImGui::PopID();
            return;
        }
        DrawToolbar(AssetEditorHost::MainWindow);
        if (LayoutHost() == AssetEditorHost::MainWindow)
            DrawLayout(AssetEditorHost::MainWindow);
        else
            DrawLayoutElsewhere(AssetEditorHost::MainWindow);
        ImGui::PopID();
    }

    void AssetEditorWindow::DrawMainPrompt()
    {
        // Outside the major tab's content: the prompt stays over the main window when another tab turns active (Play
        // shows Scene) until it is answered.
        if (m_PromptHost != AssetEditorHost::MainWindow)
            return;
        if (!m_PromptRequested && !m_Unsaved.Asking())
        {
            m_PromptOpen = false;
            return;
        }
        ImGuiViewport* main = ImGui::GetMainViewport();
        ImGui::PushID(m_Config.Kind.c_str());
        DrawPrompt(main, main->GetWorkCenter());
        ImGui::PopID();
    }

    void AssetEditorWindow::DrawMainPanels()
    {
        if (m_MainShown && !m_MainDocuments.empty() && LayoutHost() == AssetEditorHost::MainWindow)
            DrawLayoutPanels();
    }

    void MajorTabs::DrawTitleRow(AssetEditorWindow& editor, bool owned, bool native, bool maximized)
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
        const bool compact = band.GetWidth() < Px(550.f);
        ImGui::GetCurrentWindow()->DC.CursorPos.x = compact ? band.Min.x + Px(2.f) :
            m_Titlebar.Icon(band.Min.x + Px(EditorTheme::Space3)) + Px(EditorTheme::Space1);
        const float menusLeft = ImGui::GetCursorScreenPos().x;
        if (!ActiveDocument()->IsStartPage())
        {
            if (band.GetWidth() < Px(680))
            {
                if (Widgets::BeginMenu(compact ? ICON_FA_BARS : "Menu"))
                {
                    editor.DrawMenus(AssetEditorHost::NewWindow);
                    Widgets::EndMenu();
                }
            }
            else
                editor.DrawMenus(AssetEditorHost::NewWindow);
        }
        const float menusRight = ImGui::GetCursorScreenPos().x;
        m_Titlebar.Client({menusLeft, band.Min.y}, {menusRight, band.Max.y});
        const float inset = compact ? 0.f : Px(EditorTheme::Space2);
        DrawStrip(menusRight + inset, m_Titlebar.ButtonsLeft() - inset, m_Titlebar);
        const auto clicked =
            m_Titlebar.WindowButtons(maximized, native ? PlatformWindowFrames::GetButtonState(m_Viewport) : TitlebarButtonState {}, native);
        m_Titlebar.End();
        ImGui::EndMenuBar();
        if (owned)
            PlatformWindowFrames::SetHitTest(m_Viewport, [regions = m_Titlebar.Regions()](int x, int y) {
                return regions.HitTest(float(x), float(y));
            });
        if (clicked == Titlebar::Button::Close)
            CloseWindow();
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

    void AssetEditorWindow::DrawMenus(AssetEditorHost host)
    {
        AssetEditorDocument* document = ActiveIn(host);
        const bool           asking   = IsAsking();
        const bool           main     = host == AssetEditorHost::MainWindow;
        const auto           begin    = [&](const char* name) {
            if (main)
                m_MainMenus.push_back(name);
            return Widgets::BeginMenu(name);
        };
        if (begin("File"))
        {
            if (Widgets::IconMenuItem(ICON_FA_FLOPPY_DISK, "Save", "Ctrl+S", false, document && document->IsDirty()))
                Run(host, Action::Save);
            if (Widgets::IconMenuItem("", "Save All", nullptr, false, HasUnsavedChanges()))
                SaveAll();
            ImGui::Separator();
            if (Widgets::IconMenuItem(ICON_FA_XMARK, "Close Tab", nullptr, false, document && !asking))
                CloseDocument(host, m_Drawing ? *m_Drawing->IndexIn(*this, document) : ActiveSlot(host));
            Widgets::EndMenu();
        }
        if (begin("Edit"))
        {
            if (Widgets::IconMenuItem(ICON_FA_ROTATE_LEFT, "Undo", "Ctrl+Z", false, document && document->CanUndo()))
                Run(host, Action::Undo);
            if (Widgets::IconMenuItem(ICON_FA_ROTATE_RIGHT, "Redo", "Ctrl+Y", false, document && document->CanRedo()))
                Run(host, Action::Redo);
            Widgets::EndMenu();
        }
        if (begin("Asset"))
        {
            if (Widgets::IconMenuItem(ICON_FA_FOLDER_OPEN, "Find in Content Browser", nullptr, false, document && m_Find))
                Run(host, Action::FindInContentBrowser);
            Widgets::EndMenu();
        }
        if (begin("Window"))
        {
            if (m_Root && m_Root->m_SceneEditor == this)
            {
                m_Root->m_ScenePanels->DrawWindowMenu();
                Widgets::EndMenu();
                return;
            }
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

    void AssetEditorWindow::DrawToolbar(AssetEditorHost host)
    {
        // The active document's actions, on a row under the title row.
        using EditorTheme::Px;
        AssetEditorDocument* document = ActiveIn(host);
        std::vector<Button>& buttons  = host == AssetEditorHost::MainWindow ? m_MainButtons : m_Buttons;
        ImGuiWindow*         window   = ImGui::GetCurrentWindow();
        const float          row      = Px(36.0f);
        const float height = row + (window->Size.x < 80 * ImGui::GetFontSize() ? ImGui::GetStyle().ScrollbarSize : 0.f);
        const ImVec2 at    = ImGui::GetCursorScreenPos();
        window->DrawList->AddRectFilled(
            at, {at.x + window->Size.x, at.y + height}, ImGui::GetColorU32(EditorTheme::Colors().Panel));
        ImGui::PushID(document);
        ImGui::BeginChild(
            "##AssetToolbar", {0, height}, 0, ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoNavFocus);
        ImGui::SetCursorPos({Px(EditorTheme::Space3), (row - Px(26.0f)) * 0.5f});
        const Action actions[] = {
            Action::Save, Action::Revert, Action::Undo, Action::Redo, Action::FindInContentBrowser};
        const char*           tips[] = {"Save the asset (Ctrl+S)",
                                        "Discard the unsaved changes",
                                        "Undo (Ctrl+Z)",
                                        "Redo (Ctrl+Y)",
                                        "Show the asset in the Content Browser"};
        std::optional<Action> run;
        for (size_t i = 0; i < std::size(actions); ++i)
        {
            const Action action  = actions[i];
            const bool   enabled = document && !IsAsking() &&
                                   (action == Action::Save                 ? document->IsDirty() :
                                    action == Action::Undo                 ? document->CanUndo() :
                                    action == Action::Redo                 ? document->CanRedo() :
                                    action == Action::Revert               ? document->CanRevert() :
                                    action == Action::FindInContentBrowser ? bool(m_Find) :
                                                                             true);
            if (i > 0)
                ImGui::SameLine(0.0f, Px(action == Action::FindInContentBrowser ? 12.0f : 2.0f));
            ImGui::BeginDisabled(!enabled);
            const bool compact = window->Size.x < 52 * ImGui::GetFontSize();
            if (Widgets::TextButton(ActionIcon(action), compact ? "" : ActionName(action), tips[i]))
                run = action;
            ImGui::EndDisabled();
            buttons.push_back({action, {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()}, enabled});
        }
        if (document)
        {
            // The document's own controls follow on the row.
            ImGui::SameLine(0.0f, Px(12.0f));
            ImGui::PushID(document);
            document->DrawToolbarExtras();
            ImGui::PopID();
        }
        ImGui::EndChild();
        ImGui::PopID();
        ImGui::SetCursorScreenPos({at.x, at.y + height});
        if (run)
            Run(host, *run);
    }

    void AssetEditorWindow::DrawPrompt(ImGuiViewport* viewport, ImVec2 centre)
    {
        // The editor's unsaved-changes prompt, over the host of the document it asks about.
        // Opened when asked, and again while the question stands if something closed it (a window taking the focus
        // closes the modal, as the scene's panels turning active do).
        if (m_PromptRequested || (m_Unsaved.Asking() && !ImGui::IsPopupOpen("Unsaved Changes###AssetEditorUnsaved")))
        {
            ImGui::OpenPopup("Unsaved Changes###AssetEditorUnsaved");
            m_PromptRequested = false;
        }
        ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, {0.5f, 0.5f});
        if (viewport)
            ImGui::SetNextWindowViewport(viewport->ID);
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
            const size_t before = TotalDocuments();
            auto*        closing = std::exchange(m_ClosingWindow, nullptr);
            m_Unsaved.Resolve(*choice, [this, closing] {
                if (closing)
                {
                    for (auto entry : closing->m_Entries)
                        if (closing->IndexIn(*entry.Editor, entry.Document) && entry.Document->IsDirty() &&
                            !entry.Document->Save())
                            return UnsavedChanges::SaveResult::Failed;
                    return UnsavedChanges::SaveResult::Saved;
                }
                // The document asked about, not whichever is active now.
                AssetEditorDocument* document = Holds(m_PromptDocument) ? m_PromptDocument : nullptr;
                return document && document->Save() ? UnsavedChanges::SaveResult::Saved : UnsavedChanges::SaveResult::Failed;
            });
            if (TotalDocuments() != before && !m_ClosingAll)
                if (auto next = std::exchange(m_AfterClosingAll, {}))
                    next();
            // Cancelled (or a failed save): the document stays, and so does every other one.
            if (TotalDocuments() == before && !m_Unsaved.Asking())
            {
                m_ClosingAll = false;
                m_AfterClosingAll = {};
            }
        }
        ImGui::EndPopup();
    }

    void MajorTabs::PlaceOnMonitor()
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
