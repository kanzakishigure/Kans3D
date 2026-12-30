#include "UIDesignerPanel.h"
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <utility>
#include <misc/cpp/imgui_stdlib.h>
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Renderer/View/RenderView.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Renderer/Resource/RenderAssetCache.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Scene/Serialization/SceneFields.h"
#include "Kans3D/Text/FontSystem.h"
#include "Kans3D/UI/Import/UIImporter.h"
#include "Kans3D/UI/StringTable.h"
#include "Kans3D/UI/UICursor.h"
#include "Kans3D/UI/UINavigation.h"
#include "Kans3D/UI/UIStyleEdits.h"
#include "../../Debug/CaptureControls.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/UI/SourceBuild.h"
#include "UI/Fields/AssetChoiceRow.h"
#include "UI/Widgets/CurveEditor.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/PropertyGrid.h"
#include "UI/Widgets/TimelineKeys.h"
#include "UIStyleValue.h"

namespace Kans
{
    namespace
    {
        // While the scene is being edited its backdrop is rendered again at most this often.
        constexpr double SceneRefreshSeconds = 0.25;
        constexpr float  MaxPreviewSide      = 4096.0f;

        struct Preset
        {
            const char* Name;
            float       Width, Height;
        };
        const Preset Resolutions[] {{"1920 x 1080", 1920, 1080},
                                    {"1280 x 720", 1280, 720},
                                    {"1366 x 768", 1366, 768},
                                    {"1920 x 1200", 1920, 1200},
                                    {"3440 x 1440", 3440, 1440},
                                    {"3840 x 2160", 3840, 2160},
                                    {"1080 x 2340", 1080, 2340},
                                    {"2560 x 1440", 2560, 1440},
                                    {"1080 x 1920", 1080, 1920},
                                    {"750 x 1334", 750, 1334},
                                    {"2048 x 1536", 2048, 1536}};

        const char* TypeName(UIWidgetType type)
        {
            static const char* names[] {"Panel",
                                        "Image",
                                        "Text",
                                        "UI",
                                        "Button",
                                        "Toggle",
                                        "Slider",
                                        "Scroll View",
                                        "Input Field",
                                        "Background Blur",
                                        "List View",
                                        "Dropdown",
                                        "Progress Bar",
                                        "Tabs"};
            return names[int(type)];
        }
        const char* TypeIcon(UIWidgetType type)
        {
            switch (type)
            {
                case UIWidgetType::Panel:
                    return ICON_FA_SQUARE;
                case UIWidgetType::Image:
                    return ICON_FA_IMAGE;
                case UIWidgetType::Text:
                    return ICON_FA_FONT;
                case UIWidgetType::UIInstance:
                    return ICON_FA_DESKTOP;
                case UIWidgetType::Button:
                    return ICON_FA_HAND_POINTER;
                case UIWidgetType::Toggle:
                    return ICON_FA_SQUARE_CHECK;
                case UIWidgetType::Slider:
                    return ICON_FA_SLIDERS;
                case UIWidgetType::Dropdown:
                    return ICON_FA_CARET_DOWN;
                case UIWidgetType::ProgressBar:
                    return ICON_FA_MINUS;
                case UIWidgetType::Tabs:
                    return ICON_FA_TABLE_COLUMNS;
                case UIWidgetType::ListView:
                    return ICON_FA_LIST;
                case UIWidgetType::ScrollView:
                    return ICON_FA_FILE_LINES;
                case UIWidgetType::InputField:
                    return ICON_FA_I_CURSOR;
                case UIWidgetType::BackgroundBlur:
                    return ICON_FA_LAYER_GROUP;
            }
            return ICON_FA_SQUARE;
        }

        const glm::vec4 NewPanelFill {.1f, .1f, .12f, .85f};

        void SetPicture(UIWidget& widget, const std::string& value)
        {
            auto& props = widget.Properties;
            // The default panel colour would hide its first picture.
            if (widget.Type == UIWidgetType::Panel && !value.empty() && !props["Texture"].IsDefined())
                if (const auto tint = UIVec4(props["BackgroundColor"]); tint == NewPanelFill || tint.a == 0)
                    props["BackgroundColor"] = UIEncode(glm::vec4(1));
            if (value.empty())
                props.remove("Texture");
            else
                props["Texture"] = value;
        }

        // The colour of a new widget.
        glm::vec4 DefaultFill(UIWidgetType type)
        {
            switch (type)
            {
                case UIWidgetType::Image:
                    return {1, 1, 1, 1};
                case UIWidgetType::Button:
                    return {.24f, .25f, .29f, 1};
                case UIWidgetType::Toggle:
                    return {.2f, .2f, .23f, 1};
                case UIWidgetType::Slider:
                    return {.2f, .2f, .23f, 1};
                case UIWidgetType::InputField:
                    return {.11f, .11f, .12f, 1};
                default:
                    return {0, 0, 0, 0};
            }
        }

        bool Contains(const UIWidget& w, uint64_t id)
        {
            return w.ID == id ||
                   std::any_of(w.Children.begin(), w.Children.end(), [&](const auto& c) { return Contains(c, id); });
        }

        UIWidget Make(UIWidgetType type, std::string name, glm::vec2 size)
        {
            UIWidget w;
            w.Type            = type;
            w.Name            = std::move(name);
            w.Rect.AnchorsMin = w.Rect.AnchorsMax = {.5f, .5f};
            w.Rect.Size                           = size;
            return w;
        }

        // Fills the parent, inset by `inset` on every side.
        void Stretch(UIWidget& w, float inset = 0)
        {
            w.Rect.AnchorsMin = {0, 0};
            w.Rect.AnchorsMax = {1, 1};
            w.Rect.Offsets    = glm::vec4(inset);
        }

        ImU32 Color(glm::vec4 c, float alpha = 1) { return ImGui::GetColorU32(ImVec4(c.r, c.g, c.b, c.a * alpha)); }
        ImU32 Color(const ImVec4& c, float alpha = 1) { return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * alpha)); }
    } // namespace

    UIDesignerPanel::UIDesignerPanel() : m_Scene(std::make_shared<SceneBackdrop>()) {}
    UIDesignerPanel::~UIDesignerPanel() = default;

    bool UIDesignerPanel::Load(const std::filesystem::path& file)
    {
        std::ifstream in(file, std::ios::binary);
        std::string   text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (!in && !in.eof())
        {
            m_Status = "Cannot read " + file.filename().u8string();
            return false;
        }
        auto parsed = ParseUISource(reinterpret_cast<const std::byte*>(text.data()), text.size());
        if (auto* error = std::get_if<AssetError>(&parsed))
        {
            m_Status = file.filename().u8string() + ": " + error->Message;
            return false;
        }
        m_File        = file;
        m_SourceFile.Disk = std::move(text);
        m_Data        = std::get<UIData>(std::move(parsed));
        m_Loaded      = true;
        m_LayoutDirty = true;
        m_Drag        = Drag::None;
        m_Status.clear();
        return true;
    }

    bool UIDesignerPanel::Open(const std::filesystem::path& file)
    {
        // The document names the file even when it cannot be read, so its tab shows why.
        m_File = file;
        if (!Load(file))
            return false;
        ResetHistory();
        Select(0);
        m_Animation.clear();
        m_Recording = m_Playing = m_Sampling = false;
        m_Resolution   = m_Data.ReferenceResolution;
        AutoPreview();
        return true;
    }

    void UIDesignerPanel::Revert()
    {
        // A document whose file could not be read tries again, as opening it.
        if (!m_Loaded)
        {
            if (!m_File.empty())
                Open(m_File);
            return;
        }
        // The file as saved, with a new history; the view (resolution, background, preview state) stays.
        if (m_File.empty() || !Load(m_File))
            return;
        ResetHistory();
        Restored();
    }

    void UIDesignerPanel::ReserveIDs()
    {
        auto visit = [&](auto&& self, const std::vector<UIWidget>& nodes) -> void {
            for (const auto& w : nodes)
            {
                if (m_Used.insert(w.ID).second)
                    m_Next = std::max(m_Next, w.ID);
                self(self, w.Children);
            }
        };
        visit(visit, m_Data.Widgets);
    }

    uint64_t UIDesignerPanel::NewID()
    {
        do
            ++m_Next;
        while (!m_Next || !m_Used.insert(m_Next).second);
        return m_Next;
    }

    void UIDesignerPanel::RestoreSelection(Selection selection)
    {
        m_Selection   = std::move(selection.IDs);
        m_Selected    = selection.Primary;
        m_RangeAnchor = selection.Anchor;
    }

    void UIDesignerPanel::ResetHistory()
    {
        ReserveIDs();
        m_ExternalEdits = false;
        m_Pending       = false;
        m_Before        = {};
        m_UndoStack.clear();
        m_RedoStack.clear();
        m_Committed     = m_Data;
        m_CommittedText = DumpUISource(m_Data);
        m_SavedText     = m_CommittedText;
        m_Dirty         = false;
        m_EditHolder    = 0;
    }

    uint32_t UIDesignerPanel::EditHolder() const
    {
        return ImGui::GetCurrentContext() ? ImGui::GetActiveID() : 0u;
    }

    static void UpdateWidgetLinks(UIData& data, const UIWidget& target, const std::string& original, bool deleting)
    {
        std::string path;
        std::set<std::string> existing;
        auto                  locate = [&](auto&& self, const auto& nodes, const std::string& prefix) -> void {
            for (const auto& w : nodes)
            {
                const auto full = prefix + (&w == &target ? original : w.Name);
                existing.insert(full);
                if (&w == &target)
                    path = full;
                self(self, w.Children, full + "/");
            }
        };
        locate(locate, data.Widgets, "");
        const auto replacement = path.substr(0, path.size() - original.size()) + target.Name;
        auto       update      = [&](auto&& self, auto& nodes, const std::string& prefix) -> void {
            for (auto& w : nodes)
            {
                auto rewrite = [&](const char* key, const std::string& root) {
                    const bool content = w.Type == UIWidgetType::ScrollView && std::string_view(key) == "Content";
                    auto value = UIProperty<std::string>(w, key, content ? "Content" : "");
                    if (value.empty())
                        return;
                    const auto full = root + value;
                    if (full == path || full.rfind(path + "/", 0) == 0)
                        w.Properties[key] = deleting || target.Name.empty() ?
                                                "" :
                                                replacement.substr(root.size()) + full.substr(path.size());
                };
                for (auto key : {"NavUp", "NavDown", "NavLeft", "NavRight"})
                    rewrite(key, "");
                const auto childRoot = prefix + w.Name + "/";
                for (auto key : {"Fill", "Check", "Handle", "Viewport", "Content", "Placeholder"})
                {
                    const auto value = UIProperty<std::string>(w, key, "");
                    if (path.rfind(childRoot, 0) == 0 && (value.empty() || existing.count(childRoot + value)))
                        rewrite(key, childRoot);
                    else if (!value.empty() && !existing.count(childRoot + value))
                        rewrite(key, "");
                }
                self(self, w.Children, childRoot);
            }
        };
        update(update, data.Widgets, "");
    }

    void UIDesignerPanel::TrackEdits(bool finish)
    {
        if (!m_Loaded)
            return;
        if (!finish && (m_Drag != Drag::None || (!m_Pending && !m_ExternalEdits)))
            return;
        if (!finish && m_Pending && m_EditHolder && EditHolder() == m_EditHolder)
            return;
        auto text = DumpUISource(m_Data);
        if (text == m_CommittedText)
        {
            m_Pending    = false;
            m_EditHolder = 0;
            m_Dirty      = m_CommittedText != m_SavedText;
            return;
        }
        // An edit made while a control holds the mouse or the keyboard stays pending while that control holds it;
        // it is a step of its own once the control lets go or another one takes over (typing a name, then dragging
        // Rotation, is two steps).
        const uint32_t holder = finish ? 0u : EditHolder();
        if (holder != 0 && (m_EditHolder == 0 || m_EditHolder == holder))
        {
            m_EditHolder = holder;
            m_Dirty      = text != m_SavedText;
            return;
        }
        // The committed snapshot still has the name from before typing began.
        auto rename = [&](auto&& self, const auto& before, const auto& after) -> bool {
            for (size_t i = 0; i < before.size() && i < after.size(); ++i)
            {
                if (before[i].ID != after[i].ID)
                    continue;
                if (before[i].Name != after[i].Name)
                {
                    auto* renamed = Find(after[i].ID);
                    if (after[i].Name.empty() || after[i].Name.find('/') != std::string::npos ||
                        std::any_of(after.begin(), after.end(), [&](const UIWidget& sibling) {
                            return sibling.ID != after[i].ID && sibling.Name == after[i].Name;
                        }))
                    {
                        m_Status      = "Choose a unique widget name without a slash.";
                        renamed->Name = before[i].Name;
                    }
                    else
                        UpdateWidgetLinks(m_Data, after[i], before[i].Name, false);
                    return true;
                }
                if (self(self, before[i].Children, after[i].Children))
                    return true;
            }
            return false;
        };
        if (rename(rename, m_Committed.Widgets, m_Data.Widgets))
        {
            m_LayoutDirty = true;
            text          = DumpUISource(m_Data);
            if (text == m_CommittedText)
            {
                m_Dirty      = text != m_SavedText;
                m_Pending    = false;
                m_EditHolder = 0;
                return;
            }
        }
        ReserveIDs();
        m_Pending = false;
        m_UndoStack.push_back({std::move(m_Committed), m_Before});
        m_Before = CurrentSelection();
        if (m_UndoStack.size() > MaxHistory)
            m_UndoStack.erase(m_UndoStack.begin());
        m_RedoStack.clear();
        m_Committed     = m_Data;
        m_CommittedText = std::move(text);
        m_EditHolder    = 0;
        m_Dirty         = m_CommittedText != m_SavedText;
    }

    std::string UIDesignerPanel::ToolSnapshot() const
    {
        if (m_Pending || m_Drag != Drag::None || (m_ExternalEdits && DumpUISource(m_Data) != m_CommittedText))
            throw std::invalid_argument("Finish the current UI edit first");
        return m_CommittedText;
    }

    void UIDesignerPanel::ApplyToolSnapshot(const std::string& text, bool saved)
    {
        if (text != m_CommittedText)
        {
            auto parsed = ParseUISource(reinterpret_cast<const std::byte*>(text.data()), text.size());
            if (auto* error = std::get_if<AssetError>(&parsed))
                throw std::invalid_argument(error->Message);
            m_Before = CurrentSelection();
            m_Data   = std::get<UIData>(std::move(parsed));
            TrackEdits(true);
        }
        if (saved)
            m_SavedText = text;
        Restored();
    }

    void UIDesignerPanel::EndInteraction()
    {
        // The edit in progress becomes a step, and the control lets go (a held slider or a text field would write
        // its own value over what Undo restores).
        TrackEdits(true);
        m_Drag = Drag::None;
        if (ImGui::GetCurrentContext())
            ImGui::ClearActiveID();
    }

    bool UIDesignerPanel::CanUndo() const
    {
        return !m_UndoStack.empty() || m_Pending ||
               (m_Loaded && m_ExternalEdits && m_Drag == Drag::None && DumpUISource(m_Data) != m_CommittedText);
    }

    void UIDesignerPanel::Restored()
    {
        m_LayoutDirty = true;
        m_Drag        = Drag::None;
        m_EditHolder  = 0;
        m_Guides.clear();
        if (!Find(m_Selected))
            Select(0);
        else
            for (auto it = m_Selection.begin(); it != m_Selection.end();)
                if (!Find(*it))
                    it = m_Selection.erase(it);
                else
                    ++it;
        m_Dirty = m_CommittedText != m_SavedText;
    }

    void UIDesignerPanel::Undo()
    {
        EndInteraction(); // An edit in progress becomes the step this takes back.
        if (m_UndoStack.empty())
            return;
        m_RedoStack.push_back({std::move(m_Committed), CurrentSelection()});
        RestoreSelection(std::move(m_UndoStack.back().Selected));
        m_Before    = CurrentSelection();
        m_Committed = std::move(m_UndoStack.back().Data);
        m_UndoStack.pop_back();
        m_Data          = m_Committed;
        m_CommittedText = DumpUISource(m_Committed);
        Restored();
    }

    void UIDesignerPanel::Redo()
    {
        EndInteraction();
        if (m_RedoStack.empty())
            return;
        m_UndoStack.push_back({std::move(m_Committed), CurrentSelection()});
        RestoreSelection(std::move(m_RedoStack.back().Selected));
        m_Before    = CurrentSelection();
        m_Committed = std::move(m_RedoStack.back().Data);
        m_RedoStack.pop_back();
        m_Data          = m_Committed;
        m_CommittedText = DumpUISource(m_Committed);
        Restored();
    }

    bool UIDesignerPanel::Save()
    {
        if (m_Service && m_Service->IsReadOnly(m_File))
        {
            m_Status = "Plugin content is read-only.";
            return false;
        }
        if (!m_Loaded)
            return false;
        // An edit in progress (Ctrl+S during a drag) is a step of its own, and part of what is written.
        TrackEdits(true);
        if (!m_Dirty)
            return true;
        if (auto problem = ValidateUI(m_Data); std::holds_alternative<AssetError>(problem))
        {
            m_Status = "Not saved: " + std::get<AssetError>(problem).Message;
            return false;
        }
        auto text = SerializeUISource(m_Data);
        if (auto* error = std::get_if<AssetError>(&text))
        {
            m_Status = "Not saved: " + error->Message;
            return false;
        }
        // Written beside the file first, every byte and the close checked, then put in its place: a failed write
        // (a full disk) leaves the file as it was.
        if (auto error = m_SourceFile.WriteSource(m_File, std::get<std::string>(text)))
        {
            m_Status = error->Message;
            return false;
        }
        m_SourceFile.Disk = std::get<std::string>(text);
        // Undoing past what was saved makes the document unsaved again.
        m_SavedText = std::get<std::string>(std::move(text));
        m_Dirty     = DumpUISource(m_Data) != m_SavedText;
        m_LastExport.clear();
        m_Status    = BuildSavedSource(m_Service, m_File);
        return true;
    }

    void UIDesignerPanel::Changed()
    {
        if (!m_Pending)
            m_Before = CurrentSelection();
        m_Pending     = true;
        m_Dirty       = true;
        m_LayoutDirty = true;
    }

    const UIInstance& UIDesignerPanel::Layout()
    {
        if (!m_Layout || m_LayoutDirty || m_PreviewSelection != m_Selected)
        {
            auto preview = m_Data;
            preview.OnOpen.clear();
            m_PreviewSelection = m_Selected;
            auto reveal        = [&](auto&& self, UIWidget& node) -> bool {
                if (node.ID == m_Selected)
                    return true;
                for (size_t j = 0; j < node.Children.size(); ++j)
                    if (self(self, node.Children[j]))
                    {
                        if (node.Type == UIWidgetType::Tabs)
                        {
                            node.Properties.reset(YAML::Clone(node.Properties));
                            node.Properties["SelectedIndex"] = int(j);
                        }
                        return true;
                    }
                return false;
            };
            for (auto& root : preview.Widgets)
                if (reveal(reveal, root))
                    break;
            m_Runtime.clear();
            m_Layout = std::make_shared<UIInstance>(CreateRef<const UIAsset>(std::move(preview)), m_UIResolver);
            m_Layout->SetStyles(m_StyleResolver);
            m_Layout->SetPreviewLocale(m_PreviewLocale);
            m_LayoutDirty = false;
        }
        // Builds the widget tree, and again once nested UI assets are ready; a failure keeps the last tree.
        m_Layout->SetTableAssets(m_PreviewAssets ? &m_PreviewAssets->GetAssetManager() : nullptr);
        const auto refreshed = m_Layout->Refresh();
        const auto* error    = std::get_if<AssetError>(&refreshed);
        m_LayoutError        = error ? error->Message : std::string();
        if (!error && std::get<bool>(refreshed) && m_Sampling && m_Layout->PlayAnimation(m_Animation))
            m_Layout->AdvanceAnimations(m_AnimationTime);
        if (!error && std::get<bool>(refreshed))
        {
            m_Runtime.clear();
            auto index = [&](auto&& self, const std::vector<UIRuntimeWidget>& nodes) -> void {
                for (const auto& w : nodes)
                    if (w.Key == std::to_string(w.Data.ID))
                    {
                        m_Runtime.emplace(w.Data.ID, &w);
                        self(self, w.Children);
                    }
            };
            index(index, m_Layout->Widgets());
        }
        // Laid out with the fonts the game and the preview use (text that fits its size measures the same).
        m_Layout->SetSafeInsets(m_SafePreview ? m_SafeInsets : glm::vec4(0));
        m_Layout->Update(m_Resolution, &FontSystem::Default(), m_FontResolver);
        return *m_Layout;
    }

    void UIDesignerPanel::Select(uint64_t id, bool toggle, bool range)
    {
        if (range && id)
        {
            auto a = std::find(m_Rows.begin(), m_Rows.end(), m_RangeAnchor);
            auto b = std::find(m_Rows.begin(), m_Rows.end(), id);
            if (a != m_Rows.end() && b != m_Rows.end())
            {
                if (!toggle)
                    m_Selection.clear();
                if (a > b)
                    std::swap(a, b);
                m_Selection.insert(a, b + 1);
                m_Selected = id;
                return;
            }
            toggle = false;
        }
        if (!toggle)
            m_Selection.clear();
        if (!id && toggle)
            return;
        m_RangeAnchor = id;
        if (id && !m_Selection.insert(id).second)
        {
            m_Selection.erase(id);
            if (id != m_Selected)
                return;
            id         = 0;
            auto visit = [&](auto&& self, const std::vector<UIWidget>& nodes) -> void {
                for (const auto& node : nodes)
                {
                    if (IsSelected(node.ID))
                        id = node.ID;
                    self(self, node.Children);
                }
            };
            visit(visit, m_Data.Widgets);
        }
        m_Selected = id;
    }

    std::vector<uint64_t> UIDesignerPanel::SelectionRoots() const
    {
        std::vector<uint64_t> roots;
        auto                  visit = [&](auto&& self, const std::vector<UIWidget>& nodes) -> void {
            for (const auto& node : nodes)
                if (IsSelected(node.ID))
                    roots.push_back(node.ID);
                else
                    self(self, node.Children);
        };
        visit(visit, m_Data.Widgets);
        return roots;
    }

    // Nested keys start with the placing instance's key. Authored children have their own unscoped key.
    static void VisitCanvas(const std::vector<UIRuntimeWidget>&                          nodes,
                            uint64_t                                                     owner,
                            const std::function<void(const UIRuntimeWidget&, uint64_t)>& visit)
    {
        for (const auto& w : nodes)
        {
            if (!w.Visible || std::abs(glm::determinant(w.Transform)) < 1e-8f)
                continue;
            const auto id = w.Key.find(':') == std::string::npos ? w.Data.ID : owner;
            visit(w, id);
            VisitCanvas(w.Children, id, visit);
        }
    }

    uint64_t UIDesignerPanel::Pick(glm::vec2 point)
    {
        uint64_t hit = 0;
        VisitCanvas(Layout().Widgets(), 0, [&](const UIRuntimeWidget& w, uint64_t id) {
            if (point.x < w.Clip.x || point.y < w.Clip.y || point.x >= w.Clip.z || point.y >= w.Clip.w)
                return;
            const auto local = glm::inverse(w.Transform) * glm::vec4(point, 0, 1);
            if (local.x >= 0 && local.y >= 0 && local.x < w.Size.x && local.y < w.Size.y)
                hit = id;
        });
        return hit;
    }

    void UIDesignerPanel::SelectBox(glm::vec2 start, glm::vec2 end, bool extend)
    {
        if (!extend)
            Select(0);
        VisitCanvas(Layout().Widgets(), 0, [&](const UIRuntimeWidget& w, uint64_t id) {
            const auto lo = glm::max(glm::vec2(w.Clip), glm::min(start, end));
            const auto hi = glm::min(glm::vec2(w.Clip.z, w.Clip.w), glm::max(start, end));
            if (lo.x >= hi.x || lo.y >= hi.y || hi.x <= w.Bounds.x || hi.y <= w.Bounds.y || lo.x >= w.Bounds.z ||
                lo.y >= w.Bounds.w || IsSelected(id))
                return;
            // Test the other two separating axes in widget space.
            const auto      inv = glm::inverse(w.Transform);
            const glm::vec2 centre(inv * glm::vec4((lo + hi) * .5f, 0, 1));
            const auto      radius =
                (glm::abs(glm::vec2(inv[0])) * (hi.x - lo.x) + glm::abs(glm::vec2(inv[1])) * (hi.y - lo.y)) * .5f;
            if (centre.x + radius.x > 0 && centre.y + radius.y > 0 && centre.x - radius.x < w.Size.x &&
                centre.y - radius.y < w.Size.y)
                Select(id, true);
        });
    }

    UIWidget* UIDesignerPanel::Find(uint64_t id, std::vector<UIWidget>** siblings, UIWidget** parent)
    {
        std::function<UIWidget*(std::vector<UIWidget>&, UIWidget*)> search = [&](std::vector<UIWidget>& list,
                                                                                 UIWidget* owner) -> UIWidget* {
            for (auto& w : list)
            {
                if (w.ID == id)
                {
                    if (siblings)
                        *siblings = &list;
                    if (parent)
                        *parent = owner;
                    return &w;
                }
                if (auto* found = search(w.Children, &w))
                    return found;
            }
            return nullptr;
        };
        return id ? search(m_Data.Widgets, nullptr) : nullptr;
    }

    const UIRuntimeWidget* UIDesignerPanel::RuntimeOf(uint64_t id)
    {
        if (!m_Layout || m_LayoutDirty || m_PreviewSelection != m_Selected)
            Layout();
        auto found = m_Runtime.find(id);
        return found == m_Runtime.end() ? nullptr : found->second;
    }

    uint64_t UIDesignerPanel::AddWidget(UIWidgetType type)
    {
        UIWidget* parent = Find(m_Selected);
        if (parent && parent->Type == UIWidgetType::ListView)
        {
            m_Status = "Use an item template for List View rows.";
            return 0;
        }
        if (parent && parent->Type == UIWidgetType::BackgroundBlur && !parent->Children.empty())
        {
            m_Status = BlurChildError;
            return 0;
        }
        TrackEdits();
        const uint64_t id    = NewID();
        const auto named = [&](const char* base) { return std::string(base) + std::to_string(id); };
        UIWidget   w;
        switch (type)
        {
            case UIWidgetType::ListView:
            case UIWidgetType::Dropdown:
                w = Make(type, named(UITypeName(type)), {260, type == UIWidgetType::ListView ? 160.f : 36.f});
                for (auto title : {"First", "Second", "Third"})
                    w.Properties["Items"].push_back(title);
                w.Properties["SelectedIndex"] = 0;
                w.Properties["Color"]         = UIEncode(NewPanelFill);
                break;
            case UIWidgetType::ProgressBar:
                w                     = Make(type, named("Progress"), {280, 24});
                w.Properties["Value"] = .6f;
                w.Properties["Color"] = UIEncode(glm::vec4(.1f, .55f, .85f, 1));
                break;
            case UIWidgetType::Tabs:
                w = Make(type, named("Tabs"), {400, 280});
                for (int page = 1; page <= 2; ++page)
                {
                    auto child            = Make(UIWidgetType::Panel, "Page" + std::to_string(page), {400, 248});
                    child.ID              = NewID();
                    child.Rect.AnchorsMin = {};
                    child.Rect.AnchorsMax = {1, 1};
                    child.Properties["BackgroundColor"] = UIEncode(NewPanelFill);
                    w.Children.push_back(std::move(child));
                }
                break;
            case UIWidgetType::BackgroundBlur:
                w = Make(type, named("BackgroundBlur"), {400, 300});
                break;
            case UIWidgetType::Panel:
                w                               = Make(type, named("Panel"), {400, 300});
                w.Properties["BackgroundColor"] = UIEncode(NewPanelFill);
                break;
            case UIWidgetType::Image:
                w = Make(type, named("Image"), {200, 200});
                break;
            case UIWidgetType::Text:
                w                     = Make(type, named("Text"), {320, 60});
                w.Properties["Text"]  = "Text";
                w.Properties["Size"]  = 32;
                w.Properties["Color"] = UIEncode(glm::vec4(1));
                break;
            case UIWidgetType::Button: {
                w = Make(type, named("Button"), {240, 64});
                // Its label is a stretched Text child, so it can be styled like any text.
                UIWidget label = Make(UIWidgetType::Text, "Label", {0, 0});
                label.ID       = NewID();
                Stretch(label);
                label.Properties["Text"]                = "Button";
                label.Properties["Size"]                = 28;
                label.Properties["HorizontalAlignment"] = "Center";
                label.Properties["VerticalAlignment"]   = "Center";
                w.Children.push_back(label);
                break;
            }
            case UIWidgetType::Toggle: {
                w = Make(type, named("Toggle"), {40, 40});
                w.Properties["Check"] = "Check";
                auto check = Make(UIWidgetType::Panel, "Check", {0, 0});
                check.ID              = NewID();
                Stretch(check, 8);
                check.Properties["BackgroundColor"] = UIEncode(glm::vec4(.23f, .51f, .96f, 1));
                w.Children.push_back(check);
                break;
            }
            case UIWidgetType::Slider: {
                w = Make(type, named("Slider"), {320, 32});
                w.Properties["Color"] = UIEncode(glm::vec4(0));
                w.Properties["Min"] = 0;
                w.Properties["Max"] = 1;
                w.Properties["Value"] = .5f;
                w.Properties["Fill"] = "Fill";
                w.Properties["Handle"] = "Area/Handle";
                auto track = Make(UIWidgetType::Panel, "Track", {0, 8});
                track.ID                            = NewID();
                track.Rect.AnchorsMin.x = 0;
                track.Rect.AnchorsMax.x = 1;
                track.Properties["BackgroundColor"] = UIEncode(DefaultFill(type));
                auto fill = Make(UIWidgetType::Panel, "Fill", {8, 8});
                fill.ID                             = NewID();
                fill.Properties["BackgroundColor"] = UIEncode(glm::vec4(.23f, .51f, .96f, 1));
                auto area = Make(UIWidgetType::Panel, "Area", {0, 0});
                area.ID                             = NewID();
                area.Properties["BackgroundColor"] = UIEncode(glm::vec4(0));
                Stretch(area);
                // The handle's centre travels between the half-size insets on either axis.
                area.Rect.Offsets = {8, 14, 8, 14};
                auto handle = Make(UIWidgetType::Panel, "Handle", {16, 28});
                handle.ID                            = NewID();
                handle.Properties["BackgroundColor"] = UIEncode(glm::vec4(.82f, .85f, .9f, 1));
                area.Children.push_back(handle);
                w.Children = {track, fill, area};
                break;
            }
            case UIWidgetType::ScrollView: {
                w                 = Make(type, named("ScrollView"), {400, 300});
                w.Properties["Color"] = UIEncode(DefaultFill(type));
                UIWidget viewport = Make(UIWidgetType::Panel, "Viewport", {0, 0});
                viewport.ID           = NewID();
                Stretch(viewport);
                viewport.Properties["ClipChildren"] = true;
                UIWidget content                    = Make(UIWidgetType::Panel, "Content", {400, 600});
                content.ID                          = NewID();
                content.Rect.AnchorsMin = content.Rect.AnchorsMax = {0, 0};
                content.Rect.Pivot                                = {0, 0};
                viewport.Children.push_back(content);
                w.Children.push_back(viewport);
                w.Properties["Viewport"] = "Viewport";
                w.Properties["Content"]  = "Viewport/Content";
                break;
            }
            case UIWidgetType::InputField: {
                w = Make(type, named("InputField"), {320, 56});
                w.Properties["Color"]       = UIEncode(DefaultFill(type));
                w.Properties["Placeholder"] = "Placeholder";
                w.Properties["Size"]        = 24;
                // Shown while the field is empty.
                UIWidget placeholder = Make(UIWidgetType::Text, "Placeholder", {0, 0});
                placeholder.ID       = NewID();
                Stretch(placeholder);
                placeholder.Properties["Text"]  = "Enter text...";
                placeholder.Properties["Size"]  = 24;
                placeholder.Properties["Opacity"] = .45f;
                w.Children.push_back(placeholder);
                break;
            }
            case UIWidgetType::UIInstance:
                w = Make(type, named("UI"), {400, 300});
                if (m_Placing.IsValid())
                {
                    w.Properties["UI"] = m_Placing.ToString();
                    if (auto asset = m_UIResolver ? m_UIResolver(m_Placing) : nullptr)
                        w.Rect.Size = asset->GetData().ReferenceResolution;
                }
                break;
        }
        if (type == UIWidgetType::Button || type == UIWidgetType::Toggle || type == UIWidgetType::Slider)
        {
            if (type != UIWidgetType::Slider)
                w.Properties["Color"] = UIEncode(DefaultFill(type));
            auto states = w.Properties["States"];
            states["Hovered"]["Color"] = UIEncode(glm::vec4(1.2f, 1.2f, 1.2f, 1));
            states["Pressed"]["Color"] = UIEncode(glm::vec4(.75f, .75f, .75f, 1));
            states["Disabled"]["Color"] = UIEncode(glm::vec4(1, 1, 1, .5f));
        }
        if (type == UIWidgetType::Button || type == UIWidgetType::Toggle || type == UIWidgetType::Slider ||
            type == UIWidgetType::InputField)
        {
            w.Properties["CornerRadius"] = UIEncode(glm::vec4(6));
            w.Properties["BorderWidth"] = 1;
            w.Properties["BorderColor"] = UIEncode(glm::vec4(.6f, .7f, .85f, .65f));
            w.Properties["TransitionDuration"] = .1f;
            auto states = w.Properties["States"];
            states["Hovered"]["BorderColor"] = UIEncode(glm::vec4(.55f, .82f, 1, 1));
            states["Selected"]["BorderColor"] = UIEncode(glm::vec4(.3f, .65f, 1, 1));
            states["Pressed"]["BorderWidth"] = 2;
            states["Disabled"]["BorderColor"] = UIEncode(glm::vec4(.6f, .7f, .85f, .25f));
        }
        if (ProjectUIStyles()->Widgets.count(type))
        {
            for (const auto& key : UIStyleKeys())
                w.Properties.remove(key);
            w.Properties.remove("States");
            for (auto& child : w.Children)
                if (child.Type == UIWidgetType::Text)
                {
                    child.Properties.remove("Size");
                    child.Properties.remove("Color");
                    child.Properties.remove("HorizontalAlignment");
                    child.Properties.remove("VerticalAlignment");
                    if (type == UIWidgetType::InputField)
                        child.Properties["Opacity"] = .45f;
                }
        }
        w.ID              = id;
        auto&     targets = parent ? parent->Children : m_Data.Widgets;
        while (std::any_of(targets.begin(), targets.end(), [&](const UIWidget& other) { return w.Name == other.Name; }))
            w.Name += "2";
        targets.push_back(std::move(w));
        Changed();
        Select(id);
        TrackEdits();
        return id;
    }

    std::optional<UIDesignerPanel::Clipboard> UIDesignerPanel::s_Clipboard;

    namespace
    {
        template<class Nodes, class F>
        void WalkWidgets(Nodes& nodes, F visit, const std::string& prefix = {})
        {
            for (auto& w : nodes)
            {
                auto path = prefix + w.Name;
                visit(w, path);
                WalkWidgets(w.Children, visit, path + "/");
            }
        }

        template<class T, class Predicate>
        void RemoveWhere(std::vector<T>& items, Predicate remove)
        {
            items.erase(std::remove_if(items.begin(), items.end(), remove), items.end());
        }

        void FilterTargets(UIData& data, const std::function<bool(uint64_t)>& keep)
        {
            for (auto& clip : data.Animations)
                RemoveWhere(clip.Tracks, [&](const UIAnimationTrack& track) { return !keep(track.WidgetID); });
            RemoveWhere(data.Exposed, [&](const UIExposedProperty& item) { return !keep(item.WidgetID); });
        }

        void Translate(UIRect& rect, glm::vec2 delta)
        {
            for (int axis = 0; axis < 2; ++axis)
                if (rect.AnchorsMin[axis] == rect.AnchorsMax[axis])
                    rect.Position[axis] += delta[axis];
                else
                {
                    rect.Offsets[axis] += delta[axis];
                    rect.Offsets[axis + 2] -= delta[axis];
                }
        }

        // Navigation uses document paths. Component slots are relative to their owner and travel
        // intact with its children. A path into a nested asset follows its placing instance.
        std::string RewriteLinks(UIWidget&                                 w,
                                 const std::map<std::string, std::string>& paths,
                                 bool                                      external,
                                 const std::string&                        source)
        {
            std::string cleared;
            for (auto key : {"NavUp",
                             "NavDown",
                             "NavLeft",
                             "NavRight",
                             "Fill",
                             "Check",
                             "Handle",
                             "Viewport",
                             "Content",
                             "Placeholder"})
            {
                const auto value = UIProperty<std::string>(w, key, "");
                if (value.empty())
                    continue;
                if (std::string_view(key).substr(0, 3) != "Nav")
                {
                    auto relative = source + "/" + value;
                    while (relative.size() > source.size() && !paths.count(relative))
                        relative.resize(relative.rfind('/'));
                    if (relative.size() > source.size())
                        continue;
                }
                auto part = value;
                while (!paths.count(part) && part.find('/') != std::string::npos)
                    part.resize(part.rfind('/'));
                auto found = paths.find(part);
                if (found != paths.end())
                    w.Properties[key] = found->second + value.substr(part.size());
                else if (external)
                {
                    cleared += " " + w.Name + "." + key + " (" + value + ")";
                    w.Properties[key] = "";
                }
            }
            return cleared;
        }

        // "Button2" becomes the first of "Button3", "Button4", ... that no sibling has.
        template<class T>
        std::string FreeWidgetName(const std::vector<T>& siblings, const std::string& name)
        {
            const auto taken = [&](const std::string& candidate) {
                return std::any_of(siblings.begin(), siblings.end(), [&](const auto& w) { return w.Name == candidate; });
            };
            if (!taken(name))
                return name;
            const auto  digits = name.find_last_not_of("0123456789") + 1;
            const auto  stem   = name.substr(0, digits);
            const auto  tail   = name.substr(digits);
            uint64_t    number = !tail.empty() && tail.size() < 10 ? std::stoull(tail) + 1 : 2;
            while (taken(stem + std::to_string(number)))
                ++number;
            return stem + std::to_string(number);
        }
    } // namespace

    bool UIDesignerPanel::CommitTree(UIData candidate, std::vector<uint64_t> selection)
    {
        if (auto result = SerializeUISource(candidate); std::holds_alternative<AssetError>(result))
        {
            m_Status = std::get<AssetError>(result).Message;
            return false;
        }
        TrackEdits(true);
        m_Data = std::move(candidate);
        Changed();
        Select(0);
        for (auto id : selection)
            Select(id, true);
        TrackEdits(true);
        return true;
    }

    bool UIDesignerPanel::DeleteSelected()
    {
        if (!m_Selected)
            return false;
        UIData                       candidate = m_Data;
        uint64_t                     parent    = 0;
        std::unordered_set<uint64_t> removed;
        auto                         erase = [&](auto&& self, std::vector<UIWidget>& nodes, uint64_t owner) -> void {
            for (auto& node : nodes)
                if (IsSelected(node.ID))
                {
                    if (Contains(node, m_Selected))
                        parent = owner;
                    removed.insert(node.ID);
                    WalkWidgets(node.Children, [&](const UIWidget& w, const std::string&) { removed.insert(w.ID); });
                    UpdateWidgetLinks(candidate, node, node.Name, true);
                }
                else
                    self(self, node.Children, node.ID);
            RemoveWhere(nodes, [&](const UIWidget& node) { return IsSelected(node.ID); });
        };
        erase(erase, candidate.Widgets, 0);
        FilterTargets(candidate, [&](uint64_t id) { return !removed.count(id); });
        return !removed.empty() && CommitTree(std::move(candidate), {parent});
    }

    UIDesignerPanel::Clipboard UIDesignerPanel::CopyRoots() const
    {
        Clipboard copy;
        copy.Source                        = m_File;
        auto                         roots = SelectionRoots();
        std::unordered_set<uint64_t> wanted(roots.begin(), roots.end());
        WalkWidgets(m_Data.Widgets, [&](const UIWidget& w, const std::string& path) {
            if (wanted.count(w.ID))
            {
                copy.Part.Widgets.push_back(w);
                copy.Paths.emplace(w.ID, path);
                WalkWidgets(w.Children, [&](const UIWidget& c, const std::string& suffix) {
                    copy.Paths.emplace(c.ID, path + "/" + suffix);
                });
            }
        });
        copy.Part.Animations = m_Data.Animations;
        copy.Part.Exposed    = m_Data.Exposed;
        FilterTargets(copy.Part, [&](uint64_t id) { return copy.Paths.count(id) != 0; });
        std::set<std::string> triggers;
        WalkWidgets(copy.Part.Widgets, [&](const UIWidget& w, const std::string&) {
            if (const YAML::Node states = w.Properties["States"])
                for (const auto& state : states)
                    if (const YAML::Node trigger = state.second["Animation"])
                        triggers.insert(trigger.Scalar());
        });
        RemoveWhere(copy.Part.Animations,
                    [&](const UIAnimation& clip) { return clip.Tracks.empty() && !triggers.count(clip.Name); });
        return copy;
    }

    bool UIDesignerPanel::CutSelected()
    {
        auto copy = CopyRoots();
        copy.Cut  = true;
        if (copy.Part.Widgets.empty() || !DeleteSelected())
            return false;
        s_Clipboard = std::move(copy);
        return true;
    }

    bool UIDesignerPanel::CopySelected() const
    {
        auto copy = CopyRoots();
        if (copy.Part.Widgets.empty())
            return false;
        s_Clipboard = std::move(copy);
        return true;
    }

    uint64_t UIDesignerPanel::Paste() { return s_Clipboard ? Insert(*s_Clipboard, false) : 0; }
    uint64_t UIDesignerPanel::DuplicateSelected() { return Insert(CopyRoots(), true); }

    uint64_t UIDesignerPanel::Insert(Clipboard copy, bool duplicate)
    {
        auto& part = copy.Part;
        if (part.Widgets.empty())
            return 0;
        const bool                   external  = !SameEditorSource(copy.Source, m_File);
        UIData                       candidate = m_Data;
        auto                         used      = m_Used;
        auto                         next      = m_Next;
        std::map<uint64_t, uint64_t> ids;
        for (const auto& entry : copy.Paths)
            used.insert(entry.first);
        WalkWidgets(candidate.Widgets, [&](const UIWidget& w, const std::string&) { used.insert(w.ID); });
        for (const auto& entry : copy.Paths)
        {
            do
                ++next;
            while (!next || !used.insert(next).second);
            ids.emplace(entry.first, next);
        }
        std::map<std::string, std::string> animations;
        for (auto& clip : part.Animations)
        {
            for (auto& track : clip.Tracks)
                track.WidgetID = ids.at(track.WidgetID);
            auto& clips = candidate.Animations;
            auto  found = std::find_if(clips.begin(), clips.end(), [&](const auto& c) { return c.Name == clip.Name; });
            if (!external && found != clips.end() && found->Length == clip.Length)
                found->Tracks.insert(found->Tracks.end(), clip.Tracks.begin(), clip.Tracks.end());
            else
            {
                auto name = FreeWidgetName(clips, clip.Name);
                animations.emplace(clip.Name, name);
                clip.Name = name;
                clips.push_back(std::move(clip));
            }
        }
        if (external || copy.Cut)
            for (auto& item : part.Exposed)
            {
                if (!external && std::any_of(candidate.Exposed.begin(),
                                             candidate.Exposed.end(),
                                             [&](const UIExposedProperty& e) { return e.Name == item.Name; }))
                    continue;
                item.WidgetID = ids.at(item.WidgetID);
                item.Name     = FreeWidgetName(candidate.Exposed, item.Name);
                candidate.Exposed.push_back(std::move(item));
            }

        std::vector<uint64_t> selection;
        for (const auto& root : part.Widgets)
            selection.push_back(ids.at(root.ID));
        // Gather insertion points before changing sibling arrays. Insert bottom up so iterators
        // into another parent's children cannot be invalidated.
        auto insert = [&](auto&& self, std::vector<UIWidget>& nodes, bool top) -> void {
            size_t                 at = nodes.size();
            std::vector<UIWidget*> batch;
            for (size_t i = 0; i < nodes.size(); ++i)
            {
                auto& node = nodes[i];
                self(self, node.Children, false);
                if (duplicate && ids.count(node.ID) && IsSelected(node.ID))
                {
                    for (auto& root : part.Widgets)
                        if (root.ID == node.ID)
                            batch.push_back(&root);
                    at = i + 1;
                }
                if (!duplicate && node.ID == m_Selected)
                    at = i + 1;
            }
            if (!duplicate && ((!m_Selected && top) || (m_Selected && at && nodes[at - 1].ID == m_Selected)))
                for (auto& root : part.Widgets)
                    batch.push_back(&root);
            if (batch.empty())
                return;
            float offset   = 0;
            auto  overlaps = [&] {
                for (auto* root : batch)
                {
                    auto r = root->Rect;
                    Translate(r, glm::vec2(offset));
                    for (const auto& node : nodes)
                        if (node.Rect.AnchorsMin == r.AnchorsMin && node.Rect.AnchorsMax == r.AnchorsMax &&
                            node.Rect.Position == r.Position && node.Rect.Offsets == r.Offsets)
                            return true;
                }
                return false;
            };
            while (overlaps())
            {
                offset += 20;
                if (offset > 2000)
                {
                    offset   = 20;
                    m_Status = "No free offset found. Some copies may overlap.";
                    break;
                }
            }
            for (auto* root : batch)
            {
                Translate(root->Rect, glm::vec2(offset));
                root->Name    = FreeWidgetName(nodes, root->Name);
                auto renumber = [&](UIWidget& w) {
                    w.ID = ids.at(w.ID);
                    if (const YAML::Node states = std::as_const(w.Properties)["States"])
                        for (const auto& state : states)
                            if (const YAML::Node trigger = state.second["Animation"])
                                if (animations.count(trigger.Scalar()))
                                    w.Properties["States"][state.first.Scalar()]["Animation"] =
                                        animations.at(trigger.Scalar());
                };
                renumber(*root);
                WalkWidgets(root->Children, [&](UIWidget& w, const std::string&) { renumber(w); });
                nodes.insert(nodes.begin() + at++, std::move(*root));
            }
        };
        insert(insert, candidate.Widgets, true);
        std::map<uint64_t, std::string> original;
        for (auto& entry : ids)
            original.emplace(entry.second, copy.Paths.at(entry.first));
        std::map<std::string, std::string> paths;
        WalkWidgets(candidate.Widgets, [&](const UIWidget& w, const std::string& path) {
            if (original.count(w.ID))
                paths.emplace(original.at(w.ID), path);
        });
        if (paths.size() != ids.size())
        {
            m_Status = "Cannot paste. The selection or its destination has changed.";
            return 0;
        }
        std::string cleared;
        WalkWidgets(candidate.Widgets, [&](UIWidget& w, const std::string&) {
            if (original.count(w.ID))
                cleared += RewriteLinks(w, paths, external, original.at(w.ID));
        });
        if (!CommitTree(std::move(candidate), selection))
            return 0;
        if (!cleared.empty())
            m_Status = "Cleared links to another file:" + cleared;
        return m_Selected;
    }

    void UIDesignerPanel::SelectAll()
    {
        Select(0);
        WalkWidgets(m_Data.Widgets, [&](const UIWidget& w, const std::string&) { Select(w.ID, true); });
    }

    void UIDesignerPanel::CommandMenu()
    {
        ImGui::BeginDisabled(m_Drag != Drag::None);
        if (ImGui::MenuItem(ICON_FA_ARROW_UP "  Move up", "Alt+Up", false, SelectionCount() == 1))
            m_AfterTree = [this] { Reorder(-1); };
        if (ImGui::MenuItem(ICON_FA_ARROW_DOWN "  Move down", "Alt+Down", false, SelectionCount() == 1))
            m_AfterTree = [this] { Reorder(1); };
        ImGui::Separator();
        if (ImGui::MenuItem("Select all", "Ctrl+A", false, !m_Data.Widgets.empty()))
            SelectAll();
        if (ImGui::MenuItem(ICON_FA_COPY "  Copy", "Ctrl+C", false, m_Selected != 0))
            CopySelected();
        if (ImGui::MenuItem("Cut", "Ctrl+X", false, m_Selected != 0))
            m_AfterTree = [this] { CutSelected(); };
        if (ImGui::MenuItem(ICON_FA_PASTE "  Paste", "Ctrl+V", false, s_Clipboard.has_value()))
            m_AfterTree = [this] { Paste(); };
        if (ImGui::MenuItem(ICON_FA_CLONE "  Duplicate", "Ctrl+D", false, m_Selected != 0))
            m_AfterTree = [this] { DuplicateSelected(); };
        if (ImGui::MenuItem(ICON_FA_TRASH "  Delete", "Del", false, m_Selected != 0))
            m_AfterTree = [this] { DeleteSelected(); };
        if (ImGui::BeginMenu("Align", m_Selected != 0))
        {
            DrawAlign();
            ImGui::EndMenu();
        }
        const bool singleRoot = SelectionRoots().size() == 1;
        if (ImGui::MenuItem("Save as reusable UI...", "Ctrl+Shift+U", false, singleRoot))
            m_SavePart = true;
        if (!singleRoot && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Select one root widget. Put separate widgets under a Panel first.");
        ImGui::EndDisabled();
    }

    void UIDesignerPanel::HandleClipboardKeys()
    {
        const auto& io = ImGui::GetIO();
        if (m_Drag != Drag::None || m_Marquee || !ImGui::IsWindowFocused() || io.WantTextInput ||
            ImGui::IsAnyItemActive() ||
            ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
            return;
        if (io.KeyCtrl)
        {
            if (ImGui::IsKeyPressed(ImGuiKey_C, false))
                CopySelected();
            else if (ImGui::IsKeyPressed(ImGuiKey_X, false))
                CutSelected();
            else if (ImGui::IsKeyPressed(ImGuiKey_V, false))
                Paste();
            else if (ImGui::IsKeyPressed(ImGuiKey_D, false))
                DuplicateSelected();
            else if (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_U, false))
                m_SavePart = true;
            else if (ImGui::IsKeyPressed(ImGuiKey_A, false))
                SelectAll();
            return;
        }
        if (io.KeyAlt)
        {
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, false))
                Reorder(-1);
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, false))
                Reorder(1);
            for (int i = 0; i < 8; ++i)
                if (ImGui::IsKeyPressed(ImGuiKey(ImGuiKey_1 + i), false))
                    Align(Alignment(i));
            return;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Delete, false))
            DeleteSelected();
        const float step = io.KeyShift ? 10.f : 1.f;
        glm::vec2   delta(0);
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow))
            delta.x -= step;
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow))
            delta.x += step;
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
            delta.y -= step;
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
            delta.y += step;
        if (delta != glm::vec2(0))
            MoveSelected(delta);
    }

    static glm::vec4 BoxOf(const glm::mat4& transform, glm::vec2 size)
    {
        glm::vec2 lo(transform[3]), hi = lo;
        for (const auto point : {glm::vec2(size.x, 0), glm::vec2(0, size.y), size})
        {
            glm::vec2 corner(transform * glm::vec4(point, 0, 1));
            lo = glm::min(lo, corner);
            hi = glm::max(hi, corner);
        }
        return {lo, hi};
    }

    std::string UIDesignerPanel::MeasureSelection(Geometry& group, bool targets)
    {
        auto roots = SelectionRoots();
        if (roots.empty())
            return "Select a widget first.";
        group       = {};
        group.Scale = Layout().PixelScale();
        if (!m_LayoutError.empty())
            return m_LayoutError;
        UIWidget*              parent   = nullptr;
        std::vector<UIWidget>* siblings = nullptr;
        Find(roots.front(), &siblings, &parent);
        const auto* owner = parent ? RuntimeOf(parent->ID) : nullptr;
        if (parent && !owner)
            return "The parent is not available.";
        group.Size = owner ? owner->Size : m_Resolution;
        if (owner)
            group.Transform = owner->Transform;
        if (std::abs(glm::determinant(group.Transform)) < 1e-8f || group.Scale <= 0)
            return "The parent has no usable scale.";
        const auto inverse = glm::inverse(group.Transform);
        if (targets)
            group.Targets.emplace_back(0, 0, group.Size);
        for (const auto& node : *siblings)
        {
            if (!targets && !IsSelected(node.ID))
                continue;
            const auto* rt = RuntimeOf(node.ID);
            if (!rt)
                continue;
            auto local = inverse * rt->Transform;
            auto box   = BoxOf(local, rt->Size);
            if (IsSelected(node.ID))
            {
                if (rt->Driven)
                    return "The parent layout positions this widget. Turn on Ignore layout to move it.";
                if (group.Items.empty())
                    group.Frame = box;
                else
                    for (int axis = 0; axis < 2; ++axis)
                    {
                        group.Frame[axis]     = std::min(group.Frame[axis], box[axis]);
                        group.Frame[axis + 2] = std::max(group.Frame[axis + 2], box[axis + 2]);
                    }
                group.Items.push_back({node.ID,
                                       m_Recording && SelectedAnimation() ? rt->EffectiveRect() : node.Rect,
                                       box,
                                       rt->Size,
                                       local,
                                       rt->Path});
            }
            else if (targets && rt->Visible)
                group.Targets.push_back(box);
        }
        if (group.Items.size() != roots.size())
            return "Select widgets with the same parent.";
        return {};
    }

    static float GuideAt(glm::vec4 box, int axis, int edge) { return glm::mix(box[axis], box[axis + 2], edge * .5f); }

    bool UIDesignerPanel::Align(Alignment mode)
    {
        Geometry group;
        auto     error = MeasureSelection(group, false);
        if (!error.empty())
        {
            m_Status = error;
            return false;
        }
        auto&      items      = group.Items;
        const bool distribute = int(mode) >= 6;
        const int  axis       = distribute ? int(mode) - 6 : int(mode) / 3;
        const int  edge       = int(mode) % 3;
        auto       frame      = items.size() == 1 ? glm::vec4(0, 0, group.Size) : group.Frame;
        float      cursor = frame[axis], gap = 0;
        if (distribute)
        {
            if (items.size() < 3)
                return false;
            std::stable_sort(items.begin(), items.end(), [&](const Placement& a, const Placement& b) {
                return a.Box[axis] < b.Box[axis];
            });
            float freeSpace = frame[axis + 2] - cursor;
            for (const auto& item : items)
                freeSpace -= item.Box[axis + 2] - item.Box[axis];
            gap = freeSpace / float(items.size() - 1);
        }
        TrackEdits(true);
        for (const auto& item : items)
        {
            glm::vec2 delta(0);
            delta[axis] =
                distribute ? cursor - item.Box[axis] : GuideAt(frame, axis, edge) - GuideAt(item.Box, axis, edge);
            auto rect = item.Before;
            Translate(rect, delta / group.Scale);
            if (m_Recording && SelectedAnimation())
                KeyWidget(item.ID, "Rect.Position", {rect.Position, 0, 0});
            else
                Find(item.ID)->Rect = rect;
            cursor += item.Box[axis + 2] - item.Box[axis] + gap;
        }
        Changed();
        TrackEdits(true);
        return true;
    }

    void UIDesignerPanel::DrawAlign()
    {
        Geometry           group;
        auto               error    = MeasureSelection(group, false);
        static const char* labels[] = {"Left",
                                       "Horizontal centre",
                                       "Right",
                                       "Top",
                                       "Vertical centre",
                                       "Bottom",
                                       "Distribute horizontally",
                                       "Distribute vertically"};
        for (int i = 0; i < 8; ++i)
        {
            auto reason = i >= 6 && error.empty() && group.Items.size() < 3 ? "Select at least three widgets." : error;
            if (ImGui::MenuItem(labels[i], ("Alt+" + std::to_string(i + 1)).c_str(), false, reason.empty()))
                Align(Alignment(i));
            if (!reason.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", reason.c_str());
        }
    }

    bool UIDesignerPanel::BeginDrag(glm::vec2 mouse, bool resize)
    {
        if (m_Drag != Drag::None || (resize && SelectionCount() != 1))
            return false;
        auto error = MeasureSelection(m_Start, true);
        if (!error.empty())
        {
            m_Status = error;
            return false;
        }
        if (resize && std::abs(glm::determinant(m_Start.Items.front().Local)) < 1e-8f)
            return false;
        if (m_Pending || m_ExternalEdits)
            TrackEdits(true);
        m_DragOrigin = mouse;
        m_Drag       = resize ? Drag::Resize : Drag::Move;
        return true;
    }

    void UIDesignerPanel::DragTo(glm::vec2 mouse, float zoom, bool snap, float dpi)
    {
        if (m_Drag == Drag::None)
            return;
        const auto& g       = m_Start;
        const auto  inverse = glm::inverse(g.Transform);
        glm::vec2   delta(inverse * glm::vec4(mouse - m_DragOrigin, 0, 0));
        m_Guides.clear();
        const bool      resize = m_Drag == Drag::Resize;
        const auto&     first  = g.Items.front();
        const glm::vec2 handle(first.Local * glm::vec4(first.Size, 0, 1));
        if (snap)
            for (int axis = 0; axis < 2; ++axis)
            {
                const float distance   = 6.f * dpi * glm::length(glm::vec2(inverse[0][axis], inverse[1][axis])) / zoom;
                float       adjustment = 0, target = 0;
                bool        found = false;
                std::tuple<float, bool, bool, size_t, float> best;
                for (size_t index = 0; index < g.Targets.size(); ++index)
                    for (int edge = resize ? 2 : 0; edge < 3; ++edge)
                        for (int other = 0; other < 3; ++other)
                        {
                            const float line   = GuideAt(g.Targets[index], axis, other);
                            const float origin = resize ? handle[axis] : GuideAt(g.Frame, axis, edge);
                            const float shift  = line - (origin + delta[axis]);
                            const auto  rank = std::make_tuple(std::abs(shift), index != 0, edge != other, index, line);
                            if (std::abs(shift) <= distance && (!found || rank < best))
                            {
                                best       = rank;
                                adjustment = shift;
                                target     = line;
                                found      = true;
                            }
                        }
                if (!found)
                {
                    const float origin = resize ? handle[axis] : g.Frame[axis];
                    delta[axis]        = std::round(origin + delta[axis]) - origin;
                }
                else
                {
                    delta[axis] += adjustment;
                    glm::vec2 a(0), b = g.Size;
                    a[axis] = b[axis] = target;
                    m_Guides.emplace_back(glm::vec2(g.Transform * glm::vec4(a, 0, 1)),
                                          glm::vec2(g.Transform * glm::vec4(b, 0, 1)));
                }
            }
        for (const auto& item : g.Items)
        {
            auto rect = item.Before;
            if (!resize)
                Translate(rect, delta / g.Scale);
            else
            {
                glm::vec2 growth(glm::inverse(item.Local) * glm::vec4(delta, 0, 0));
                growth                = glm::max(growth, glm::vec2(g.Scale) - item.Size);
                const auto      pivot = growth * rect.Pivot;
                const glm::vec2 correction(item.Local * glm::vec4(pivot, 0, 0));
                Translate(rect, (correction - pivot) / g.Scale);
                for (int i = 0; i < 2; ++i)
                    if (rect.AnchorsMin[i] != rect.AnchorsMax[i])
                        rect.Offsets[i + 2] -= growth[i] / g.Scale;
                    else
                    {
                        rect.Size[i] += growth[i] / g.Scale;
                        rect.Position[i] += pivot[i] / g.Scale;
                    }
            }
            if (m_Recording && SelectedAnimation())
            {
                KeyWidget(item.ID, resize ? "Rect.Size" : "Rect.Position", {resize ? rect.Size : rect.Position, 0, 0});
                continue;
            }
            auto* widget = Find(item.ID);
            if (!widget || widget->Rect == rect)
                continue;
            widget->Rect = rect;
            if (!m_Pending)
                m_Before = CurrentSelection();
            m_Pending = m_Dirty = true;
            if (!m_Layout->SetRect(item.Path, rect))
                m_LayoutDirty = true;
        }
    }

    void UIDesignerPanel::FinishDrag(bool cancel)
    {
        if (m_Drag == Drag::None)
            return;
        m_Drag    = Drag::None;
        m_Pressed = 0;
        m_Guides.clear();
        if (cancel && m_Pending)
        {
            m_Data        = m_Committed;
            m_LayoutDirty = true;
            m_Dirty       = m_CommittedText != m_SavedText;
            m_Pending     = false;
        }
        else if (m_Pending)
        {
            TrackEdits(true);
            // Refresh the preview source too, so a later nested reload keeps the final rectangles.
            m_LayoutDirty = true;
        }
        m_Start = {};
    }

    void UIDesignerPanel::MoveSelected(glm::vec2 delta, bool resize)
    {
        if (delta == glm::vec2(0))
            return;
        TrackEdits();
        if (BeginDrag({}, resize))
        {
            DragTo(delta, 1, false);
            FinishDrag();
        }
    }

    void UIDesignerPanel::SetAnchors(glm::vec2 anchorMin, glm::vec2 anchorMax)
    {
        TrackEdits(); // Each of these edits is an undo step of its own (a canvas drag is one).
        UIWidget*   w  = Find(m_Selected);
        const auto* rt = w ? RuntimeOf(w->ID) : nullptr;
        if (!w || !rt)
            return;
        Geometry g;
        if (!MeasureSelection(g, false).empty() || g.Items.size() != 1)
            return;
        const auto&     item       = g.Items.front();
        const auto      scale      = g.Scale;
        const auto      parentSize = g.Size;
        const auto      size       = rt->Size;
        const auto      pivot      = size * w->Rect.Pivot;
        const auto      localMin   = glm::vec2(item.Local * glm::vec4(pivot, 0, 1)) - pivot;
        auto&           r = w->Rect;
        for (int i = 0; i < 2; ++i)
        {
            if (anchorMin[i] == anchorMax[i])
            {
                r.Size[i]     = size[i] / scale;
                r.Position[i] = (localMin[i] + size[i] * r.Pivot[i] - parentSize[i] * anchorMin[i]) / scale;
            }
            else
            {
                r.Offsets[i]     = (localMin[i] - parentSize[i] * anchorMin[i]) / scale;
                r.Offsets[i + 2] = (parentSize[i] * anchorMax[i] - (localMin[i] + size[i])) / scale;
            }
        }
        r.AnchorsMin = anchorMin;
        r.AnchorsMax = anchorMax;
        Changed();
        TrackEdits();
    }

    void UIDesignerPanel::DrawPanel(const std::string& panel)
    {
        if (!m_Loaded)
        {
            ImGui::TextDisabled("%s", m_Status.c_str());
            return;
        }
        ImGui::BeginDisabled(m_Drag != Drag::None && panel != DesignerPanel);
        if (panel == PalettePanel)
            DrawPalette();
        else if (panel == WidgetTreePanel)
            DrawWidgetTree();
        else if (panel == DesignerPanel)
            DrawCanvas();
        else if (panel == AnimationsPanel)
            DrawAnimations();
        else if (panel == DetailsPanel)
            DrawDetails();
        ImGui::EndDisabled();
    }

    void UIDesignerPanel::DrawWidgetTree()
    {
        HandleClipboardKeys();
        m_Rows.clear();
        DrawTree(m_Data.Widgets);
        if (auto id = std::exchange(m_RowClick, std::nullopt))
            Select(*id, ImGui::GetIO().KeyCtrl, ImGui::GetIO().KeyShift);
        // Dropping a widget on empty space moves it to the root.
        const ImVec2 rest = ImGui::GetContentRegionAvail();
        ImGui::InvisibleButton("##root", {std::max(rest.x, 1.0f), std::max(rest.y, 1.0f)});
        if (ImGui::IsItemClicked() && !ImGui::GetIO().KeyCtrl)
            Select(0);
        if (ImGui::BeginPopupContextItem("##rootCommands"))
        {
            CommandMenu();
            ImGui::EndPopup();
        }
        if (ImGui::BeginDragDropTarget())
        {
            if (const auto* payload = ImGui::AcceptDragDropPayload("ui_widget"))
                m_Drop = std::make_pair(*static_cast<const uint64_t*>(payload->Data), uint64_t(0));
            ImGui::EndDragDropTarget();
        }
        if (auto command = std::exchange(m_AfterTree, {}))
            command();
        DrawReusableDialog();
        // A drop moves the widget once the tree is drawn (never while the loop walks the widgets it would move).
        if (const auto drop = std::exchange(m_Drop, std::nullopt))
            Reparent(drop->first, drop->second);
    }

    bool UIDesignerPanel::Reparent(uint64_t id, uint64_t parent)
    {
        std::vector<UIWidget>* siblings = nullptr;
        UIWidget*              dragged  = Find(id, &siblings);
        if (!dragged || (parent && (Contains(*dragged, parent) || !Find(parent))))
            return false;
        if (auto* target = Find(parent); target && target->Type == UIWidgetType::BackgroundBlur &&
                                         !target->Children.empty() && siblings != &target->Children)
        {
            m_Status = BlurChildError;
            return false;
        }
        if (auto* target = Find(parent); target && target->Type == UIWidgetType::ListView)
        {
            m_Status = "Use an item template for List View rows.";
            return false;
        }
        TrackEdits(true);
        std::map<uint64_t, std::string> old;
        WalkWidgets(m_Data.Widgets, [&](const UIWidget& w, const std::string& path) { old.emplace(w.ID, path); });
        auto     before = m_Data;
        UIWidget moved = std::move(*dragged);
        siblings->erase(siblings->begin() + (dragged - siblings->data()));
        // Found again by its ID: the erase moved the widgets after the dragged one.
        if (UIWidget* target = parent ? Find(parent) : nullptr)
            target->Children.push_back(std::move(moved));
        else
            m_Data.Widgets.push_back(std::move(moved));
        std::map<std::string, std::string> paths;
        WalkWidgets(m_Data.Widgets,
                    [&](const UIWidget& w, const std::string& path) { paths.emplace(old.at(w.ID), path); });
        WalkWidgets(m_Data.Widgets, [&](UIWidget& w, const std::string& path) {
            auto source = old.at(w.ID);
            RewriteLinks(w, paths, false, source);
            for (auto key : {"Check", "Fill", "Handle", "Content", "Viewport", "Placeholder"})
            {
                auto relative = UIProperty<std::string>(w, key, "");
                auto dest     = paths.find(source + "/" + relative);
                if (dest != paths.end())
                    w.Properties[key] =
                        dest->second.rfind(path + "/", 0) == 0 ? dest->second.substr(path.size() + 1) : dest->second;
            }
        });
        if (auto valid = ValidateUI(m_Data); std::holds_alternative<AssetError>(valid))
        {
            m_Status = std::get<AssetError>(valid).Message;
            m_Data   = std::move(before);
            return false;
        }
        Changed();
        TrackEdits(true);
        return true;
    }

    void UIDesignerPanel::DrawToolbarExtras()
    {
        // After the editor's Save, Revert, Undo, Redo and Find: the preview resolution, snapping, the background, the
        // preview state and the status line (none of them is an edit of the asset).
        ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical);
        ImGui::SameLine(0.0f, EditorTheme::Px(12.0f));
        char current[48];
        std::snprintf(current, sizeof(current), "%.0f x %.0f", m_Resolution.x, m_Resolution.y);
        ImGui::SetNextItemWidth(EditorTheme::Px(150.0f));
        if (ImGui::BeginCombo("##resolution", current))
        {
            if (ImGui::Selectable("Reference resolution"))
                SetResolution(m_Data.ReferenceResolution);
            for (const auto& r : Resolutions)
                if (ImGui::Selectable(r.Name, m_Resolution == glm::vec2(r.Width, r.Height)))
                    SetResolution({r.Width, r.Height});
            int size[] = {int(m_Resolution.x), int(m_Resolution.y)};
            ImGui::SetNextItemWidth(EditorTheme::Px(164));
            if (ImGui::InputInt2("Custom", size, ImGuiInputTextFlags_EnterReturnsTrue))
            {
                if (size[0] > 0 && size[1] > 0)
                    SetResolution({float(size[0]), float(size[1])});
                else
                    m_Status = "Width and height must be positive.";
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Preview resolution (the asset's layout adapts to it)");
        ImGui::SameLine();
        ImGui::Checkbox(ICON_FA_MAGNET, &m_Snap);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Snap to widgets and pixels. Hold Ctrl to invert.");
        ImGui::SameLine();
        if (ImGui::Button("Align"))
            ImGui::OpenPopup("Alignment");
        if (ImGui::BeginPopup("Alignment"))
        {
            DrawAlign();
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical);
        ImGui::SameLine();
        DrawBackgroundChoice();
        ImGui::SameLine();
        DrawStateChoice();
        ImGui::SameLine();
        if (ImGui::Button(m_GamepadPreview ? "Gamepad" : "Keyboard"))
            m_GamepadPreview = !m_GamepadPreview;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Switch prompt pictures for this preview");
        ImGui::SameLine();
        if (ImGui::Button("Safe area"))
            ImGui::OpenPopup("Safe area preview");
        if (ImGui::BeginPopup("Safe area preview"))
        {
            if (PropertyGrid::BeginGroup("Preview"))
            {
                PropertyGrid::Checkbox("Show safe area", m_SafePreview);
                const char* sides[] = {"Left", "Top", "Right", "Bottom"};
                for (int axis = 0; axis < 4; ++axis)
                {
                    ImGui::PushID(axis);
                    if (PropertyGrid::Row(sides[axis]))
                        if (ImGui::DragFloat("##inset",
                                             &m_SafeInsets[axis],
                                             1,
                                             0,
                                             m_Resolution[axis % 2],
                                             "%.0f",
                                             ImGuiSliderFlags_AlwaysClamp))
                            m_SafePreview = true;
                    ImGui::PopID();
                }
                PropertyGrid::EndGroup();
            }
            ImGui::EndPopup();
        }
        UpdateSavedStatus(m_Service, m_LastExport.empty() ? m_File : m_LastExport, m_Status);
        if (!m_Status.empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", m_Status.c_str());
        }
        if (!m_LayoutError.empty())
        {
            ImGui::SameLine();
            ImGui::TextColored(EditorTheme::Colors().Warning, ICON_FA_TRIANGLE_EXCLAMATION "  %s", m_LayoutError.c_str());
        }
    }

    void UIDesignerPanel::DrawBackgroundChoice()
    {
        const char* names[] {"Scene", "Grid", "Color"};
        const auto  shown = Background();
        ImGui::SetNextItemWidth(EditorTheme::Px(110.0f));
        if (ImGui::BeginCombo("##background", names[int(shown)]))
        {
            for (int i = 0; i < 3; ++i)
            {
                const auto choice = Backdrop(i);
                // Scene stays chosen while it cannot show; the canvas shows the grid meanwhile.
                if (ImGui::Selectable(names[i], m_Background == choice))
                    m_Background = choice;
                if (choice == Backdrop::Scene && ImGui::IsItemHovered() && !m_BackgroundNote.empty())
                    ImGui::SetTooltip("%s", m_BackgroundNote.c_str());
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s",
                              m_BackgroundNote.empty() ?
                                  "Canvas background: the open scene from its main camera, a grid or a colour" :
                                  m_BackgroundNote.c_str());
        if (shown == Backdrop::Color)
        {
            ImGui::SameLine();
            ImGui::ColorEdit4("##backgroundColor",
                              &m_BackgroundColor.x,
                              ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel |
                                  ImGuiColorEditFlags_NoAlpha);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Background colour (not saved in the asset)");
        }
    }

    void UIDesignerPanel::DrawStateChoice()
    {
        const char* names[] {"Normal", "Hovered", "Pressed", "Disabled", "Selected"};
        const bool  states = SelectionHasStates();
        ImGui::SetNextItemWidth(EditorTheme::Px(100));
        ImGui::BeginDisabled(!states);
        if (ImGui::BeginCombo("##state", states && m_PreviewState ? names[int(*m_PreviewState)] : "Auto"))
        {
            if (ImGui::Selectable("Auto", !m_PreviewState))
                AutoPreview();
            for (int i : {0, 1, 2, 4, 3})
                if (ImGui::Selectable(names[i], m_PreviewState == UIVisualState(i)))
                    SetPreviewState(UIVisualState(i));
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip(states ? "Show the selected widget in this state (preview only, not saved)" :
                                       "Select an interactive widget to preview its states");
    }

    void UIDesignerPanel::DrawPalette()
    {
        ImGui::TextDisabled("Add (inside the selection)");
        const UIWidgetType types[] {UIWidgetType::Panel,
                                    UIWidgetType::BackgroundBlur,
                                    UIWidgetType::Image,
                                    UIWidgetType::Text,
                                    UIWidgetType::Button,
                                    UIWidgetType::Toggle,
                                    UIWidgetType::Slider,
                                    UIWidgetType::ScrollView,
                                    UIWidgetType::ListView,
                                    UIWidgetType::Dropdown,
                                    UIWidgetType::ProgressBar,
                                    UIWidgetType::Tabs,
                                    UIWidgetType::InputField,
                                    UIWidgetType::UIInstance};
        const float        available = ImGui::GetContentRegionAvail().x;
        const float        gap       = ImGui::GetStyle().ItemSpacing.x;
        const float        longest =
            ImGui::CalcTextSize(ICON_FA_LAYER_GROUP "  Background Blur").x + ImGui::GetStyle().FramePadding.x * 2;
        const size_t columns = available >= longest * 3 + gap * 2 ? 3 : 2;
        const float  width   = (available - gap * (columns - 1)) / columns;
        for (size_t i = 0; i < std::size(types); ++i)
        {
            if (i % columns)
                ImGui::SameLine();
            const auto name = types[i] == UIWidgetType::BackgroundBlur && width < longest ? "Blur" : TypeName(types[i]);
            const std::string label = std::string(TypeIcon(types[i])) + "  " + name + "##add" + std::to_string(i);
            if (ImGui::Button(label.c_str(), {width, ImGui::GetFrameHeight() * 1.3f}))
                AddWidget(types[i]);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", TypeName(types[i]));
        }
        bool heading = false;
        for (const auto& choice : m_Choices)
            if (choice.Type == AssetType::UI && choice.Imported && choice.ID.IsValid() && choice.SourcePath != m_File)
            {
                if (!heading)
                    ImGui::SeparatorText("Reusable UI");
                heading = true;
                ImGui::PushID(choice.ID.ToString().c_str());
                if (ImGui::Selectable(AssetChoiceImport::Get().Label(choice).c_str()))
                {
                    m_Placing = choice.ID;
                    AddWidget(UIWidgetType::UIInstance);
                    m_Placing = {};
                }
                ImGui::PopID();
            }
    }

    void UIDesignerPanel::DrawTree(std::vector<UIWidget>& widgets)
    {
        for (auto& w : widgets)
        {
            ImGui::PushID(reinterpret_cast<const void*>(uintptr_t(w.ID)));
            ImGuiTreeNodeFlags flags =
                ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_DefaultOpen;
            if (w.Children.empty())
                flags |= ImGuiTreeNodeFlags_Leaf;
            m_Rows.push_back(w.ID);
            if (IsSelected(w.ID))
                flags |= ImGuiTreeNodeFlags_Selected;
            const std::string label = std::string(TypeIcon(w.Type)) + "  " + w.Name;
            if (!w.Visible)
                ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().TextOff);
            if (CaptureControls::Items && !(flags & ImGuiTreeNodeFlags_Leaf))
                CaptureControls::Record(label.c_str(), ImGui::GetID("##node"));
            const bool open = ImGui::TreeNodeEx("##node", flags, "%s", label.c_str());
            if (!w.Visible)
                ImGui::PopStyleColor();
            if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
                m_RowClick = w.ID;
            if ((!IsSelected(w.ID) || SelectionCount() == 1) && ImGui::BeginDragDropSource())
            {
                ImGui::SetDragDropPayload("ui_widget", &w.ID, sizeof(w.ID));
                ImGui::TextUnformatted(label.c_str());
                ImGui::EndDragDropSource();
            }
            if (ImGui::BeginDragDropTarget())
            {
                // Dropped widgets become children of this one (never of their own descendants), after the tree.
                if (const auto* payload = ImGui::AcceptDragDropPayload("ui_widget"))
                    m_Drop = std::make_pair(*static_cast<const uint64_t*>(payload->Data), w.ID);
                ImGui::EndDragDropTarget();
            }
            if (ImGui::BeginPopupContextItem("##menu"))
            {
                if (!IsSelected(w.ID))
                    Select(w.ID);
                CommandMenu();
                ImGui::EndPopup();
            }
            if (open)
            {
                DrawTree(w.Children);
                ImGui::TreePop();
            }
            ImGui::PopID();
            if (m_AfterTree)
                break;
        }
    }

    void UIDesignerPanel::Reorder(int direction)
    {
        if (SelectionCount() != 1)
            return;
        std::vector<UIWidget>* siblings = nullptr;
        if (auto* w = Find(m_Selected, &siblings))
        {
            const auto index = w - siblings->data(), to = index + direction;
            if (to >= 0 && size_t(to) < siblings->size())
            {
                TrackEdits(true);
                std::swap((*siblings)[size_t(index)], (*siblings)[size_t(to)]);
                Changed();
                TrackEdits(true);
            }
        }
    }

    void UIDesignerPanel::SetRenderer(std::shared_ptr<Renderer> renderer, std::shared_ptr<RenderAssetCache> assets)
    {
        // The preview is made when the canvas first draws: a document never shown holds nothing.
        m_PreviewImage = {};
        m_Preview.reset();
        m_Renderer      = std::move(renderer);
        m_PreviewAssets = std::move(assets);
    }

    void UIDesignerPanel::ClearSceneBackdrop()
    {
        m_Scene->Image = {};
        m_Scene->Shown.reset();
        // The preview keeps its last background; the next one made holds nothing of the old scene.
        m_PreviewImage = {};
        m_Preview.reset();
    }

    void UIDesignerPanel::SetResolvers(UIAssetResolver ui, UIInstance::FontResolver fonts, UIStyleResolver styles)
    {
        m_StyleResolver = std::move(styles);
        m_UIResolver   = std::move(ui);
        m_FontResolver = std::move(fonts);
        m_LayoutDirty  = true;
    }

    void UIDesignerPanel::SetScene(SceneSource scene, SceneRenderer render, SceneVersion version)
    {
        m_Scene->Source  = std::move(scene);
        m_Scene->Render  = std::move(render);
        m_Scene->Version = std::move(version);
        m_Scene->Image   = {};
        m_Scene->Shown.reset();
    }

    UIDesignerPanel::Backdrop UIDesignerPanel::Background()
    {
        m_BackgroundNote.clear();
        if (m_Background != Backdrop::Scene)
            return m_Background;
        const auto scene = m_Scene->Source ? m_Scene->Source() : nullptr;
        if (!scene || !m_Scene->Render)
            m_BackgroundNote = "No scene is open, so the canvas shows the grid.";
        else if (!scene->GetCameraEntity())
            m_BackgroundNote = "The open scene has no main camera (a camera marked Primary), so the canvas shows the grid.";
        return m_BackgroundNote.empty() ? Backdrop::Scene : Backdrop::Grid;
    }

    bool UIDesignerPanel::SelectionHasStates()
    {
        const UIWidget* w = Find(m_Selected);
        return w && (UIInteractive(w->Type) || UIProperty<bool>(*w, "Interactable", false));
    }

    ImVec2 UIDesignerPanel::ToScreen(glm::vec2 canvas) const
    {
        return {m_Canvas.Origin.x + canvas.x * m_Canvas.Zoom, m_Canvas.Origin.y + canvas.y * m_Canvas.Zoom};
    }

    std::optional<glm::vec4> UIDesignerPanel::ScreenRect(uint64_t id)
    {
        const auto* w = RuntimeOf(id);
        if (!w)
            return std::nullopt;
        const ImVec2 a = ToScreen({w->Bounds.x, w->Bounds.y}), b = ToScreen({w->Bounds.z, w->Bounds.w});
        return glm::vec4(a.x, a.y, b.x, b.y);
    }

    void UIDesignerPanel::UpdatePreview(float zoom)
    {
        if (!m_Renderer || !m_Layout)
        {
            m_PreviewImage = {};
            return;
        }
        if (!m_Preview)
            m_Preview = std::make_unique<UIPreviewRenderer>(m_Renderer, m_PreviewAssets);
        // Render at display density so the shader derivatives measure a displayed pixel at every zoom.
        const ImVec2 dpi = ImGui::GetIO().DisplayFramebufferScale;
        glm::vec2 pixels = m_Resolution * zoom * glm::vec2(dpi.x > 0 ? dpi.x : 1.f, dpi.y > 0 ? dpi.y : 1.f);
        // At most 4096 pixels a side, keeping the aspect (as the preview does), for the scene image too.
        pixels = glm::max(glm::round(pixels * std::min(1.0f, MaxPreviewSide / std::max(pixels.x, pixels.y))),
                          glm::vec2(1));
        UIPreviewOptions options;
        options.Time = CaptureControls::PreviewTime();
        options.Size = glm::uvec2(pixels);
        options.LayoutSize = glm::uvec2(m_Resolution);
        switch (Background())
        {
            case Backdrop::Scene: {
                // One image for the documents sharing the backdrop: another document's size renders it again.
                SceneBackdrop&  shared  = *m_Scene;
                const auto      scene   = shared.Source();
                const uint64_t version = shared.Version ? shared.Version() : 0;
                const uint64_t changes = scene->GetRenderWorld().GetChangeCount();
                const double   now     = ImGui::GetTime();
                const bool     other   = shared.Shown.lock() != scene || shared.Size != options.Size;
                const bool     edited  = version != shared.VersionShown || changes != shared.ChangesShown ||
                                    !shared.Image.Complete;
                if (other || (edited && now - shared.RenderedAt >= SceneRefreshSeconds))
                {
                    shared.Image        = shared.Render(scene, options.Size);
                    shared.Shown        = scene;
                    shared.Size         = options.Size;
                    shared.VersionShown = version;
                    shared.ChangesShown = changes;
                    shared.RenderedAt   = now;
                    ++shared.Revision;
                }
                options.Background = UIPreviewBackground::Texture {shared.Image.Texture, shared.Revision};
                break;
            }
            case Backdrop::Grid:
                options.Background = UIPreviewBackground::Grid {};
                break;
            case Backdrop::Color:
                options.Background = UIPreviewBackground::Color {m_BackgroundColor};
                break;
        }
        if (m_PreviewState && SelectionHasStates())
            if (const auto* w = RuntimeOf(m_Selected))
                options.StateOverride = UIStateOverride {w->Path, *m_PreviewState};
        const auto* selected = RuntimeOf(m_Selected);
        m_Layout->PreviewPopup(
            m_ShowPopup && selected && selected->Data.Type == UIWidgetType::Dropdown ? selected->Path : "");
        m_Layout->PreviewTooltip(m_ShowTip && selected ? selected->Path : "",
                                 selected ? glm::vec2(selected->Bounds.x, selected->Bounds.w) : glm::vec2(0));
        m_Layout->SetGamepadPrompts(m_GamepadPreview);
        const auto result = m_Preview->Render(m_Layout, options);
        m_PreviewImage    = result.Texture;
        m_PreviewSize     = result.Size;
        m_PreviewComplete = result.Complete;
    }

    void UIDesignerPanel::DrawCanvas()
    {
        const auto&    p     = EditorTheme::Colors();
        const ImGuiIO& io    = ImGui::GetIO();
        auto*          draw  = ImGui::GetWindowDrawList();
        const ImVec2   avail = ImGui::GetContentRegionAvail(), start = ImGui::GetCursorScreenPos();
        const float    zoom = std::max(1.f / std::max(m_Resolution.x, m_Resolution.y),
                                       std::min((avail.x - 24) / m_Resolution.x, (avail.y - 24) / m_Resolution.y));
        const ImVec2 origin {start.x + (avail.x - m_Resolution.x * zoom) * 0.5f,
                             start.y + (avail.y - m_Resolution.y * zoom) * 0.5f};
        m_Canvas         = {origin, zoom, avail};
        const ImVec2 end = ToScreen(m_Resolution);
        draw->AddRectFilled(origin, end, Color(p.Inset));
        Layout();

        ImGui::SetCursorScreenPos(start);
        ImGui::InvisibleButton("##surface", {std::max(avail.x, 1.0f), std::max(avail.y, 1.0f)});
        const bool      hovered = ImGui::IsItemHovered();
        const glm::vec2 mouse {(io.MousePos.x - origin.x) / zoom, (io.MousePos.y - origin.y) / zoom};
        m_Hovered            = hovered && m_Drag == Drag::None ? Pick(mouse) : 0;
        if (ImGui::BeginDragDropTarget())
        {
            if (auto* widget = Find(Pick(mouse)); widget && widget->Type != UIWidgetType::Text &&
                                                  widget->Type != UIWidgetType::UIInstance &&
                                                  widget->Type != UIWidgetType::BackgroundBlur)
            {
                if (const auto* payload = ImGui::AcceptDragDropPayload("sprite_asset"))
                {
                    Select(widget->ID);
                    SetPicture(*widget,
                               std::string(static_cast<const char*>(payload->Data), size_t(payload->DataSize)));
                    Changed();
                }
            }
            ImGui::EndDragDropTarget();
        }
        const auto* selected = RuntimeOf(m_Selected);
        const float handle   = EditorTheme::Px(4.0f);
        ImVec2      corner {};
        if (selected && !selected->Driven)
            corner = ToScreen(glm::vec2(selected->Transform * glm::vec4(selected->Size, 0, 1)));
        const bool overCorner = SelectionCount() == 1 && selected && !selected->Driven &&
                                std::abs(io.MousePos.x - corner.x) <= handle * 2 &&
                                std::abs(io.MousePos.y - corner.y) <= handle * 2;
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            m_Pressed = 0;
            if (io.KeyCtrl && m_Hovered)
                Select(m_Hovered, true);
            else if (overCorner)
                BeginDrag(mouse, true);
            else if (m_Hovered)
            {
                if (!IsSelected(m_Hovered))
                    Select(m_Hovered);
                m_Pressed = m_Hovered;
                BeginDrag(mouse);
            }
            else
                m_Marquee = mouse;
        }
        if (m_Marquee)
        {
            if (ImGui::IsKeyPressed(ImGuiKey_Escape))
                m_Marquee.reset();
            else if (!ImGui::IsMouseDown(0))
            {
                SelectBox(*m_Marquee, mouse, io.KeyCtrl);
                m_Marquee.reset();
            }
        }
        if (m_Pressed && !ImGui::IsMouseDown(0))
        {
            if (!ImGui::IsMouseDragPastThreshold(0))
                Select(m_Pressed);
            m_Pressed = 0;
        }
        if (overCorner || m_Drag == Drag::Resize)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
        if (m_Drag != Drag::None)
        {
            if (ImGui::IsKeyPressed(ImGuiKey_Escape))
                FinishDrag(true);
            else if (!ImGui::IsMouseDown(0))
                FinishDrag();
            else if (ImGui::IsMouseDragging(0) && !(io.KeyCtrl && ImGui::IsKeyDown(ImGuiKey_S)))
                DragTo(mouse, zoom, m_Snap != io.KeyCtrl, EditorTheme::Px(1));
        }
        HandleClipboardKeys();
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        {
            if (!IsSelected(m_Hovered))
                Select(m_Hovered);
            ImGui::OpenPopup("Canvas commands");
        }
        if (ImGui::BeginPopup("Canvas commands"))
        {
            CommandMenu();
            ImGui::EndPopup();
        }
        if (auto command = std::exchange(m_AfterTree, {}))
            command();
        DrawReusableDialog();
        // The image after this frame's edits, so it and the outlines show the same layout; none while the OS window
        // the canvas is in is minimized (the last image stays for when it is shown again).
        Layout();
        const ImGuiViewport* viewport = ImGui::GetWindowViewport();
        if (!viewport || !(viewport->Flags & ImGuiViewportFlags_IsMinimized))
            UpdatePreview(zoom);
        // Stored bottom row first, as the game view's image.
        if (m_PreviewImage)
            draw->AddImage(static_cast<ImTextureID>(m_Renderer->GetDevice()->GetImGuiTextureID(m_PreviewImage)),
                           origin,
                           end,
                           {0, 1},
                           {1, 0});
        draw->AddRect(origin, end, Color(p.TextDim, 0.6f));
        if (m_SafePreview)
        {
            const auto safe = UISafeBounds(m_Resolution, m_SafeInsets);
            draw->AddRect(ToScreen({safe.x, safe.y}), ToScreen({safe.z, safe.w}), Color(p.Accent), 0, 0, 2.0f);
        }
        // Hover and selection outlines, the resize handle, the pivot and the anchors.
        if (m_Marquee)
            draw->AddRect(
                ToScreen(glm::min(mouse, *m_Marquee)), ToScreen(glm::max(mouse, *m_Marquee)), Color(p.Accent));
        for (auto id : m_Selection)
            if (id != m_Selected)
                if (const auto* item = RuntimeOf(id))
                {
                    auto point = [&](glm::vec2 at) {
                        return ToScreen(glm::vec2(item->Transform * glm::vec4(at, 0, 1)));
                    };
                    draw->AddQuad(point({0, 0}),
                                  point({item->Size.x, 0}),
                                  point(item->Size),
                                  point({0, item->Size.y}),
                                  Color(p.Accent),
                                  1.5f);
                }
        if (const auto hover = ScreenRect(m_Hovered); hover && m_Hovered != m_Selected)
            draw->AddRect({hover->x, hover->y}, {hover->z, hover->w}, Color(p.Accent, 0.5f));
        if (const auto* sel = RuntimeOf(m_Selected))
        {
            auto screen = [&](glm::vec2 point) { return ToScreen(glm::vec2(sel->Transform * glm::vec4(point, 0, 1))); };
            const auto a = screen({0, 0}), b = screen(sel->Size);
            const auto x = screen({sel->Size.x, 0}), y = screen({0, sel->Size.y});
            draw->AddQuad(a, x, b, y, Color(p.Accent), 2);
            if (SelectionCount() == 1 && !sel->Driven)
                for (ImVec2 c : {a, x, y, b})
                    draw->AddRectFilled({c.x - handle, c.y - handle},
                                        {c.x + handle, c.y + handle},
                                        Color(c.x == b.x && c.y == b.y ? p.Accent : p.Text));
            if (SelectionCount() == 1 && sel->Interactable && !m_ShowTip && !m_ShowPopup)
            {
                ViewUI view;
                view.Instance = m_Layout;
                auto choices  = UINavigation::Collect({&view}, m_Resolution, glm::mat4(1));
                for (auto& item : choices)
                {
                    if (item.Widget != sel)
                        continue;
                    for (auto axis : {glm::vec2(0, -1), glm::vec2(0, 1), glm::vec2(-1, 0), glm::vec2(1, 0)})
                    {
                        auto dest = UINavigation::Destination(choices, *sel, item.Center, axis);
                        if (!dest)
                            continue;
                        auto from = ToScreen(item.Center);
                        auto to   = ToScreen(dest->Center);
                        draw->AddLine(from, to, Color(p.Accent), 2);
                        draw->AddCircleFilled(to, 4, Color(p.Accent));
                        draw->AddText({from.x + axis.x * 20, from.y + axis.y * 20},
                                      Color(p.Text),
                                      axis.y < 0 ? "U" :
                                      axis.y > 0 ? "D" :
                                      axis.x < 0 ? "L" :
                                                   "R");
                    }
                }
            }
            const auto&  r = sel->Data.Rect;
            const ImVec2 pivot = screen(r.Pivot * sel->Size);
            draw->AddCircle(pivot, handle * 1.2f, Color(p.Warning), 0, 2.0f);
            UIWidget* parent = nullptr;
            Find(m_Selected, nullptr, &parent);
            const auto* owner = parent ? RuntimeOf(parent->ID) : nullptr;
            for (glm::vec2 anchor : {r.AnchorsMin,
                                     r.AnchorsMax,
                                     glm::vec2(r.AnchorsMin.x, r.AnchorsMax.y),
                                     glm::vec2(r.AnchorsMax.x, r.AnchorsMin.y)})
            {
                const auto point =
                    owner ? glm::vec2(owner->Transform * glm::vec4(owner->Size * anchor, 0, 1)) : m_Resolution * anchor;
                const ImVec2 at = ToScreen(point);
                draw->AddTriangleFilled({at.x, at.y},
                                        {at.x - handle, at.y - handle * 2},
                                        {at.x + handle, at.y - handle * 2},
                                        Color(p.Success));
            }
        }
        for (const auto& g : m_Guides)
            if (g != glm::vec4(0))
                draw->AddLine(ToScreen({g.x, g.y}),
                              ToScreen({g.z, g.w}),
                              Color(p.Danger),
                              1.0f);
        draw->AddText({start.x + 6, start.y + 4},
                      Color(p.TextDim),
                      (std::to_string(int(m_Resolution.x)) + " x " + std::to_string(int(m_Resolution.y)) + "  " +
                       std::to_string(int(std::lround(zoom * 100))) + "%")
                          .c_str());
    }

    void UIDesignerPanel::DrawAnchorPresets()
    {
        // Rows: top, middle, bottom, stretch; columns: left, centre, right, stretch.
        if (!PropertyGrid::Row("Anchors"))
            return;
        const float     cell = ImGui::GetFrameHeight() * 1.1f;
        const glm::vec2 values[] {{0, 0}, {.5f, .5f}, {1, 1}, {0, 1}};
        UIWidget*       w     = Find(m_Selected);
        const ImVec2    start = ImGui::GetCursorScreenPos(); // Every row starts in the value column.
        for (int row = 0; row < 4; ++row)
        {
            ImGui::SetCursorScreenPos({start.x, start.y + row * (cell + 2)});
            for (int col = 0; col < 4; ++col)
            {
                if (col)
                    ImGui::SameLine(0, 2);
                const glm::vec2 anchorMin {values[col].x, values[row].x}, anchorMax {values[col].y, values[row].y};
                const bool      current = w && w->Rect.AnchorsMin == anchorMin && w->Rect.AnchorsMax == anchorMax;
                ImGui::PushID(row * 4 + col);
                const ImVec2 at = ImGui::GetCursorScreenPos();
                if (ImGui::Selectable("##preset", current, 0, {cell, cell}))
                    SetAnchors(anchorMin, anchorMax);
                // A small box showing where the anchors sit (a bar for stretched axes).
                auto*        draw = ImGui::GetWindowDrawList();
                const float  pad = cell * 0.2f, size = cell - 2 * pad;
                const ImVec2 lo {at.x + pad + size * anchorMin.x, at.y + pad + size * anchorMin.y};
                const ImVec2 hi {at.x + pad + size * anchorMax.x, at.y + pad + size * anchorMax.y};
                draw->AddRect({at.x + pad, at.y + pad},
                              {at.x + pad + size, at.y + pad + size},
                              Color(EditorTheme::Colors().TextDim, 0.6f));
                draw->AddRectFilled({lo.x - 2, lo.y - 2}, {hi.x + 2, hi.y + 2}, Color(EditorTheme::Colors().Accent));
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Anchor min (%.1f, %.1f), max (%.1f, %.1f); the widget stays where it is",
                                      anchorMin.x,
                                      anchorMin.y,
                                      anchorMax.x,
                                      anchorMax.y);
                ImGui::PopID();
            }
        }
    }

    bool UIDesignerPanel::AssetCombo(const char* label, AssetType type, std::string& value, bool reset)
    {
        const bool modified = reset && !value.empty();
        if (!PropertyGrid::Row(label, nullptr, modified))
            return false;
        const AssetID id      = AssetID::FromString(value);
        std::string   current = value.empty() ? "(none)" : value;
        for (const auto& choice : m_Choices)
            if (id.IsValid() && choice.ID == id)
                current = AssetChoiceImport::Get().Label(choice);
        bool changed = false;
        ImGui::PushID(label);
        if (ImGui::BeginCombo("##asset", current.c_str(), ImGuiComboFlags_HeightLarge))
        {
            Picker::Filter();
            if (Picker::None("(none)", value.empty()))
                value.clear(), changed = true;
            for (const auto& choice : m_Choices)
                if ((choice.Type == type || (type == AssetType::Texture && choice.Type == AssetType::Sprite)) &&
                    Picker::Matches(choice.Name) && AssetChoiceRow(choice, choice.ID == id))
                    value = choice.ID.ToString(), changed = true;
            ImGui::EndCombo();
        }
        if (type == AssetType::Texture && ImGui::BeginDragDropTarget())
        {
            if (auto* payload = ImGui::AcceptDragDropPayload("sprite_asset"))
            {
                value.assign(static_cast<const char*>(payload->Data), size_t(payload->DataSize));
                changed = true;
            }
            ImGui::EndDragDropTarget();
        }
        if (SelectionCount() == 1 && type == AssetType::UIStyle && std::string_view(label) == "Style" &&
            ImGui::BeginPopupContextItem("##styleMenu"))
        {
            if (ImGui::MenuItem("Create style from widget", nullptr, false, m_Service && !m_File.empty()))
                CreateStyleFromWidget();
            ImGui::EndPopup();
        }
        if (modified && PropertyGrid::RowReset(true))
            value.clear(), changed = true;
        ImGui::PopID();
        return changed;
    }

    void UIDesignerPanel::CreateStyleFromWidget()
    {
        auto* widget = Find(m_Selected);
        if (!widget || !m_Service || m_File.empty())
            return;
        TrackEdits();
        const auto& props = std::as_const(widget->Properties);
        YAML::Node source;
        source["WidgetTypes"].push_back(UITypeName(widget->Type));
        source["States"] = props["States"] ? YAML::Clone(props["States"]) : YAML::Node(YAML::NodeType::Map);
        YAML::Node triggers(YAML::NodeType::Map);
        for (auto entry : source["States"])
            if (const YAML::Node animation = std::as_const(entry.second)["Animation"])
            {
                triggers[entry.first.Scalar()]["Animation"] = YAML::Clone(animation);
                entry.second.remove("Animation");
            }
        for (const auto& key : UIStyleKeys())
            if (props[key] && !source["States"]["Normal"][key])
                source["States"]["Normal"][widget->Type == UIWidgetType::Text && key == "Color" ? "TextColor" : key] =
                    YAML::Clone(props[key]);
        auto encoded = SerializeUIStyle(source);
        if (auto error = std::get_if<AssetError>(&encoded))
        {
            m_Status = error->Message;
            return;
        }
        const auto base = m_File.stem().u8string() + UITypeName(widget->Type);
        auto file = m_File.parent_path() / std::filesystem::u8path(base + ".kuistyle");
        for (int suffix = 2; std::filesystem::exists(file); ++suffix)
            file = m_File.parent_path() / std::filesystem::u8path(base + std::to_string(suffix) + ".kuistyle");
        if (auto error = WriteEditorSource(file, std::get<std::string>(encoded), false))
        {
            m_Status = error->Message;
            return;
        }
        auto lookup = FindSource(*m_Service, file);
        if (auto error = std::get_if<AssetError>(&lookup))
        {
            m_Status = error->Message;
            return;
        }
        auto& metadata = std::get<SourceAssetMetadata>(lookup);
        auto ids = AllocateLocalIDs(metadata.LocalIDs, {UIStyleImporter::RootObjectKey});
        if (auto error = std::get_if<AssetError>(&ids))
        {
            m_Status = error->Message;
            return;
        }
        auto build = StartSavedSource(*m_Service, file);
        if (auto error = std::get_if<AssetError>(&build))
        {
            m_Status = error->Message;
            return;
        }
        AssetID id(metadata.sourceAssetID, std::get<LocalIDMap>(ids).at(UIStyleImporter::RootObjectKey));
        for (const auto& key : UIStyleKeys())
            widget->Properties.remove(key);
        widget->Properties.remove("States");
        if (triggers.size())
            widget->Properties["States"] = triggers;
        widget->Properties["Style"] = id.ToString();
        Changed();
        TrackEdits();
    }

    void UIDesignerPanel::SetControlProperty(const char* key, const YAML::Node& value, const char* state)
    {
        auto* widget = Find(m_Selected);
        if (!widget)
            return;
        auto& props = widget->Properties;
        const std::string name(key);
        const bool        clear = value.IsNull() || (name != "Material" && value.IsScalar() &&
                                              value.as<std::string>() == (name == "Direction" ? "LeftToRight" : ""));
        auto block = state ? props["States"][state] : props;
        if (clear)
        {
            block.remove(key);
            if (state && !block.size())
            {
                props["States"].remove(state);
                if (!props["States"].size())
                    props.remove("States");
            }
        }
        else
            block[key] = value;
        Changed();
    }

    void UIDesignerPanel::DrawProperties(UIWidget& w)
    {
        // The name of a row is the name of the property. A row resets to `fallback`, which is what the property is while
        // it is not set.
        bool       changed = false;
        auto&      props   = w.Properties;
        const auto defaults = ProjectUIStyles();
        UIWidget* owner = &w;
        if (w.Type == UIWidgetType::Text && UIProperty<std::string>(w, "Style", "").empty())
        {
            UIWidget* parent = nullptr;
            Find(w.ID, nullptr, &parent);
            while (parent && parent->Type != UIWidgetType::UIInstance)
            {
                if (UIInteractive(parent->Type) && parent->Type != UIWidgetType::ScrollView)
                {
                    if (!UIProperty<std::string>(*parent, "Style", "").empty() || defaults->Widgets.count(parent->Type))
                        owner = parent;
                    break;
                }
                Find(parent->ID, nullptr, &parent);
            }
        }
        const auto    project   = defaults->Widgets.find(owner->Type);
        const AssetID styleID = AssetID::FromString(UIProperty<std::string>(*owner, "Style", ""));
        const AssetID projectID = project == defaults->Widgets.end() ? AssetID() : project->second;
        const auto styleFor = [&](AssetID id) -> Ref<const UIStyle> {
            if (!id.IsValid())
                return {};
            auto edit = EditedUIStyle(id);
            return edit || !m_StyleResolver ? edit : m_StyleResolver(id);
        };
        const auto style = styleFor(styleID), projectStyle = styleFor(projectID);
        const YAML::Node authored = props;
        const auto styledRow = [&](const char* name, const char* label, const char* state, const YAML::Node& fallback) {
            if (!style && !projectStyle && std::string(name) != "Material")
                return false;
            const std::string key = w.Type == UIWidgetType::Text && std::string(name) == "Color" ? "TextColor" : name;
            if ((owner != &w && !UITextKey(key)) ||
                std::find(UIStyleKeys().begin(), UIStyleKeys().end(), key) == UIStyleKeys().end())
                return false;
            const YAML::Node states = authored["States"];
            const YAML::Node block = !state ? authored : states ? states[state] : YAML::Node(YAML::NodeType::Undefined);
            const bool set = block && block[name];
            auto resolved = ResolveUIValue(authored, state ? state : "Normal", key, style.get(), projectStyle.get(), fallback, owner != &w);
            std::string origin;
            if (!set && (resolved.Origin == UIOrigin::Style || resolved.Origin == UIOrigin::StyleState ||
                         resolved.Origin == UIOrigin::Project))
            {
                const auto id = resolved.Origin == UIOrigin::Project ? projectID : styleID;
                std::string title = id.ToString();
                for (const auto& choice : m_Choices)
                    if (choice.ID == id)
                        title = std::filesystem::u8path(choice.Name).stem().u8string();
                origin = "from style " + title + ", " + (resolved.Origin == UIOrigin::StyleState ? state : "Normal");
            }
            if (key == "Material" && !set && origin.empty())
                origin = resolved.Origin == UIOrigin::Widget ? "from widget" : "engine default";
            const YAML::Node result = DrawUIStyleValue(key,
                                                       label,
                                                       set ? block[name] : resolved.Value,
                                                       set,
                                                       m_Choices,
                                                       origin.empty() ? nullptr : origin.c_str(),
                                                       m_PreviewAssets.get());
            if (result)
                SetControlProperty(name, result, state);
            return true;
        };
        const auto is      = [&](const char* name, const char* value, const char* fallback) {
            return UIProperty<std::string>(w, name, fallback) == value;
        };
        const auto number = [&](const char* name,
                                float       fallback,
                                float       speed,
                                float       lower,
                                float       upper,
                                const char* format = "%.2f",
                                const char* label  = nullptr) {
            if (!label)
                label = name;
            if (std::string(name) == "Opacity")
                KeyButton("Opacity", {UIProperty<float>(w, name, fallback), 0, 0, 0});
            if (styledRow(name, label, nullptr, YAML::Node(fallback)))
                return;
            float value = UIProperty<float>(w, name, fallback);
            if (PropertyGrid::Float(label, value, speed, lower, upper, format, &fallback))
                props[name] = value, changed = true;
        };
        // A number that comes from somewhere else (`from`) while it is not set.
        const auto automatic = [&](const char* name, float from, float speed, const char* format, const char* hint) {
            const bool set = props[name].IsDefined();
            if (!PropertyGrid::Row(name, hint, set))
                return;
            float value = UIProperty<float>(w, name, from);
            ImGui::PushID(name);
            if (ImGui::DragFloat("##value", &value, speed, 0, 1e5f, set ? format : "Automatic", ImGuiSliderFlags_AlwaysClamp))
                props[name] = value, changed = true;
            if (PropertyGrid::RowReset(set))
                props.remove(name), changed = true;
            ImGui::PopID();
        };
        const auto numbers = [&](const char* name,
                                 int         count,
                                 glm::vec4   fallback,
                                 float       speed,
                                 float       lower,
                                 float       upper,
                                 const char* format,
                                 const char* hint) {
            if (styledRow(name, name, nullptr, count == 2 ? UIEncode(glm::vec2(fallback)) : UIEncode(fallback)))
                return;
            glm::vec4  value = count == 2 ? glm::vec4(UIVec2(props[name], glm::vec2(fallback)), 0, 0) : UIVec4(props[name], fallback);
            const bool modified = count == 2 ? glm::vec2(value) != glm::vec2(fallback) : value != fallback;
            if (!PropertyGrid::Row(name, hint, modified))
                return;
            ImGui::PushID(name);
            bool edited = ImGui::DragScalarN("##value",
                                             ImGuiDataType_Float,
                                             &value.x,
                                             count,
                                             speed,
                                             &lower,
                                             &upper,
                                             format,
                                             ImGuiSliderFlags_AlwaysClamp);
            if (PropertyGrid::RowReset(modified))
                value = fallback, edited = true;
            ImGui::PopID();
            if (edited)
                props[name] = count == 2 ? UIEncode(glm::vec2(value)) : UIEncode(value), changed = true;
        };
        const auto integer = [&](const char* name, int fallback, int lower, int upper, const char* label = nullptr) {
            int value = UIProperty<int>(w, name, fallback);
            if (PropertyGrid::Int(label ? label : name, value, lower, upper, &fallback))
                props[name] = value, changed = true;
        };
        const auto flag = [&](const char* name, bool fallback, const char* label = nullptr) {
            if (!label)
                label = name;
            if (styledRow(name, label, nullptr, YAML::Node(fallback)))
                return;
            bool value = UIProperty<bool>(w, name, fallback);
            if (PropertyGrid::Checkbox(label, value, &fallback))
                props[name] = value, changed = true;
        };
        const auto text =
            [&](const char* name, const char* fallback = "", const char* hint = nullptr, const char* label = nullptr) {
                std::string value    = UIProperty<std::string>(w, name, fallback);
                const bool  modified = value != fallback;
                if (!PropertyGrid::Row(label ? label : name, hint, modified))
                    return;
                ImGui::PushID(name);
                bool edited = ImGui::InputText("##value", &value);
                if (PropertyGrid::RowReset(modified))
                    value = fallback, edited = true;
                ImGui::PopID();
                if (edited)
                    props[name] = value, changed = true;
            };
        // What the widget says: content, which has no default to go back to.
        const auto content = [&](bool multiline) {
            if (!PropertyGrid::Row("Text"))
                return;
            std::string value = UIProperty<std::string>(w, "Text", "");
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (multiline ? ImGui::InputTextMultiline("##Text", &value, {-FLT_MIN, ImGui::GetTextLineHeight() * 3.5f}) :
                            ImGui::InputText("##Text", &value))
                props["Text"] = value, changed = true;
            if (auto* state = ImGui::GetInputTextState(ImGui::GetID("##Text")); state && ImGui::IsItemActive())
            {
                m_TextWidget = w.ID;
                m_TextStart  = std::min(state->GetSelectionStart(), state->GetSelectionEnd());
                m_TextEnd    = std::max(state->GetSelectionStart(), state->GetSelectionEnd());
                if (!state->HasSelection())
                    m_TextStart = m_TextEnd = state->GetCursorPos();
            }
        };
        const auto color = [&](const char* name, glm::vec4 fallback, std::optional<glm::vec4> reset = {}) {
            if (SelectedAnimation() && (std::string(name) == "Color" || std::string(name) == "BackgroundColor" ||
                                        std::string(name) == "TextColor"))
            {
                auto       runtime = RuntimeOf(w.ID);
                const bool text    = std::string(name) == "TextColor";
                auto       value   = runtime && runtime->Styled ?
                                         (text || w.Type == UIWidgetType::Text ? runtime->TextTint : runtime->Tint) :
                                         UIVec4(std::as_const(props)[name], fallback);
                KeyButton(text ? "TextColor" : "Color", value);
            }
            if (styledRow(name, name, nullptr, UIEncode(fallback)))
                return;
            glm::vec4       value = UIVec4(props[name], fallback);
            const glm::vec4 back  = reset.value_or(fallback);
            if (PropertyGrid::Color4(name, value, &back))
                props[name] = UIEncode(value), changed = true;
        };
        const auto choice = [&](const char* name, std::initializer_list<const char*> options) {
            if (styledRow(name, name, nullptr, YAML::Node(*options.begin())))
                return;
            const auto               current = UIProperty<std::string>(w, name, *options.begin());
            std::vector<const char*> items(options);
            const int                fallback = 0;
            int                      index    = 0;
            for (int i = 0; i < int(items.size()); ++i)
                if (current == items[size_t(i)])
                    index = i;
            if (PropertyGrid::Combo(name, items.data(), int(items.size()), index, &fallback))
            {
                if (std::string(name) == "Direction")
                    SetControlProperty(name, YAML::Node(items[size_t(index)]));
                else
                    props[name] = std::string(items[size_t(index)]), changed = true;
            }
        };
        const auto asset = [&](const char* name, AssetType type, const char* label = nullptr) {
            std::string value = UIProperty<std::string>(w, name, "");
            if (styledRow(name, name, nullptr, YAML::Node("")))
                return;
            if (AssetCombo(label ? label : name, type, value, !value.empty()))
            {
                if (w.Type == UIWidgetType::UIInstance && type == AssetType::UI && std::as_const(props)["Overrides"])
                {
                    auto before = m_UIResolver ?
                                      m_UIResolver(AssetID::FromString(UIProperty<std::string>(w, "UI", ""))) :
                                      nullptr;
                    auto after  = m_UIResolver && !value.empty() ? m_UIResolver(AssetID::FromString(value)) : nullptr;
                    for (const auto& item : std::as_const(props)["Overrides"])
                    {
                        auto property = [&](const Ref<const UIAsset>& asset) {
                            if (asset)
                                for (const auto& entry : asset->GetData().Exposed)
                                    if (entry.Name == item.first.Scalar())
                                        return entry.Property;
                            return std::string();
                        };
                        const auto next = property(after);
                        if (next.empty() || property(before) != next)
                        {
                            m_Status = "Reset the incompatible override before changing UI: " + item.first.Scalar();
                            return;
                        }
                    }
                }
                if (std::string_view(name) == "Texture")
                    SetPicture(w, value);
                else if (value.empty())
                    props.remove(name);
                else
                    props[name] = value;
                changed = true;
            }
        };
        // One of the widgets of `list` by its path.
        const auto widget = [&](const char* key, const std::vector<std::string>& list, const char* fallback, const char* hint) {
            const auto current  = UIProperty<std::string>(w, key, fallback);
            const bool modified = current != fallback;
            if (!PropertyGrid::Row(key, hint, modified))
                return;
            const bool gone = !current.empty() && std::find(list.begin(), list.end(), current) == list.end();
            const char* emptyLabel = std::string_view(key).substr(0, 3) == "Nav" ? "Automatic" : "(none)";
            const auto  shown      = current.empty() ? std::string(emptyLabel) :
                                     gone            ? current + "  (no such widget)" :
                                                       current;
            ImGui::PushID(key);
            if (ImGui::BeginCombo("##part", shown.c_str(), ImGuiComboFlags_HeightLarge))
            {
                Picker::Filter();
                if (!*fallback && Picker::None(emptyLabel, current.empty()))
                    SetControlProperty(key, YAML::Node(""));
                for (const auto& path : list)
                    if (Picker::Matches(path) && Picker::Row(path.c_str(), path == current))
                        SetControlProperty(key, YAML::Node(path));
                ImGui::EndCombo();
            }
            if (PropertyGrid::RowReset(modified))
                SetControlProperty(key, YAML::Node(""));
            ImGui::PopID();
        };
        const auto part = [&](const char* key, const char* fallback = "") {
            std::vector<std::string> list;
            const auto               collect = [&](auto&& self, const UIWidget& parent, const std::string& prefix) -> void {
                for (const auto& child : parent.Children)
                {
                    list.push_back(prefix + child.Name);
                    self(self, child, list.back() + "/");
                }
            };
            collect(collect, w, "");
            widget(key, list, fallback, "A child of this widget");
        };
        const auto cursorRows = [&] {
            asset("CursorTexture", AssetType::Texture, "Cursor picture");
            const auto cursorID = AssetID::FromString(UIProperty<std::string>(w, "CursorTexture", ""));
            if (cursorID.IsValid())
            {
                auto hotspot = UIVec2(std::as_const(props)["CursorHotspot"]);
                if (PropertyGrid::Row("Hotspot", "Pixel from the top left", hotspot != glm::vec2(0)))
                {
                    bool edited =
                        ImGui::DragFloat2("##hotspot", &hotspot.x, 1, 0, 127, "%.0f", ImGuiSliderFlags_AlwaysClamp);
                    if (PropertyGrid::RowReset(hotspot != glm::vec2(0)))
                        hotspot = {}, edited = true;
                    if (edited)
                        props["CursorHotspot"] = UIEncode(glm::round(hotspot)), changed = true;
                }
                if (m_PreviewAssets)
                {
                    UICursors cursors;
                    auto      picture = cursors.Picture(m_PreviewAssets->GetAssetManager(), cursorID);
                    if (picture && (!*picture || !ValidCursor((*picture)->GetData(), hotspot)))
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Colors().Warning);
                        ImGui::TextWrapped(ICON_FA_TRIANGLE_EXCLAMATION
                                           " Use uncompressed RGBA8 up to 128 x 128 with the hotspot inside.");
                        ImGui::PopStyleColor();
                    }
                }
            }
        };
        // A picture or a plain colour; how the picture is laid out matters only with one.
        const auto picture = [&](const char* tint, glm::vec4 fallback, std::optional<glm::vec4> reset = {}) {
            color(tint, fallback, reset);
            asset("Texture", AssetType::Texture);
            if (w.Type == UIWidgetType::Image)
            {
                asset("GamepadTexture", AssetType::Texture, "Gamepad picture");
                asset("SpriteAnimation", AssetType::SpriteAnimation, "Sprite animation");
                if (!UIProperty<std::string>(w, "SpriteAnimation", "").empty())
                {
                    text("SpriteMovement", "", nullptr, "Animation");
                    number("SpriteSpeed", 1, .01f, 0, 0, "%.2f", "Speed");
                    flag("SpriteRandomStart", false, "Random start");
                    flag("SpriteUnscaled", false, "Unscaled time");
                    flag("SpritePlayOnStart", true, "Play on start");
                }
            }
            styledRow("Material", "Material", nullptr, YAML::Node(""));
            bool pictured = !UIProperty<std::string>(w, "Texture", "").empty();
            if (const auto states = std::as_const(props)["States"])
                for (const auto& state : states)
                    pictured |= state.second["Texture"].IsDefined();
            if (!pictured && !style && !projectStyle)
                return;
            choice("DrawMode", {"Simple", "Sliced", "Tiled"});
            if (style || projectStyle || is("DrawMode", "Sliced", "Simple"))
                flag("RepeatEdges", false, "Repeat edges");
            if (style || projectStyle || is("DrawMode", "Sliced", "Simple"))
                numbers("Borders", 4, glm::vec4(0), 0.5f, 0, 16384, "%.0f",
                        "Left, top, right and bottom edge in pixels of the picture; they keep their size");
            numbers("UVRect", 4, {0, 0, 1, 1}, 0.005f, -100, 100, "%.2f",
                    "The part of the picture that is shown: left, bottom, right, top (the whole picture is 0, 0, 1, 1)");
            flag("PreserveAspect", false);
        };
        const auto textStyle = [&]() {
            asset("Font", AssetType::Font);
            number("Size", 16, 0.5f, 1, 500, "%.0f px");
            choice("HorizontalAlignment", {"Left", "Center", "Right"});
            choice("VerticalAlignment", {"Top", "Center", "Bottom"});
            // An input field of one line scrolls sideways.
            if (w.Type != UIWidgetType::InputField || UIProperty<bool>(w, "Multiline", false))
            {
                choice("Overflow", {"Wrap", "Overflow", "Ellipsis", "ShrinkToFit"});
                if (is("Overflow", "ShrinkToFit", "Wrap"))
                    number("MinimumSize", 4, 0.5f, 1, 500, "%.0f px");
            }
            number("LineSpacing", 1, 0.01f, 0.1f, 5);
            // These are parts of the text's size, as in the Text component.
            using namespace SceneFields;
            number("LetterSpacing", 0, 0.005f, TextLetterSpacing.Lower, TextLetterSpacing.Upper, "%.3f em");
            text("Language", "", "Language of the text (ja, zh-Hant, ...), for characters that languages write differently");
            number("OutlineWidth", 0, 0.002f, TextOutlineWidth.Lower, TextOutlineWidth.Upper, "%.3f em");
            color("OutlineColor", {0, 0, 0, 1});
            color("ShadowColor", {0, 0, 0, 0});
            numbers("ShadowOffset", 2, glm::vec4(0), 0.002f, -1, 1, "%.3f em",
                    "To the right and up, in em (parts of the text's size)");
            number("ShadowSoftness", 0, 0.002f, TextShadowSoftness.Lower, TextShadowSoftness.Upper, "%.3f em");
        };
        if (PropertyGrid::BeginGroup(TypeName(w.Type)))
        {
            asset("Style", AssetType::UIStyle);
            if (UIHasItems(w.Type))
                asset("ItemStyle", AssetType::UIStyle, "Item style");
            asset("TooltipStyle", AssetType::UIStyle, "Tooltip style");
            asset("StringTable", AssetType::StringTable, "String table");
            text("Tooltip");
            text("TooltipKey", "", nullptr, "Tooltip key");
            PropertyGrid::Checkbox("Preview tooltip", m_ShowTip);
            UIWidget* owner = nullptr;
            Find(w.ID, nullptr, &owner);
            if (owner && owner->Type == UIWidgetType::Tabs)
            {
                text("TabTitle", "", nullptr, "Tab title");
                text("TabKey", "", nullptr, "Tab key");
            }
            cursorRows();
            switch (w.Type)
            {
                case UIWidgetType::BackgroundBlur: {
                    int        radius = UIProperty<int>(w, "BlurRadius", 8);
                    const bool set    = std::as_const(props)["BlurRadius"].IsDefined();
                    if (PropertyGrid::Row("Blur radius", "Radius in reference pixels", set))
                    {
                        const bool edited =
                            ImGui::SliderInt("##radius", &radius, 0, 32, "%d px", ImGuiSliderFlags_AlwaysClamp);
                        if (PropertyGrid::RowReset(set))
                            SetControlProperty("BlurRadius", YAML::Node(), nullptr);
                        else if (edited)
                            SetControlProperty("BlurRadius", YAML::Node(radius), nullptr);
                    }
                }
                    [[fallthrough]];
                case UIWidgetType::Panel:
                    // Without a colour nothing is drawn; a picture alone keeps its own colours.
                    picture("BackgroundColor", glm::vec4(UIProperty<std::string>(w, "Texture", "").empty() ? 0.f : 1.f));
                    break;
                case UIWidgetType::Image:
                    picture("Color", glm::vec4(1));
                    break;
                case UIWidgetType::Text: {
                    content(true);
                    Ref<const StringTableAsset> table;
                    for (auto* node = &w; node && m_PreviewAssets;)
                    {
                        auto id = AssetID::FromString(UIProperty<std::string>(*node, "StringTable", ""));
                        if (id.IsValid())
                        {
                            table = EditedStringTable(id);
                            if (!table)
                                table = m_PreviewAssets->GetAssetManager().Request<StringTableAsset>(id).Asset;
                            break;
                        }
                        UIWidget* parent = nullptr;
                        Find(node->ID, nullptr, &parent);
                        node = parent;
                    }
                    if (table)
                    {
                        if (PropertyGrid::Row("Preview language") &&
                            ImGui::BeginCombo("##previewLocale",
                                              m_PreviewLocale.empty() ? "Default" : m_PreviewLocale.c_str()))
                        {
                            if (ImGui::Selectable("Default", m_PreviewLocale.empty()))
                                m_PreviewLocale.clear();
                            for (const auto& tag : table->Data.Locales)
                                if (ImGui::Selectable(tag.c_str(), tag == m_PreviewLocale))
                                    m_PreviewLocale = tag;
                            ImGui::EndCombo();
                            if (m_Layout)
                                m_Layout->SetPreviewLocale(m_PreviewLocale);
                        }
                        auto selected = UIProperty<std::string>(w, "TextKey", "");
                        if (PropertyGrid::Row("Text key") &&
                            ImGui::BeginCombo("##key", selected.empty() ? "(none)" : selected.c_str()))
                        {
                            Picker::Filter();
                            if (Picker::None("(none)", selected.empty()))
                                props.remove("TextKey"), changed = true;
                            if (m_KeyTable.lock() != table || m_KeyFilter != Picker::Current().Text ||
                                m_KeyLocale != m_PreviewLocale)
                            {
                                m_KeyTable  = table;
                                m_KeyFilter = Picker::Current().Text;
                                m_KeyLocale = m_PreviewLocale;
                                m_KeyRows.clear();
                                for (const auto& [key, row] : table->Data.Entries)
                                {
                                    auto cell  = table->Data.Lookup(key, m_PreviewLocale);
                                    auto label = key + "   " + (cell ? cell->second : "");
                                    std::replace(label.begin(), label.end(), '\n', ' ');
                                    if (Picker::Matches(label))
                                        m_KeyRows.emplace_back(key, std::move(label));
                                }
                            }
                            ImGuiListClipper clip;
                            clip.Begin(int(m_KeyRows.size()));
                            while (clip.Step())
                                for (int j = clip.DisplayStart; j < clip.DisplayEnd; ++j)
                                {
                                    const auto& [key, label] = m_KeyRows[j];
                                    if (ImGui::Selectable(label.c_str(), key == selected))
                                        props["TextKey"] = key, changed = true;
                                }
                            ImGui::EndCombo();
                        }
                    }
                    else
                    {
                        auto value = UIProperty<std::string>(w, "TextKey", "");
                        if (PropertyGrid::Row("Text key") && ImGui::InputText("##key", &value) &&
                            (value.empty() || ValidStringKey(value)))
                            props["TextKey"] = value, changed = true;
                    }
                    bool enabled = UIProperty<bool>(w, "RichText", false);
                    const bool disabled = false;
                    if (PropertyGrid::Checkbox("Rich text", enabled, &disabled))
                        props["RichText"] = enabled, changed = true;
                    if (UIProperty<bool>(w, "RichText", false))
                    {
                        if (PropertyGrid::Row("Tags"))
                        {
                            for (auto [title, tag] : {std::pair {"B", "<b>Text</b>"},
                                                      {ICON_FA_PALETTE, "<color=#FFFFFF>Text</color>"},
                                                      {ICON_FA_FONT, "<size=24>Text</size>"},
                                                      {ICON_FA_LINK, "<link=name>Text</link>"},
                                                      {ICON_FA_IMAGE, "<icon=name/>"}})
                            {
                                if (ImGui::SmallButton(title))
                                {
                                    auto   value = UIProperty<std::string>(w, "Text", "");
                                    size_t first =
                                        m_TextWidget == w.ID ? std::min(value.size(), m_TextStart) : value.size();
                                    size_t      last = m_TextWidget == w.ID ? std::min(value.size(), m_TextEnd) : first;
                                    std::string markup = tag;
                                    auto        slot   = markup.find("Text");
                                    if (slot != std::string::npos && first != last)
                                        markup.replace(slot, 4, value.substr(first, last - first));
                                    value.replace(first, last - first, markup);
                                    props["Text"] = value;
                                    m_TextWidget  = w.ID;
                                    m_TextStart = m_TextEnd = first + markup.size();
                                    changed                 = true;
                                }
                                ImGui::SameLine();
                            }
                            ImGui::NewLine();
                        }
                        if (PropertyGrid::Row("Icons"))
                            ImGui::InputText("##iconName", &m_IconName);
                        if (ValidStringKey(m_IconName))
                        {
                            std::string value;
                            if (AssetCombo("Picture", AssetType::Texture, value, false) && !value.empty())
                            {
                                props["Icons"][m_IconName] = value;
                                m_IconName.clear();
                                changed = true;
                            }
                        }
                        if (const YAML::Node icons = std::as_const(props)["Icons"])
                            for (const auto& icon : icons)
                            {
                                auto name  = icon.first.Scalar();
                                auto value = icon.second.Scalar();
                                if (AssetCombo(name.c_str(), AssetType::Texture, value, true))
                                {
                                    if (value.empty())
                                        props["Icons"].remove(name);
                                    else
                                        props["Icons"][name] = value;
                                    changed = true;
                                    break;
                                }
                            }
                    }
                }

                    color("Color", {1, 1, 1, 1});
                    textStyle();
                    break;
                case UIWidgetType::Button:
                    picture("Color", glm::vec4(1), DefaultFill(w.Type));
                    break;
                case UIWidgetType::Toggle:
                    flag("IsOn", false);
                    text("Group", "", "Of the toggles with the same group one is on");
                    part("Check");
                    picture("Color", glm::vec4(1), DefaultFill(w.Type));
                    break;
                case UIWidgetType::ListView:
                case UIWidgetType::Dropdown:
                case UIWidgetType::Tabs: {
                    integer("SelectedIndex", w.Type == UIWidgetType::ListView ? -1 : 0, -1, INT_MAX, "Selected index");
                    asset("Font", AssetType::Font, "Font");
                    number("Size", 16, 0.5f, 1, 500, "%.0f px");
                    color("TextColor", {1, 1, 1, 1});
                    if (w.Type == UIWidgetType::Tabs)
                        number("HeaderHeight", 36, 1, 1, 10000, "%.2f", "Header height");
                    else
                        number("RowHeight", 32, 1, 1, 10000, "%.2f", "Row height");
                    if (w.Type == UIWidgetType::ListView)
                    {
                        asset("ItemTemplate", AssetType::UI, "Item template");
                        numbers("ScrollPosition", 2, glm::vec4(0), .005f, 0, 1, "%.2f", "Vertical scroll position");
                        integer("ItemCount",
                                std::as_const(props)["Items"] ? int(std::as_const(props)["Items"].size()) : 0,
                                0,
                                INT_MAX,
                                "Item count");
                        number("WheelSpeed", 32, 1, 0, 10000);
                    }
                    if (w.Type == UIWidgetType::Dropdown)
                        PropertyGrid::Checkbox("Preview options", m_ShowPopup);
                    if (w.Type != UIWidgetType::Tabs)
                    {
                        const YAML::Node items = std::as_const(props)["Items"];
                        const int        count     = items ? int(items.size()) : 0;
                        auto             drawItems = [&](int first, int end) {
                            for (int j = first; j < end; ++j)
                            {
                                if (!PropertyGrid::Row(std::to_string(j + 1).c_str()))
                                    continue;
                                ImGui::PushID(j);
                                const YAML::Node item = items[j];
                                const bool       key  = item.IsMap() && item["TextKey"];
                                std::string      value =
                                    item.IsMap() ? item[key ? "TextKey" : "Text"].as<std::string>("") : item.Scalar();
                                const float gap = 2.f;
                                const float width = std::min(ImGui::GetFrameHeight(), ImGui::GetFontSize() + 4.f);
                                ImGui::SetNextItemWidth(
                                    std::max(1.f, ImGui::GetContentRegionAvail().x - 4 * (width + gap)));
                                if (ImGui::InputText("##item", &value))
                                {
                                    if (item.IsMap())
                                        props["Items"][j][key ? "TextKey" : "Text"] = value;
                                    else
                                        props["Items"][j] = value;
                                    changed = true;
                                }
                                auto button = [&](const char* icon, const char* hint) {
                                    ImGui::SameLine(0, gap);
                                    bool clicked = ImGui::Button(icon, {width, 0});
                                    if (ImGui::IsItemHovered())
                                        ImGui::SetTooltip("%s", hint);
                                    return clicked;
                                };
                                if (button(key ? ICON_FA_KEY : ICON_FA_FONT, key ? "Use plain text" : "Use a text key"))
                                {
                                    YAML::Node replacement;
                                    if (key)
                                        replacement = item["Text"].as<std::string>(value);
                                    else
                                        replacement["TextKey"] = value;
                                    props["Items"][j] = replacement;
                                    changed           = true;
                                }
                                int dest = j;
                                if (button(ICON_FA_ARROW_UP, "Move up") && j > 0)
                                    --dest;
                                if (button(ICON_FA_ARROW_DOWN, "Move down") && j + 1 < count)
                                    ++dest;
                                bool erase = button(ICON_FA_TRASH, "Delete item");
                                ImGui::PopID();
                                if (dest != j || erase)
                                {
                                    YAML::Node next(YAML::NodeType::Sequence);
                                    for (int k = 0; k < count; ++k)
                                        if (!erase || k != j)
                                            next.push_back(YAML::Clone(items[k == j ? dest : k == dest ? j : k]));
                                    props["Items"] = next;
                                    changed        = true;
                                    return false;
                                }
                            }
                            return true;
                        };
                        if (count > 50)
                        {
                            ImGuiListClipper clip;
                            clip.Begin(count, ImGui::GetFrameHeightWithSpacing());
                            while (clip.Step())
                                if (!drawItems(clip.DisplayStart, clip.DisplayEnd))
                                    break;
                        }
                        else
                            drawItems(0, count);
                        if (PropertyGrid::Row("Items") && ImGui::SmallButton(ICON_FA_PLUS " Add item"))
                            props["Items"].push_back("Item"), changed = true;
                    }
                    picture("Color", glm::vec4(1), DefaultFill(w.Type));
                    break;
                }
                case UIWidgetType::ProgressBar:
                    number("Min", 0, .01f, -1e6f, 1e6f);
                    number("Max", 1, .01f, -1e6f, 1e6f);
                    number("Value", 0, .01f, -1e6f, 1e6f);
                    choice("Direction", {"LeftToRight", "RightToLeft", "BottomToTop", "TopToBottom"});
                    color("FillColor", {.23f, .51f, .96f, 1});
                    color("BackgroundColor", NewPanelFill);
                    picture("Color", glm::vec4(1), DefaultFill(w.Type));
                    break;
                case UIWidgetType::Slider:
                    number("Min", 0, 0.01f, -1e6f, 1e6f);
                    number("Max", 1, 0.01f, -1e6f, 1e6f);
                    number("Value", 0, 0.01f, -1e6f, 1e6f);
                    flag("WholeNumbers", false);
                    automatic("Step",
                              UIProperty<bool>(w, "WholeNumbers", false) ?
                                  1.0f :
                                  (UIProperty<float>(w, "Max", 1) - UIProperty<float>(w, "Min", 0)) / 10,
                              0.01f,
                              "%.3f",
                              "How far an arrow key moves the value; a tenth of the range (1 for whole numbers) while it is "
                              "not set");
                    choice("Direction", {"LeftToRight", "RightToLeft", "BottomToTop", "TopToBottom"});
                    part("Fill");
                    part("Handle");
                    picture("Color", glm::vec4(1), glm::vec4(0)); // Its track is a child.
                    break;
                case UIWidgetType::ScrollView:
                    part("Viewport");
                    part("Content", "Content");
                    flag("Horizontal", false);
                    flag("Vertical", true);
                    numbers("ScrollPosition", 2, glm::vec4(0), 0.005f, 0, 1, "%.2f",
                            "Where it starts: 0, 0 is the left and the top, 1, 1 the right and the bottom");
                    choice("Movement", {"Clamped", "Elastic"});
                    flag("Inertia", false);
                    number("WheelSpeed", 30, 1, 0, 1000);
                    picture("Color", glm::vec4(1), DefaultFill(w.Type));
                    break;
                case UIWidgetType::InputField:
                    content(UIProperty<bool>(w, "Multiline", false));
                    part("Placeholder");
                    integer("CharacterLimit", 0, 0, 100000);
                    flag("Multiline", false);
                    choice("ContentType", {"Any", "Integer", "Decimal", "Alphanumeric", "Password"});
                    if (is("ContentType", "Password", "Any"))
                        text("MaskCharacter", reinterpret_cast<const char*>(u8"\u25CF"), "Shown instead of each character");
                    picture("Color", glm::vec4(1), DefaultFill(w.Type));
                    color("TextColor", {1, 1, 1, 1});
                    textStyle();
                    break;
                case UIWidgetType::UIInstance:
                    asset("UI", AssetType::UI);
                    break;
            }
            if (w.Type != UIWidgetType::UIInstance && w.Type != UIWidgetType::BackgroundBlur)
                flag("Interactable", UIInteractive(w.Type));
            PropertyGrid::EndGroup();
        }
        const bool hasShape = w.Type == UIWidgetType::ProgressBar || w.Type == UIWidgetType::BackgroundBlur ||
                              w.Type == UIWidgetType::Panel || w.Type == UIWidgetType::Image ||
                              (UIInteractive(w.Type) && w.Type != UIWidgetType::ScrollView);
        const auto shapeRows = [&](const char* state) {
            const YAML::Node base   = props;
            const YAML::Node states = base["States"];
            const YAML::Node block  = !state ? base : states ? states[state] : YAML::Node();
            const auto       row    = [&](const char* key, const char* label, const char* hint, auto draw) {
                if (styledRow(key, label, state, YAML::Node(YAML::NodeType::Undefined)))
                    return;
                const bool set = block && block[key];
                if (!PropertyGrid::Row(label, hint, set))
                    return;
                ImGui::PushID(key);
                const YAML::Node value = set ? block[key] : base[key];
                YAML::Node       result;
                const bool       edited = draw(value, result);
                if (PropertyGrid::RowReset(set))
                    SetControlProperty(key, YAML::Node(), state);
                else if (edited)
                    SetControlProperty(key, result, state);
                ImGui::PopID();
            };
            row("CornerRadius", "Corner radius",
                "Top left, top right, bottom right, bottom left",
                [](const YAML::Node& value, YAML::Node& result) {
                    auto        radius  = UIVec4(value);
                    const auto  key     = ImGui::GetID("linked");
                    auto        storage = ImGui::GetStateStorage();
                    bool        linked  = storage->GetBool(key, true) && radius == glm::vec4(radius.x);
                    const float side    = ImGui::GetFrameHeight();
                    ImGui::SetNextItemWidth(ImGui::CalcItemWidth() - side - ImGui::GetStyle().ItemSpacing.x);
                    const float lower = 0, upper = 16384;
                    bool        edited = ImGui::DragScalarN("##radius",
                                                     ImGuiDataType_Float,
                                                     &radius.x,
                                                     linked ? 1 : 4,
                                                     .25f,
                                                     &lower,
                                                     &upper,
                                                     linked ? "%.1f" : "%.0f",
                                                     ImGuiSliderFlags_AlwaysClamp);
                    ImGui::SameLine();
                    ImGui::PushStyleColor(ImGuiCol_Button,
                                          linked ? EditorTheme::Colors().Selection : ImVec4(0, 0, 0, 0));
                    if (ImGui::Button(linked ? ICON_FA_LINK "##link" : ICON_FA_LINK_SLASH "##link", {side, side}))
                    {
                        linked = !linked;
                        storage->SetBool(key, linked);
                        edited |= linked && radius != glm::vec4(radius.x);
                    }
                    ImGui::PopStyleColor();
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("%s", linked ? "Edit corners separately" : "Use top left for all corners");
                    if (edited)
                        result = UIEncode(linked ? glm::vec4(radius.x) : radius);
                    return edited;
                });
            row("CornerMode", "Corner mode", nullptr, [](const YAML::Node& value, YAML::Node& result) {
                int mode = value && value.as<std::string>() == "HalfHeight";
                if (!ImGui::Combo("##mode", &mode, "Fixed\0Half height\0"))
                    return false;
                result = mode ? "HalfHeight" : "Fixed";
                return true;
            });
            row("BorderWidth", "Border width", nullptr, [](const YAML::Node& value, YAML::Node& result) {
                float width = value ? value.as<float>() : 0;
                if (!ImGui::DragFloat("##width", &width, .1f, 0, 16384, "%.1f px", ImGuiSliderFlags_AlwaysClamp))
                    return false;
                result = width;
                return true;
            });
            row("BorderColor", "Border color", nullptr, [&](const YAML::Node& value, YAML::Node& result) {
                auto rgba = UIVec4(value, glm::vec4(1));
                if (!PropertyGrid::Color4Value(rgba, block && block["BorderColor"]))
                    return false;
                result = UIEncode(rgba);
                return true;
            });
        };
        if (hasShape && PropertyGrid::BeginGroup("Shape"))
        {
            shapeRows(nullptr);
            PropertyGrid::EndGroup();
        }
        const auto selectable = [](const UIWidget& other) {
            return UIProperty<bool>(other, "Interactable", UIInteractive(other.Type));
        };
        if (selectable(w) && PropertyGrid::BeginGroup("Navigation", nullptr, nullptr, false))
        {
            std::vector<std::string> list;
            const auto collect = [&](auto&& self, const std::vector<UIWidget>& widgets, const std::string& prefix) -> void {
                for (const auto& other : widgets)
                {
                    const auto path = prefix + other.Name;
                    if (other.ID != w.ID && selectable(other))
                        list.push_back(path);
                    self(self, other.Children, path + "/");
                }
            };
            collect(collect, m_Data.Widgets, "");
            for (const auto* key : {"NavUp", "NavDown", "NavLeft", "NavRight"})
                widget(key, list, "", "The widget that this arrow key goes to; the nearest one in that direction without it");
            PropertyGrid::EndGroup();
        }
        if ((UIInteractive(w.Type) || selectable(w)) && w.Type != UIWidgetType::UIInstance &&
            PropertyGrid::BeginGroup("States"))
        {
            number("TransitionDuration", 0, 0.01f, 0, 2, "%.2f s", "Transition duration");
            const glm::vec4 white(1);
            for (auto state : {"Normal", "Hovered", "Pressed", "Selected", "Disabled"})
            {
                ImGui::PushID(state);
                ImGui::TextUnformatted(state);
                const auto states = std::as_const(props)["States"];
                const auto block = states ? states[state] : YAML::Node();
                std::string animation = block && block["Animation"] ? block["Animation"].as<std::string>() : "";
                if (AnimationChoice("Animation", animation))
                    SetControlProperty("Animation", YAML::Node(animation), state);
                auto tint = block && block["Color"] ? UIVec4(block["Color"]) : white;
                auto texture = block && block["Texture"] ? block["Texture"].as<std::string>() : std::string();
                if (!styledRow("Color", "Color", state, UIEncode(white)) && PropertyGrid::Color4("Color", tint, &white))
                    SetControlProperty("Color", UIEncode(tint), state);
                if (!styledRow("Texture", "Texture", state, YAML::Node("")) && AssetCombo("Texture", AssetType::Texture, texture, true))
                    SetControlProperty("Texture", YAML::Node(texture), state);
                if (w.Type != UIWidgetType::Text)
                    styledRow("Material", "Material", state, YAML::Node(""));
                if (hasShape)
                    shapeRows(state);
                ImGui::PopID();
            }
            PropertyGrid::EndGroup();
        }
        // Children placed by a layout instead of their own rectangles, and what the widget says to the layout it is in.
        UIWidget* parent = nullptr;
        Find(w.ID, nullptr, &parent);
        const auto layout  = UIProperty<std::string>(w, "Layout", "None");
        const auto outside = parent ? UIProperty<std::string>(*parent, "Layout", "None") : std::string("None");
        const auto fits    = [](const UIWidget& of) {
            return UIProperty<bool>(of, "FitWidth", false) || UIProperty<bool>(of, "FitHeight", false);
        };
        const bool lines = layout == "Horizontal" || layout == "Vertical", inLines = outside == "Horizontal" || outside == "Vertical";
        if (PropertyGrid::BeginGroup("Layout", nullptr, nullptr, props["Layout"].IsDefined() || outside != "None"))
        {
            choice("Layout", {"None", "Horizontal", "Vertical", "Grid"});
            if (layout != "None" || fits(w))
                numbers("Padding", 4, glm::vec4(0), 0.5f, 0, 10000, "%.0f", "Left, top, right and bottom, in pixels");
            if (layout != "None")
            {
                number("Spacing", 0, 0.5f, 0, 1000, "%.0f px");
                numbers("ChildAlignment", 2, glm::vec4(0), 0.01f, 0, 1, "%.2f",
                        "Where the children are in the space that is left: 0, 0 is the left and the top, 0.5, 0.5 the middle, "
                        "1, 1 the right and the bottom");
            }
            if (layout == "Grid")
            {
                choice("Constraint", {"Columns", "Rows"});
                integer("ConstraintCount", 1, 1, 1000);
                numbers("CellSize", 2, glm::vec4(100), 0.5f, 0, 10000, "%.0f px", "Width and height of a child");
            }
            if (lines)
            {
                flag("ControlWidth", true);
                flag("ControlHeight", true);
                flag("ForceExpandWidth", false);
                flag("ForceExpandHeight", false);
            }
            flag("FitWidth", false);
            flag("FitHeight", false);
            if (inLines || fits(w))
            {
                number("MinWidth", 0, 0.5f, 0, 1e5f, "%.0f px");
                number("MinHeight", 0, 0.5f, 0, 1e5f, "%.0f px");
                automatic("PreferredWidth", w.Rect.Size.x, 0.5f, "%.0f px", "The size of what is in it while it is not set");
                automatic("PreferredHeight", w.Rect.Size.y, 0.5f, "%.0f px", "The size of what is in it while it is not set");
            }
            if (inLines)
            {
                number("FlexibleWidth", 0, 0.01f, 0, 1000);
                number("FlexibleHeight", 0, 0.01f, 0, 1000);
            }
            if (parent && (outside != "None" || fits(*parent)))
                flag("IgnoreLayout", false);
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Display", nullptr, nullptr, false))
        {
            number("Opacity", 1, 0.01f, 0, 1);
            flag("ClipChildren", false);
            if (w.Type != UIWidgetType::BackgroundBlur)
                flag("BlockPointer", false);
            PropertyGrid::EndGroup();
        }
        if (changed)
            Changed();
    }

    UIAnimation* UIDesignerPanel::SelectedAnimation()
    {
        for (auto& animation : m_Data.Animations)
            if (animation.Name == m_Animation)
                return &animation;
        return nullptr;
    }

    bool UIDesignerPanel::SelectAnimation(const std::string& name)
    {
        m_DragKeyTime.reset();
        m_Animation  = name;
        m_TrackIndex = m_KeyIndex = 0;
        m_KeySelection.clear();
        m_CopiedKeys.clear();
        m_Playing       = false;
        m_LayoutDirty   = true;
        m_AnimationTime = 0;
        m_Sampling      = SelectedAnimation() != nullptr;
        return m_Sampling;
    }

    void UIDesignerPanel::SeekAnimation(double seconds)
    {
        if (auto clip = SelectedAnimation())
        {
            const double before = m_AnimationTime;
            m_AnimationTime     = std::clamp(seconds, 0., clip->Length);
            if (m_Layout && !m_LayoutDirty)
            {
                const bool restart = !m_Sampling || m_AnimationTime < before;
                if (restart)
                    m_Layout->PlayAnimation(m_Animation);
                m_Layout->AdvanceAnimations(restart ? m_AnimationTime : m_AnimationTime - before);
            }
            m_Sampling = true;
        }
    }

    void UIDesignerPanel::ReplaceTrigger(const std::string& name)
    {
        for (auto* trigger : {&m_Data.OnOpen, &m_Data.OnClose})
            if (*trigger == m_Animation)
                *trigger = name;
        auto visit = [&](auto&& self, auto& nodes) -> void {
            for (auto& w : nodes)
            {
                const YAML::Node states = std::as_const(w.Properties)["States"];
                if (states)
                    for (const auto& entry : states)
                        if (entry.second["Animation"].as<std::string>("") == m_Animation)
                        {
                            auto state = w.Properties["States"][entry.first.Scalar()];
                            if (name.empty())
                                state.remove("Animation");
                            else
                                state["Animation"] = name;
                        }
                self(self, w.Children);
            }
        };
        visit(visit, m_Data.Widgets);
    }

    bool UIDesignerPanel::RenameAnimation(const std::string& name)
    {
        auto clip = SelectedAnimation();
        if (!clip || name.empty() || name == m_Animation)
            return false;
        TrackEdits(true);
        auto before = m_Data;
        ReplaceTrigger(name);
        clip->Name = name;
        auto valid = ValidateUI(m_Data);
        if (auto error = std::get_if<AssetError>(&valid))
        {
            m_Data   = std::move(before);
            m_Status = error->Message;
            return false;
        }
        m_Animation = name;
        Changed();
        TrackEdits(true);
        return true;
    }

    void UIDesignerPanel::RemoveAnimation()
    {
        if (auto clip = SelectedAnimation())
        {
            TrackEdits(true);
            ReplaceTrigger({});
            m_Data.Animations.erase(m_Data.Animations.begin() + (clip - m_Data.Animations.data()));
            SelectAnimation({});
            Changed();
            TrackEdits(true);
        }
    }

    void UIDesignerPanel::KeyProperty(const std::string& property, glm::vec4 value)
    {
        KeyWidget(m_Selected, property, value);
        TrackEdits();
    }

    void UIDesignerPanel::KeyWidget(uint64_t id, const std::string& property, glm::vec4 value)
    {
        auto clip = SelectedAnimation();
        if (!clip || !Find(id))
            return;
        auto& tracks = clip->Tracks;
        auto  it     = std::find_if(tracks.begin(), tracks.end(), [&](const UIAnimationTrack& t) {
            return t.WidgetID == id && t.Property == property;
        });
        if (it == tracks.end())
        {
            tracks.push_back({id, property, {}});
            it = std::prev(tracks.end());
        }
        m_TrackIndex = size_t(it - tracks.begin());
        TimelineKeys::SetKey(it->Curve, m_AnimationTime, value, true);
        auto& keys = it->Curve.Keys;
        m_KeyIndex =
            size_t(std::find_if(keys.begin(),
                                keys.end(),
                                [&](const TimelineKey& key) { return std::abs(key.Time - m_AnimationTime) < 1e-6; }) -
                   keys.begin());
        m_KeySelection = {{m_TrackIndex, m_KeyIndex}};
        m_Sampling     = true;
        Changed();
    }

    bool UIDesignerPanel::AnimationChoice(const char* label, std::string& name)
    {
        if (m_Data.Animations.empty() || !PropertyGrid::Row(label))
            return false;
        bool changed = false;
        ImGui::PushID(label);
        if (ImGui::BeginCombo("##animation", name.empty() ? "None" : name.c_str()))
        {
            if (ImGui::Selectable("None", name.empty()))
                name.clear(), changed = true;
            for (const auto& clip : m_Data.Animations)
                if (ImGui::Selectable(clip.Name.c_str(), name == clip.Name))
                    name = clip.Name, changed = true;
            ImGui::EndCombo();
        }
        ImGui::PopID();
        return changed;
    }

    void UIDesignerPanel::KeyButton(const char* property, glm::vec4 value)
    {
        if (!SelectedAnimation())
            return;
        ImGui::PushID(property);
        if (ImGui::SmallButton(ICON_FA_KEY))
            KeyProperty(property, value);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Key %s at %.3f s", property, m_AnimationTime);
        ImGui::PopID();
        ImGui::SameLine();
    }

    void UIDesignerPanel::DrawAnimations()
    {
        using EditorTheme::Px;
        auto clip = SelectedAnimation();
        ImGui::BeginChild("##clips", {Px(196), 0});
        auto create = [&](UIAnimation animation) {
            TrackEdits(true);
            const std::string base = animation.Name.empty() ? "Animation" : animation.Name;
            animation.Name         = base;
            for (int n = 2; std::any_of(m_Data.Animations.begin(),
                                        m_Data.Animations.end(),
                                        [&](const auto& item) { return item.Name == animation.Name; });
                 ++n)
                animation.Name = base + " " + std::to_string(n);
            m_Data.Animations.push_back(std::move(animation));
            SelectAnimation(m_Data.Animations.back().Name);
            Changed();
            TrackEdits(true);
        };
        ImGui::BeginDisabled(m_Data.Animations.size() >= 256);
        if (ImGui::Button(ICON_FA_PLUS " Add"))
            create({});
        ImGui::SameLine();
        clip = SelectedAnimation();
        ImGui::BeginDisabled(!clip);
        if (ImGui::Button("Duplicate") && clip)
            create(*clip);
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        for (auto& item : m_Data.Animations)
            if (ImGui::Selectable(item.Name.c_str(), item.Name == m_Animation))
                SelectAnimation(item.Name);
        clip = SelectedAnimation();
        if (clip)
        {
            if (ImGui::Button("Rename"))
            {
                m_Rename = clip->Name;
                ImGui::OpenPopup("Rename animation");
            }
            if (ImGui::BeginPopup("Rename animation"))
            {
                if (ImGui::InputText("Name", &m_Rename, ImGuiInputTextFlags_EnterReturnsTrue) || ImGui::Button("Apply"))
                {
                    RenameAnimation(m_Rename);
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button(ICON_FA_TRASH " Delete"))
                RemoveAnimation();
        }
        ImGui::EndChild();
        clip = SelectedAnimation();
        if (!clip)
            return;
        ImGui::SameLine();
        ImGui::BeginChild("##tracks");
        if (ImGui::Button(m_Playing ? ICON_FA_PAUSE "###transport" : ICON_FA_PLAY "###transport"))
        {
            if (m_AnimationTime >= clip->Length)
                SeekAnimation(0);
            m_Playing = !m_Playing;
        }
        if (m_Playing)
        {
            SeekAnimation(m_AnimationTime + ImGui::GetIO().DeltaTime);
            m_Playing = m_AnimationTime < clip->Length;
        }
        ImGui::SameLine();
        if (ImGui::Button(ICON_FA_STOP))
        {
            m_Playing = m_Sampling = false;
            m_LayoutDirty          = true;
            m_AnimationTime        = 0;
        }
        ImGui::SameLine();
        ImGui::Checkbox("Record", &m_Recording);
        ImGui::SameLine();
        ImGui::Checkbox("Curve", &m_ShowCurve);
        ImGui::SameLine();
        ImGui::Text("%.3f s", m_AnimationTime);
        if (PropertyGrid::Begin("Timing", Px(88)))
        {
            double length = clip->Length, rate = clip->FrameRate;
            if (PropertyGrid::Row("Length") && ImGui::InputDouble("##length", &length, 0, 0, "%.3f"))
            {
                if (length > 0 && length <= 3600 &&
                    std::none_of(clip->Tracks.begin(), clip->Tracks.end(), [&](const auto& track) {
                        return !track.Curve.Keys.empty() && track.Curve.Keys.back().Time > length;
                    }))
                {
                    clip->Length = length;
                    SeekAnimation(m_AnimationTime);
                    Changed();
                }
                else
                    m_Status = "Choose a positive length that includes all keys, up to 3600 seconds.";
            }
            if (PropertyGrid::Row("Frame rate") && ImGui::InputDouble("##fps", &rate, 0, 0, "%.2f") && rate >= 1 &&
                rate <= 240)
                clip->FrameRate = rate, Changed();
            PropertyGrid::End();
        }
        const float row    = ImGui::GetFrameHeightWithSpacing();
        const auto  origin = ImGui::GetCursorScreenPos();
        const float label = Px(190), width = std::max(Px(60), ImGui::GetContentRegionAvail().x - label - Px(16));
        auto*       draw   = ImGui::GetWindowDrawList();
        const auto& colors = EditorTheme::Colors();
        const auto  accent = ImGui::GetColorU32(colors.Accent);
        const auto  dim    = ImGui::GetColorU32(colors.TextDim);
        auto        xAt    = [&](double t) { return origin.x + label + float(t / clip->Length) * width; };
        auto        timeAt = [&](float x) {
            const double t = (x - origin.x - label) / width * clip->Length;
            return std::clamp(ImGui::GetIO().KeyAlt ? t : TimelineKeys::Snap(t, clip->FrameRate), 0., clip->Length);
        };
        ImGui::InvisibleButton("##ruler", {label + width, row});
        if (ImGui::IsItemActive())
            SeekAnimation(timeAt(ImGui::GetMousePos().x));
        draw->AddText(origin, dim, "Frames");
        const double frames = clip->Length * clip->FrameRate;
        const double step   = std::max(1., std::ceil(frames * Px(56) / width));
        for (double frame = 0; frame <= frames; frame += step)
        {
            const float x      = xAt(frame / clip->FrameRate);
            const auto  number = std::to_string(int(frame));
            const float half   = ImGui::CalcTextSize(number.c_str()).x * .5f;
            draw->AddText({std::min(x - half, xAt(clip->Length) + Px(12) - half * 2), origin.y}, dim, number.c_str());
            draw->AddLine({x, origin.y + row - Px(8)}, {x, origin.y + row}, dim);
        }
        const float cursor = xAt(m_AnimationTime);
        draw->AddTriangleFilled({cursor - Px(5), origin.y + row - Px(7)},
                                {cursor + Px(5), origin.y + row - Px(7)},
                                {cursor, origin.y + row},
                                accent);
        if (clip->Tracks.empty())
            ImGui::TextDisabled("Select a widget and use a key button in Details.");
        for (size_t index = 0; index < clip->Tracks.size(); ++index)
        {
            auto& track  = clip->Tracks[index];
            auto* widget = Find(track.WidgetID);
            if (!widget)
                continue;
            ImGui::PushID(int(index));
            const auto at      = ImGui::GetCursorScreenPos();
            const auto display = track.Property.compare(0, 5, "Rect.") == 0 ? track.Property.substr(5) :
                                 track.Property == "TextColor"              ? std::string("Text color") :
                                                                              track.Property;
            auto       name    = widget->Name + " / " + display;
            if (track.Property == "Rect.Position" || track.Property == "Rect.Size")
            {
                const auto* runtime = RuntimeOf(widget->ID);
                const auto& rect    = widget->Rect;
                const bool  size    = track.Property == "Rect.Size";
                if (runtime && runtime->Driven)
                {
                    UIWidget* parent = nullptr;
                    Find(widget->ID, nullptr, &parent);
                    if (!size || !parent || UIProperty<std::string>(*parent, "Layout", "None") == "Grid" ||
                        (UIProperty<bool>(*parent, "ControlWidth", true) &&
                         UIProperty<bool>(*parent, "ControlHeight", true)))
                        name = "Layout controls " + name;
                }
                else if ((rect.AnchorsMin.x != rect.AnchorsMax.x ||
                          (size && UIProperty<bool>(*widget, "FitWidth", false))) &&
                         (rect.AnchorsMin.y != rect.AnchorsMax.y ||
                          (size && UIProperty<bool>(*widget, "FitHeight", false))))
                    name = "Anchors or fit control " + name;
            }
            ImGui::InvisibleButton("##track", {label + width + Px(8), row});
            draw->PushClipRect(at, {at.x + label - Px(4), at.y + row}, true);
            draw->AddText(at, index == m_TrackIndex ? accent : dim, name.c_str());
            draw->PopClipRect();
            if (ImGui::IsItemHovered() && ImGui::GetMousePos().x < xAt(0))
                ImGui::SetTooltip("%s", name.c_str());
            if (ImGui::IsItemClicked())
            {
                m_TrackIndex = index;
                Select(track.WidgetID);
                if (!ImGui::GetIO().KeyCtrl)
                    m_KeySelection.clear();
                m_BoxStart      = ImGui::GetMousePos();
                m_SelectingKeys = true;
            }
            for (size_t j = 0; j < track.Curve.Keys.size(); ++j)
            {
                auto&       key = track.Curve.Keys[j];
                const float x = xAt(key.Time), y = at.y + row * .4f, radius = Px(5);
                const auto  id = std::make_pair(index, j);
                if (ImGui::IsItemClicked() && std::abs(ImGui::GetMousePos().x - x) <= radius)
                {
                    m_KeyIndex      = j;
                    m_SelectingKeys = false;
                    m_KeySelection.push_back(id);
                    m_DragKeyTime = key.Time;
                    m_Playing     = false;
                    SeekAnimation(key.Time);
                }
                if (m_DragKeyTime && index == m_TrackIndex && j == m_KeyIndex && ImGui::IsItemActive())
                {
                    const bool   cancel = ImGui::IsKeyPressed(ImGuiKey_Escape);
                    const double t      = cancel ? *m_DragKeyTime : timeAt(ImGui::GetMousePos().x);
                    if ((cancel || ImGui::IsMouseDragging(ImGuiMouseButton_Left)) && t != key.Time &&
                        (!j || track.Curve.Keys[j - 1].Time < t) &&
                        (j + 1 == track.Curve.Keys.size() || track.Curve.Keys[j + 1].Time > t))
                    {
                        key.Time = t;
                        Changed();
                        SeekAnimation(t);
                    }
                    if (cancel)
                        m_DragKeyTime.reset();
                }
                bool selected = std::find(m_KeySelection.begin(), m_KeySelection.end(), id) != m_KeySelection.end();
                draw->AddQuadFilled(
                    {x - radius, y}, {x, y - radius}, {x + radius, y}, {x, y + radius}, selected ? accent : dim);
            }
            ImGui::PopID();
        }
        draw->AddLine(
            {xAt(m_AnimationTime), origin.y + row}, {xAt(m_AnimationTime), ImGui::GetCursorScreenPos().y}, accent);
        DrawAnimationKeys(*clip, origin, label, width, row);
        ImGui::EndChild();
    }
    void UIDesignerPanel::DrawAnimationKeys(UIAnimation& clip, ImVec2 origin, float label, float width, float row)
    {
        auto& tracks = clip.Tracks;
        if (m_TrackIndex >= tracks.size())
            return;
        auto& track = tracks[m_TrackIndex];
        auto& keys  = track.Curve.Keys;
        auto  valid = [&](const auto& id) {
            return id.first < tracks.size() && id.second < tracks[id.first].Curve.Keys.size();
        };
        const auto& io        = ImGui::GetIO();
        auto&       selection = m_KeySelection;
        if (m_SelectingKeys && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
        {
            auto   mouse = ImGui::GetMousePos();
            ImRect box(ImMin(mouse, m_BoxStart), ImMax(mouse, m_BoxStart));
            ImGui::GetWindowDrawList()->AddRect(box.Min, box.Max, ImGui::GetColorU32(EditorTheme::Colors().Accent));
            selection.clear();
            for (size_t i = 0; i < tracks.size(); ++i)
                for (size_t j = 0; j < tracks[i].Curve.Keys.size(); ++j)
                {
                    const float x = origin.x + label + float(tracks[i].Curve.Keys[j].Time / clip.Length) * width;
                    const float y = origin.y + (float(i) + 1) * (row + ImGui::GetStyle().ItemSpacing.y) + row * .4f;
                    if (box.Contains(ImVec2(x, y)))
                        selection.emplace_back(i, j);
                }
        }
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            m_DragKeyTime.reset();
            m_SelectingKeys = false;
        }
        if (ImGui::IsWindowFocused() && !io.WantTextInput)
        {
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false))
            {
                m_CopiedKeys.clear();
                for (auto id : selection)
                    if (valid(id))
                        m_CopiedKeys.emplace_back(id.first, tracks[id.first].Curve.Keys[id.second]);
            }
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false) && !m_CopiedKeys.empty())
            {
                auto bounds =
                    std::minmax_element(m_CopiedKeys.begin(), m_CopiedKeys.end(), [](const auto& a, const auto& b) {
                        return a.second.Time < b.second.Time;
                    });
                const double offset = m_AnimationTime - bounds.first->second.Time;
                if (bounds.second->second.Time + offset <= clip.Length)
                {
                    for (auto [index, key] : m_CopiedKeys)
                        if (index < tracks.size())
                        {
                            auto& curve = tracks[index].Curve;
                            key.Time += offset;
                            TimelineKeys::SetKey(curve, key.Time, key.Value);
                            for (auto& item : curve.Keys)
                                if (std::abs(item.Time - key.Time) < 1e-6)
                                    item = key;
                        }
                    selection.clear();
                    Changed();
                }
            }
            if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) && !selection.empty())
            {
                std::sort(selection.begin(), selection.end(), std::greater<>());
                selection.erase(std::unique(selection.begin(), selection.end()), selection.end());
                for (auto id : selection)
                    if (valid(id))
                    {
                        auto& list = tracks[id.first].Curve.Keys;
                        list.erase(list.begin() + id.second);
                    }
                selection.clear();
                Changed();
            }
        }
        if (keys.empty())
            return;
        const auto& p          = track.Property;
        const int   components = p == "Opacity" || p == "Rect.Rotation" ? 1 : p.compare(0, 5, "Rect.") == 0 ? 2 : 4;
        if (m_ShowCurve)
        {
            // The common graph uses normalized time. Scale derivatives with the time axis.
            auto curve = track.Curve;
            for (auto& key : curve.Keys)
            {
                key.Time /= clip.Length;
                key.InTangent *= float(clip.Length);
                key.OutTangent *= float(clip.Length);
            }
            if (CurveEditor::Draw(
                    "##curve", curve, components, {}, .01f, "Start", "End", &m_KeyIndex, m_AnimationTime / clip.Length))
            {
                for (auto& key : curve.Keys)
                {
                    key.Time *= clip.Length;
                    key.InTangent /= float(clip.Length);
                    key.OutTangent /= float(clip.Length);
                    for (int i = components; i < 4; ++i)
                        key.Value[i] = 0;
                }
                if (ValidateTimelineCurve(curve, clip.Length, components))
                {
                    track.Curve = std::move(curve);
                    selection.clear();
                    Changed();
                }
            }
        }
        if (m_KeyIndex < keys.size() && PropertyGrid::Begin("Key"))
        {
            auto&  key  = keys[m_KeyIndex];
            double time = key.Time;
            if (PropertyGrid::Row("Time") && ImGui::InputDouble("##time", &time, 0, 0, "%.4f") && time >= 0 &&
                time <= clip.Length && (!m_KeyIndex || keys[m_KeyIndex - 1].Time < time) &&
                (m_KeyIndex + 1 == keys.size() || time < keys[m_KeyIndex + 1].Time))
                key.Time = time, Changed();
            const char* modes[] {"Constant", "Linear", "Bezier"};
            int         mode = int(key.Interpolation);
            if (PropertyGrid::Combo("Interpolation", modes, 3, mode))
                key.Interpolation = TimelineInterpolation(mode), Changed();
            auto edit = [&](const char* name, glm::vec4& value) {
                if (PropertyGrid::Row(name) &&
                    ImGui::DragScalarN(
                        (std::string("##") + name).c_str(), ImGuiDataType_Float, &value.x, components, .01f))
                    Changed();
            };
            edit("Value", key.Value);
            if (mode == 2 || (m_KeyIndex && keys[m_KeyIndex - 1].Interpolation == TimelineInterpolation::Bezier))
            {
                edit("In tangent", key.InTangent);
                edit("Out tangent", key.OutTangent);
            }
            PropertyGrid::End();
        }
    }

    bool UIDesignerPanel::SaveReusable(const std::string& name)
    {
        auto  copy = CopyRoots();
        auto& part = copy.Part;
        if (part.Widgets.size() != 1 || m_File.empty())
        {
            m_Status = "Select one root widget to save.";
            return false;
        }
        if (name.empty() || name == "." || name == ".." || name.find_first_of(R"(\/:*?"<>|)") != std::string::npos ||
            name.find_first_of("\r\n\t") != std::string::npos)
        {
            m_Status = "Choose a file name without a folder or special characters.";
            return false;
        }
        auto file = m_File.parent_path() / std::filesystem::u8path(name);
        if (file.extension() != ".kui")
            file += ".kui";
        if (m_Service && (m_Service->IsReadOnly(file) || m_Service->IsReadOnly(m_File)))
        {
            m_Status = "Choose a writable project folder.";
            return false;
        }
        auto& root    = part.Widgets.front();
        auto* runtime = RuntimeOf(root.ID);
        if (!runtime)
        {
            m_Status = "Cannot measure the selected widget. " + m_LayoutError;
            return false;
        }
        part.ReferenceResolution = glm::max(glm::vec2(1), runtime->Size / m_Layout->PixelScale());
        Stretch(root);
        root.Rect.Position = {};
        std::map<std::string, std::string> paths;
        WalkWidgets(part.Widgets,
                    [&](const UIWidget& w, const std::string& path) { paths.emplace(copy.Paths.at(w.ID), path); });
        std::string outside;
        WalkWidgets(part.Widgets, [&](UIWidget& w, const std::string&) {
            outside += RewriteLinks(w, paths, true, copy.Paths.at(w.ID));
        });
        if (!outside.empty())
        {
            m_Status = "Remove links outside the selection first:" + outside;
            return false;
        }
        auto text = SerializeUISource(part);
        if (auto* error = std::get_if<AssetError>(&text))
        {
            m_Status = error->Message;
            return false;
        }
        if (auto error = WriteEditorSource(file, std::get<std::string>(text), false))
        {
            m_Status = error->Message;
            return false;
        }
        m_LastExport = file;
        m_Status     = BuildSavedSource(m_Service, file);
        return true;
    }

    void UIDesignerPanel::DrawReusableDialog()
    {
        if (std::exchange(m_SavePart, false))
        {
            auto roots = SelectionRoots();
            if (roots.size() != 1)
                m_Status = "Select one root widget to save.";
            else
            {
                m_ReusableName = Find(roots.front())->Name;
                ImGui::OpenPopup("Save as reusable UI");
            }
        }
        if (ImGui::BeginPopupModal("Save as reusable UI", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::TextUnformatted(m_File.parent_path().u8string().c_str());
            ImGui::InputText("File name", &m_ReusableName);
            if (ImGui::Button("Save") && SaveReusable(m_ReusableName))
                ImGui::CloseCurrentPopup();
            ImGui::SameLine();
            if (ImGui::Button("Cancel"))
                ImGui::CloseCurrentPopup();
            ImGui::TextWrapped("%s", m_Status.c_str());
            ImGui::EndPopup();
        }
    }

    static const UIWidget* ExposedTarget(const UIData& data, uint64_t id)
    {
        const UIWidget* target = nullptr;
        WalkWidgets(data.Widgets, [&](const UIWidget& w, const std::string&) {
            if (w.ID == id)
                target = &w;
        });
        return target;
    }

    static YAML::Node ExposedValue(const UIWidget& w, const std::string& key)
    {
        if (key == "Visible")
            return YAML::Node(w.Visible);
        if (key == "Enabled")
            return YAML::Node(w.Enabled);
        if (key == "Rect")
            return UIEncode(w.Rect);
        return w.Properties[key];
    }

    void UIDesignerPanel::DrawExposed()
    {
        if (!PropertyGrid::BeginGroup("Exposed", nullptr, nullptr, !m_Data.Exposed.empty()))
            return;
        auto&  entries = m_Data.Exposed;
        size_t remove  = entries.size();
        for (size_t i = 0; i < entries.size(); ++i)
        {
            auto& entry = entries[i];
            ImGui::PushID(int(i));
            if (PropertyGrid::InputText("Name", entry.Name))
                Changed();
            auto* target = Find(entry.WidgetID);
            if (PropertyGrid::Row("Widget") && ImGui::BeginCombo("##widget", target ? target->Name.c_str() : "Missing"))
            {
                WalkWidgets(m_Data.Widgets, [&](const UIWidget& w, const std::string& path) {
                    if (ImGui::Selectable(path.c_str(), entry.WidgetID == w.ID) && entry.WidgetID != w.ID)
                    {
                        entry.WidgetID = w.ID;
                        entry.Property = "Visible";
                        Changed();
                    }
                });
                ImGui::EndCombo();
            }
            target = Find(entry.WidgetID);
            if (target && PropertyGrid::Row("Property") && ImGui::BeginCombo("##property", entry.Property.c_str()))
            {
                auto choice = [&](const std::string& key) {
                    if (ImGui::Selectable(key.c_str(), entry.Property == key))
                    {
                        entry.Property = key;
                        Changed();
                    }
                };
                for (auto key : {"Visible", "Enabled", "Rect"})
                    choice(key);
                for (const auto& property : std::as_const(target->Properties))
                {
                    auto     key = property.first.Scalar();
                    UIWidget check;
                    check.Type = target->Type;
                    if (key != "Overrides" &&
                        std::holds_alternative<std::monostate>(UISetProperty(check, key, property.second)))
                        choice(key);
                }
                ImGui::EndCombo();
            }
            if (PropertyGrid::Row("Remove") && ImGui::SmallButton(ICON_FA_TRASH))
                remove = i;
            ImGui::PopID();
        }
        if (remove < entries.size())
        {
            entries.erase(entries.begin() + remove);
            Changed();
        }
        if (m_Selected && PropertyGrid::Row("Add") && ImGui::Button("Expose property"))
        {
            entries.push_back({FreeWidgetName(entries, "Visible"), m_Selected, "Visible"});
            Changed();
        }
        PropertyGrid::EndGroup();
    }

    bool UIDesignerPanel::SetOverride(const std::string& name, const YAML::Node& value)
    {
        auto* w = Find(m_Selected);
        if (!w || w->Type != UIWidgetType::UIInstance)
            return false;
        auto& props = w->Properties;
        if (!value || value.IsNull())
        {
            if (!std::as_const(props)["Overrides"] || !props["Overrides"].remove(name))
                return false;
            if (!props["Overrides"].size())
                props.remove("Overrides");
            Changed();
            return true;
        }
        auto asset = m_UIResolver ? m_UIResolver(AssetID::FromString(UIProperty<std::string>(*w, "UI", ""))) : nullptr;
        if (!asset)
            return false;
        const auto& data = asset->GetData();
        for (const auto& entry : data.Exposed)
            if (entry.Name == name)
                if (auto* target = ExposedTarget(data, entry.WidgetID))
                {
                    UIWidget check;
                    check.Type  = target->Type;
                    auto result = UISetProperty(check, entry.Property, value);
                    if (auto* error = std::get_if<AssetError>(&result))
                    {
                        m_Status = error->Message;
                        return false;
                    }
                    props["Overrides"][name] = YAML::Clone(value);
                    Changed();
                    return true;
                }
        return false;
    }

    static AssetType OverrideAsset(const std::string& key)
    {
        if (key == "Texture" || key == "CursorTexture" || key == "GamepadTexture")
            return AssetType::Texture;
        if (key == "Style" || key == "ItemStyle" || key == "TooltipStyle")
            return AssetType::UIStyle;
        if (key == "UI" || key == "ItemTemplate")
            return AssetType::UI;
        if (key == "Font")
            return AssetType::Font;
        if (key == "Material")
            return AssetType::Material;
        if (key == "StringTable")
            return AssetType::StringTable;
        return AssetType::None;
    }

    void UIDesignerPanel::DrawOverrides(UIWidget& widget)
    {
        if (!PropertyGrid::BeginGroup("Overrides"))
            return;
        const auto            id     = AssetID::FromString(UIProperty<std::string>(widget, "UI", ""));
        auto                  asset  = id.IsValid() && m_UIResolver ? m_UIResolver(id) : nullptr;
        const auto            values = std::as_const(widget.Properties)["Overrides"];
        std::set<std::string> unused;
        if (values)
            for (const auto& item : values)
                unused.insert(item.first.Scalar());
        std::string reset;
        if (!asset)
            ImGui::TextDisabled("Choose a published UI.");
        else if (asset->GetData().Exposed.empty())
            ImGui::TextDisabled("This UI has no exposed properties.");
        else
            for (const auto& entry : asset->GetData().Exposed)
            {
                auto* target = ExposedTarget(asset->GetData(), entry.WidgetID);
                if (!target)
                    continue;
                const auto& key       = entry.Property;
                const auto& name      = entry.Name;
                const bool  modified  = unused.erase(name) != 0;
                const auto  inherited = ExposedValue(*target, key);
                const auto  value     = modified ? values[name] : inherited;
                UIWidget    check;
                check.Type = target->Type;
                if (auto valid = UISetProperty(check, key, value); std::holds_alternative<AssetError>(valid))
                {
                    unused.insert(name);
                    continue;
                }
                ImGui::PushID(name.c_str());
                auto       label = name.c_str();
                const auto type  = OverrideAsset(key);
                if (std::find(UIStyleKeys().begin(), UIStyleKeys().end(), key) != UIStyleKeys().end())
                {
                    const auto change = DrawUIStyleValue(key,
                                                         label,
                                                         value,
                                                         modified,
                                                         m_Choices,
                                                         modified ? nullptr : "Inherited",
                                                         m_PreviewAssets.get());
                    if (change.IsDefined())
                        SetOverride(name, change);
                }
                else if (type != AssetType::None)
                {
                    auto text = value.as<std::string>("");
                    if (AssetCombo(label, type, text, modified))
                    {
                        if (text.empty())
                            reset = name;
                        else
                            SetOverride(name, YAML::Node(text));
                    }
                }
                else if (PropertyGrid::Row(label, modified ? "Reset to the inherited value" : "Inherited", modified))
                {
                    auto set = [&](const YAML::Node& v) { SetOverride(name, v); };
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    static const std::set<std::string> flags {"Visible",
                                                              "Enabled",
                                                              "Interactable",
                                                              "BlockPointer",
                                                              "IsOn",
                                                              "WholeNumbers",
                                                              "Horizontal",
                                                              "Vertical",
                                                              "Inertia",
                                                              "Multiline",
                                                              "IgnoreLayout",
                                                              "ControlWidth",
                                                              "ControlHeight",
                                                              "ForceExpandWidth",
                                                              "ForceExpandHeight",
                                                              "FitWidth",
                                                              "FitHeight",
                                                              "ClipChildren",
                                                              "RichText"};
                    static const std::set<std::string> integers {
                        "ItemCount", "SelectedIndex", "BlurRadius", "CharacterLimit", "ConstraintCount"};
                    static const std::set<std::string>                           numbers {"Min",
                                                                                          "Max",
                                                                                          "Value",
                                                                                          "Step",
                                                                                          "WheelSpeed",
                                                                                          "Spacing",
                                                                                          "MinWidth",
                                                                                          "MinHeight",
                                                                                          "PreferredWidth",
                                                                                          "PreferredHeight",
                                                                                          "FlexibleWidth",
                                                                                          "FlexibleHeight",
                                                                                          "RowHeight",
                                                                                          "HeaderHeight",
                                                                                          "Opacity",
                                                                                          "MinimumSize"};
                    static const std::map<std::string, std::vector<const char*>> choices {
                        {"Direction", {"LeftToRight", "RightToLeft", "BottomToTop", "TopToBottom"}},
                        {"Movement", {"Clamped", "Elastic"}},
                        {"ContentType", {"Any", "Integer", "Decimal", "Alphanumeric", "Password"}},
                        {"Layout", {"None", "Horizontal", "Vertical", "Grid"}},
                        {"Constraint", {"Columns", "Rows"}},
                        {"Overflow", {"Overflow", "Wrap", "Ellipsis", "ShrinkToFit"}}};
                    if (auto list = choices.find(key); list != choices.end())
                    {
                        if (ImGui::BeginCombo("##value", value.Scalar().c_str()))
                        {
                            for (auto option : list->second)
                                if (ImGui::Selectable(option, value.Scalar() == option))
                                    set(YAML::Node(option));
                            ImGui::EndCombo();
                        }
                    }
                    else if (flags.count(key))
                    {
                        bool flag = value.as<bool>();
                        if (ImGui::Checkbox("##value", &flag))
                            set(YAML::Node(flag));
                    }
                    else if (integers.count(key))
                    {
                        int number = value.as<int>();
                        if (ImGui::DragInt("##value",
                                           &number,
                                           1,
                                           key == "SelectedIndex" ? -1 : 0,
                                           key == "BlurRadius" ? 32 : INT_MAX))
                            set(YAML::Node(number));
                    }
                    else if (numbers.count(key))
                    {
                        float number = value.as<float>();
                        if (ImGui::DragFloat("##value",
                                             &number,
                                             .01f,
                                             key == "Opacity" ? 0.f : -FLT_MAX,
                                             key == "Opacity" ? 1.f : FLT_MAX))
                            set(YAML::Node(number));
                    }
                    else if (key == "Items" || key == "Icons" || key == "States" || key == "Rect")
                    {
                        const bool open = ImGui::TreeNodeEx(
                            "##parts",
                            ImGuiTreeNodeFlags_NoTreePushOnOpen,
                            "%s",
                            key == "Rect" ? "Rectangle" : (std::to_string(value.size()) + " entries").c_str());
                        if (modified && PropertyGrid::RowReset(true))
                            reset = name;
                        if (open && key == "Rect")
                        {
                            auto rect = UIDecodeRect(value);
                            auto pair = [](const char* field, glm::vec2& v, float speed) {
                                ImGui::PushID(field);
                                bool edited = PropertyGrid::Row(field) && ImGui::DragFloat2("##pair", &v.x, speed);
                                ImGui::PopID();
                                return edited;
                            };
                            bool edited = pair("Position", rect.Position, 1);
                            edited |= pair("Size", rect.Size, 1);
                            edited |= pair("Anchor min", rect.AnchorsMin, .01f);
                            edited |= pair("Anchor max", rect.AnchorsMax, .01f);
                            if (PropertyGrid::Row("Insets"))
                                edited |= ImGui::DragFloat4("##insets", &rect.Offsets.x);
                            edited |= pair("Pivot", rect.Pivot, .01f);
                            edited |= PropertyGrid::Float("Rotation", rect.Rotation);
                            edited |= pair("Scale", rect.Scale, .01f);
                            if (edited)
                                set(UIEncode(rect));
                        }
                        else if (open && key == "Items")
                        {
                            for (size_t i = 0; i < value.size(); ++i)
                            {
                                ImGui::PushID(int(i));
                                const YAML::Node item  = value[i];
                                const bool       keyed = item.IsMap() && item["TextKey"];
                                auto text = item.IsScalar() ? item.Scalar() : item[keyed ? "TextKey" : "Text"].Scalar();
                                if (PropertyGrid::InputText(keyed ? "Text key" : "Text", text))
                                {
                                    auto next = YAML::Clone(value);
                                    if (item.IsScalar())
                                        next[i] = text;
                                    else
                                        next[i][keyed ? "TextKey" : "Text"] = text;
                                    set(next);
                                }
                                if (PropertyGrid::Row("Remove") && ImGui::SmallButton(ICON_FA_TRASH))
                                {
                                    auto next = YAML::Clone(value);
                                    next.remove(i);
                                    set(next);
                                }
                                ImGui::PopID();
                            }
                            if (PropertyGrid::Row("Add") && ImGui::SmallButton("Add item"))
                            {
                                auto next = YAML::Clone(value);
                                next.push_back("Item");
                                set(next);
                            }
                        }
                        else if (open && key == "Icons")
                        {
                            for (const auto& icon : value)
                            {
                                auto       text  = icon.second.Scalar();
                                const auto field = icon.first.Scalar();
                                if (AssetCombo(field.c_str(), AssetType::Texture, text, true))
                                {
                                    auto next = YAML::Clone(value);
                                    if (text.empty())
                                        next.remove(field);
                                    else
                                        next[field] = text;
                                    set(next);
                                }
                            }
                            PropertyGrid::InputText("New icon", m_IconName);
                            std::string picture;
                            if (!m_IconName.empty() && AssetCombo("Picture", AssetType::Texture, picture, false) &&
                                !picture.empty())
                            {
                                auto next        = YAML::Clone(value);
                                next[m_IconName] = picture;
                                set(next);
                            }
                        }
                        else if (open)
                        {
                            for (auto state : {"Normal", "Hovered", "Pressed", "Selected", "Disabled"})
                            {
                                ImGui::PushID(state);
                                const auto block = value[state];
                                if (PropertyGrid::Row(state) &&
                                    ImGui::TreeNodeEx("Appearance", ImGuiTreeNodeFlags_NoTreePushOnOpen))
                                {
                                    for (const auto& field : UIStyleKeys())
                                    {
                                        if (field == "Material" && target->Type == UIWidgetType::Text)
                                            continue;
                                        const auto current =
                                            block ? block[field] : YAML::Node(YAML::NodeType::Undefined);
                                        const auto change = DrawUIStyleValue(field,
                                                                             field.c_str(),
                                                                             current,
                                                                             current.IsDefined(),
                                                                             m_Choices,
                                                                             nullptr,
                                                                             m_PreviewAssets.get());
                                        if (change.IsDefined())
                                        {
                                            auto next = YAML::Clone(value);
                                            if (change.IsNull())
                                                next[state].remove(field);
                                            else
                                                next[state][field] = change;
                                            set(next);
                                        }
                                    }
                                }
                                ImGui::PopID();
                            }
                        }
                        if (modified)
                        {
                            YAML::Emitter summary;
                            summary << YAML::Flow << inherited;
                            PropertyGrid::Text("Inherited", summary.c_str(), true);
                        }
                        ImGui::PopID();
                        continue;
                    }
                    else if (value.IsSequence() && key != "Items" && value.size() == 2)
                    {
                        auto vector = UIVec2(value);
                        if (ImGui::DragFloat2("##value", &vector.x, .1f))
                            set(UIEncode(vector));
                    }
                    else if (value.IsSequence() && key != "Items" && value.size() == 4)
                    {
                        auto vector = UIVec4(value);
                        if (key.find("Color") != std::string::npos ? ImGui::ColorEdit4("##value", &vector.x) :
                                                                     ImGui::DragFloat4("##value", &vector.x, .1f))
                            set(UIEncode(vector));
                    }
                    else
                    {
                        auto text = value.Scalar();
                        if (ImGui::InputText("##value", &text))
                            set(YAML::Node(text));
                    }
                    if (modified && PropertyGrid::RowReset(true))
                        reset = name;
                }
                if (modified)
                    PropertyGrid::Text("Inherited", YAML::Dump(inherited), true);
                ImGui::PopID();
            }
        for (auto& name : unused)
        {
            ImGui::PushID(name.c_str());
            if (PropertyGrid::Row(name.c_str(), "Missing or incompatible property") &&
                ImGui::Button("Remove invalid override"))
                reset = name;
            ImGui::PopID();
        }
        if (!reset.empty())
            SetOverride(reset, {});
        PropertyGrid::EndGroup();
    }

    void UIDesignerPanel::DrawSelection()
    {
        if (!PropertyGrid::BeginGroup("Selection"))
            return;
        std::vector<UIWidget*> selected;
        WalkWidgets(m_Data.Widgets, [&](UIWidget& node, const std::string&) {
            if (IsSelected(node.ID))
                selected.push_back(&node);
        });
        if (selected.empty())
        {
            PropertyGrid::EndGroup();
            return;
        }
        PropertyGrid::Text("Selected", std::to_string(selected.size()) + " widgets");
        PropertyGrid::Text("Move together", std::to_string(SelectionRoots().size()) + " roots");
        if (auto* primary = Find(m_Selected))
            PropertyGrid::Text("Primary", primary->Name);
        Geometry geometry;
        auto     reason = MeasureSelection(geometry, false);
        if (PropertyGrid::Row("Align"))
        {
            ImGui::BeginDisabled(!reason.empty());
            if (ImGui::Button("Align and distribute"))
                ImGui::OpenPopup("Commands");
            ImGui::EndDisabled();
            if (!reason.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", reason.c_str());
            if (ImGui::BeginPopup("Commands"))
            {
                DrawAlign();
                ImGui::EndPopup();
            }
        }
        auto row = [&](auto read, auto draw, auto write) {
            auto value = read(*selected.front());
            bool mixed =
                std::any_of(selected.begin() + 1, selected.end(), [&](const UIWidget* w) { return read(*w) != value; });
            if (draw(value, mixed))
            {
                for (auto* w : selected)
                    write(*w, value);
                Changed();
            }
        };
        auto checkbox = [&](const char* label, bool UIWidget::* field) {
            row([&](const UIWidget& w) { return w.*field; },
                [&](bool& value, bool mixed) {
                    ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, mixed);
                    bool changed = PropertyGrid::Checkbox(label, value);
                    ImGui::PopItemFlag();
                    return changed;
                },
                [&](UIWidget& w, bool value) { w.*field = value; });
        };
        checkbox("Visible", &UIWidget::Visible);
        checkbox("Enabled", &UIWidget::Enabled);
        row([](const UIWidget& w) { return w.SortOrder; },
            [](int& value, bool mixed) {
                if (!PropertyGrid::Row("Sort order"))
                    return false;
                ImGui::SetNextItemWidth(-FLT_MIN);
                return ImGui::DragInt("##order", &value, 1, 0, 0, mixed ? "Mixed" : "%d");
            },
            [](UIWidget& w, int value) { w.SortOrder = value; });
        row([](const UIWidget& w) { return UIProperty<float>(w, "Opacity", 1); },
            [](float& value, bool mixed) {
                return PropertyGrid::Float("Opacity", value, .01f, 0, 1, mixed ? "Mixed" : "%.2f");
            },
            [](UIWidget& w, float value) { w.Properties["Opacity"] = value; });
        row([](const UIWidget& w) { return UIProperty<std::string>(w, "Style", ""); },
            [&](std::string& value, bool mixed) {
                if (mixed)
                    value = "Mixed";
                return AssetCombo("Style", AssetType::UIStyle, value, true);
            },
            [](UIWidget& w, const std::string& value) {
                if (value.empty())
                    w.Properties.remove("Style");
                else
                    w.Properties["Style"] = value;
            });
        auto colorKey = [](const UIWidget& w) { return w.Type == UIWidgetType::Panel ? "BackgroundColor" : "Color"; };
        if (std::all_of(selected.begin(), selected.end(), [&](const UIWidget* w) {
                return std::as_const(w->Properties)[colorKey(*w)] || w->Type == UIWidgetType::Text ||
                       w->Type == UIWidgetType::Image || w->Type == UIWidgetType::Panel || UIInteractive(w->Type);
            }))
            row(
                [&](const UIWidget& w) {
                    return UIVec4(w.Properties[colorKey(w)],
                                  w.Type == UIWidgetType::Text ? glm::vec4(1) : DefaultFill(w.Type));
                },
                [](glm::vec4& value, bool mixed) {
                    return PropertyGrid::Color4(mixed ? "Color (mixed)" : "Color", value);
                },
                [&](UIWidget& w, glm::vec4 value) { w.Properties[colorKey(w)] = UIEncode(value); });
        PropertyGrid::EndGroup();
    }

    void UIDesignerPanel::DrawDetails()
    {
        if (SelectionCount() > 1)
        {
            DrawSelection();
            return;
        }
        UIWidget* w = Find(m_Selected);
        if (!w)
        {
            // The asset's own settings.
            if (PropertyGrid::BeginGroup("Canvas"))
            {
                bool changed = false;
                if (PropertyGrid::Row("Reference size"))
                {
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    changed |= ImGui::DragFloat2("##reference", &m_Data.ReferenceResolution.x, 1, 16, 16384, "%.0f");
                }
                changed |= AnimationChoice("Open", m_Data.OnOpen);
                changed |= AnimationChoice("Close", m_Data.OnClose);
                const char* modes[] {"Constant pixel size", "Scale with screen size"};
                int         mode = int(m_Data.ScaleMode);
                if (PropertyGrid::Combo("Scale mode", modes, 2, mode))
                    m_Data.ScaleMode = UIScaleMode(mode), changed = true;
                if (m_Data.ScaleMode == UIScaleMode::ScaleWithScreenSize)
                    changed |= PropertyGrid::Float("Match width/height", m_Data.Match, 0.01f, 0, 1);
                if (changed)
                    Changed();
                PropertyGrid::EndGroup();
            }
            DrawExposed();
            ImGui::TextDisabled("Select a widget to edit it.");
            return;
        }
        bool changed = false;
        if (PropertyGrid::BeginGroup("Widget"))
        {
            if (PropertyGrid::Row("Name"))
            {
                ImGui::SetNextItemWidth(-FLT_MIN);
                changed |= ImGui::InputText("##name", &w->Name);
            }
            PropertyGrid::Text("Type", TypeName(w->Type), true);
            changed |= PropertyGrid::Checkbox("Visible", w->Visible);
            changed |= PropertyGrid::Checkbox("Enabled", w->Enabled);
            changed |= PropertyGrid::Int("Sort order", w->SortOrder, -1000, 1000);
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Rect"))
        {
            const auto* runtime = RuntimeOf(m_Selected);
            const bool  driven  = runtime && runtime->Driven;
            if (driven)
                ImGui::TextWrapped("The parent layout positions this widget. Turn on Ignore layout to move it.");
            ImGui::BeginDisabled(driven);
            DrawAnchorPresets();
            w               = Find(m_Selected); // Anchoring rewrites the rect.
            auto&      r    = w->Rect;
            const auto pair = [&](const char* label, glm::vec2& value, float speed, float lower, float upper) {
                if (!PropertyGrid::Row(label))
                    return;
                ImGui::SetNextItemWidth(-FLT_MIN);
                changed |= ImGui::DragFloat2((std::string("##") + label).c_str(), &value.x, speed, lower, upper, "%.2f");
            };
            const bool stretchX = r.AnchorsMin.x != r.AnchorsMax.x, stretchY = r.AnchorsMin.y != r.AnchorsMax.y;
            if (!stretchX || !stretchY)
            {
                KeyButton("Rect.Position", {r.Position, 0, 0});
                pair("Position", r.Position, 1, -1e5f, 1e5f);
                KeyButton("Rect.Size", {r.Size, 0, 0});
                pair("Size", r.Size, 1, 0, 1e5f);
            }
            if (stretchX || stretchY)
            {
                if (PropertyGrid::Row("Insets", "Left, top, right, bottom (from the stretched anchors)"))
                {
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    changed |= ImGui::DragFloat4("##offsets", &r.Offsets.x, 1, -1e5f, 1e5f, "%.0f");
                }
            }
            pair("Anchor min", r.AnchorsMin, 0.01f, 0, 1);
            pair("Anchor max", r.AnchorsMax, 0.01f, 0, 1);
            ImGui::EndDisabled();
            pair("Pivot", r.Pivot, 0.01f, 0, 1);
            KeyButton("Rect.Rotation", {r.Rotation, 0, 0, 0});
            changed |= PropertyGrid::Float("Rotation", r.Rotation, 0.5f, -360, 360, "%.1f deg");
            KeyButton("Rect.Scale", {r.Scale, 0, 0});
            pair("Scale", r.Scale, 0.01f, 0, 100);
            PropertyGrid::EndGroup();
        }
        if (changed)
            Changed();
        DrawProperties(*w);
        if (w->Type == UIWidgetType::UIInstance)
            DrawOverrides(*w);
        DrawExposed();
        if (SelectedAnimation() && m_PreviewAssets)
            if (auto runtime = RuntimeOf(w->ID); runtime && runtime->Material().IsValid())
                if (auto bindings = m_PreviewAssets->GetMaterialBindings(runtime->Material());
                    bindings && !bindings->ParameterSlots.empty() && PropertyGrid::BeginGroup("Material parameters"))
                {
                    for (const auto& slot : bindings->ParameterSlots)
                    {
                        glm::vec4 value(0);
                        if (slot.Components > 4 || slot.Block >= bindings->Defaults.size())
                            continue;
                        const auto& bytes = bindings->Defaults[slot.Block].Bytes;
                        if (slot.Offset + slot.Components * sizeof(float) > bytes.size())
                            continue;
                        std::memcpy(&value, bytes.data() + slot.Offset, slot.Components * sizeof(float));
                        const auto property = "Material." + slot.Name;
                        KeyButton(property.c_str(), value);
                        PropertyGrid::Text(slot.Name.c_str(), std::to_string(slot.Components) + " channels");
                    }
                    PropertyGrid::EndGroup();
                }
        ImGui::Spacing();
        if (ImGui::Button(ICON_FA_TRASH "  Delete widget", {-FLT_MIN, 0}))
            DeleteSelected();
    }
} // namespace Kans
