#include "UIDesignerPanel.h"
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <utility>
#include <misc/cpp/imgui_stdlib.h>
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Renderer/RenderView.h"
#include "Kans3D/Renderer/RenderWorld.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Renderer/Resource/RenderAssetCache.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Scene/SceneFields.h"
#include "Kans3D/Text/FontSystem.h"
#include "Kans3D/UI/Import/UIImporter.h"
#include "Kans3D/UI/StringTable.h"
#include "Kans3D/UI/UICursor.h"
#include "Kans3D/UI/UINavigation.h"
#include "Kans3D/UI/UIStyleEdits.h"
#include "../CaptureControls.h"
#include "KansEditorCore/EditorAssetImportService.h"
#include "KansEditorCore/UI/SourceBuild.h"
#include "UI/AssetChoiceRow.h"
#include "UI/CurveEditor.h"
#include "UI/EditorIcons.h"
#include "UI/PropertyGrid.h"
#include "UI/TimelineKeys.h"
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
                case UIWidgetType::ScrollView:
                    return ICON_FA_LIST;
                case UIWidgetType::InputField:
                    return ICON_FA_I_CURSOR;
                case UIWidgetType::BackgroundBlur:
                    return ICON_FA_LAYER_GROUP;
            }
            return ICON_FA_SQUARE;
        }

        const glm::vec4 NewPanelFill {.1f, .1f, .12f, .85f};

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

        uint64_t MaxID(const std::vector<UIWidget>& widgets)
        {
            uint64_t id = 0;
            for (const auto& w : widgets)
                id = std::max({id, w.ID, MaxID(w.Children)});
            return id;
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
        m_Selected     = 0;
        m_Animation.clear();
        m_Recording = m_Playing = m_Sampling = false;
        m_Resolution   = m_Data.ReferenceResolution;
        m_PreviewState = UIVisualState::Normal;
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

    void UIDesignerPanel::ResetHistory()
    {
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
        constexpr uint32_t CanvasDrag = 0xFFFFFFFFu;
        if (m_Drag != Drag::None)
            return CanvasDrag;
        return ImGui::GetCurrentContext() ? ImGui::GetActiveID() : 0u;
    }

    static void UpdateWidgetLinks(UIData& data, const UIWidget& target, const std::string& original, bool deleting)
    {
        std::string path;
        auto        locate = [&](auto&& self, const auto& nodes, const std::string& prefix) -> void {
            for (const auto& w : nodes)
            {
                if (&w == &target)
                    path = prefix + original;
                else
                    self(self, w.Children, prefix + w.Name + "/");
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
                if (path.rfind(childRoot, 0) == 0)
                    for (auto key : {"Fill", "Check", "Handle", "Viewport", "Content", "Placeholder"})
                        rewrite(key, childRoot);
                self(self, w.Children, childRoot);
            }
        };
        update(update, data.Widgets, "");
    }

    void UIDesignerPanel::TrackEdits(bool finish)
    {
        if (!m_Loaded)
            return;
        auto text = DumpUISource(m_Data);
        if (text == m_CommittedText)
        {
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
        }
        m_UndoStack.push_back(std::move(m_Committed));
        if (m_UndoStack.size() > MaxHistory)
            m_UndoStack.erase(m_UndoStack.begin());
        m_RedoStack.clear();
        m_Committed     = m_Data;
        m_CommittedText = std::move(text);
        m_EditHolder    = 0;
        m_Dirty         = m_CommittedText != m_SavedText;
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
        return !m_UndoStack.empty() || (m_Loaded && DumpUISource(m_Data) != m_CommittedText);
    }

    void UIDesignerPanel::Restored()
    {
        m_LayoutDirty = true;
        m_Drag        = Drag::None;
        m_EditHolder  = 0;
        m_Guides.clear();
        if (!Find(m_Selected))
            m_Selected = 0;
        m_Dirty = m_CommittedText != m_SavedText;
    }

    void UIDesignerPanel::Undo()
    {
        EndInteraction(); // An edit in progress becomes the step this takes back.
        if (m_UndoStack.empty())
            return;
        m_RedoStack.push_back(std::move(m_Committed));
        m_Committed = std::move(m_UndoStack.back());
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
        m_UndoStack.push_back(std::move(m_Committed));
        m_Committed = std::move(m_RedoStack.back());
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
        const auto&                  written = std::get<std::string>(text);
        const auto*                  first   = reinterpret_cast<const std::byte*>(written.data());
        const std::vector<std::byte> bytes(first, first + written.size());
        auto                         temporary = m_File;
        temporary += "." + SourceAssetID::Generate().ToString() + ".tmp";
        std::variant<std::monostate, AssetError> stored = WriteProductFile(temporary, bytes);
        if (std::holds_alternative<std::monostate>(stored))
            stored = ReplaceProductCatalog(temporary, m_File);
        if (std::holds_alternative<AssetError>(stored))
        {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            m_Status = "Cannot write " + m_File.filename().u8string();
            return false;
        }
        // Undoing past what was saved makes the document unsaved again.
        m_SavedText = std::get<std::string>(std::move(text));
        m_Dirty     = DumpUISource(m_Data) != m_SavedText;
        m_Status    = BuildSavedSource(m_Service, m_File);
        return true;
    }

    void UIDesignerPanel::Changed()
    {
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
        // Laid out with the fonts the game and the preview use (text that fits its size measures the same).
        m_Layout->SetSafeInsets(m_SafePreview ? m_SafeInsets : glm::vec4(0));
        m_Layout->Update(m_Resolution, &FontSystem::Default(), m_FontResolver);
        return *m_Layout;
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
        std::function<const UIRuntimeWidget*(const std::vector<UIRuntimeWidget>&)> search =
            [&](const std::vector<UIRuntimeWidget>& list) -> const UIRuntimeWidget* {
            for (const auto& w : list)
            {
                if (w.Data.ID == id && w.Key.find(':') == std::string::npos)
                    return &w;
                if (auto* found = search(w.Children))
                    return found;
            }
            return nullptr;
        };
        return search(Layout().Widgets());
    }

    glm::vec4 UIDesignerPanel::ParentBounds(uint64_t id)
    {
        UIWidget* parent = nullptr;
        Find(id, nullptr, &parent);
        if (parent)
            if (const auto* rt = RuntimeOf(parent->ID))
                return rt->Bounds;
        return {0, 0, m_Resolution.x, m_Resolution.y};
    }

    uint64_t UIDesignerPanel::AddWidget(UIWidgetType type)
    {
        UIWidget* parent = Find(m_Selected);
        if (parent && parent->Type == UIWidgetType::BackgroundBlur && !parent->Children.empty())
        {
            m_Status = BlurChildError;
            return 0;
        }
        TrackEdits();
        uint64_t   id    = MaxID(m_Data.Widgets) + 1;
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
                    child.ID              = id + page;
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
                label.ID       = id + 1;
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
                check.ID = id + 1;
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
                track.ID = id + 1;
                track.Rect.AnchorsMin.x = 0;
                track.Rect.AnchorsMax.x = 1;
                track.Properties["BackgroundColor"] = UIEncode(DefaultFill(type));
                auto fill = Make(UIWidgetType::Panel, "Fill", {8, 8});
                fill.ID = id + 2;
                fill.Properties["BackgroundColor"] = UIEncode(glm::vec4(.23f, .51f, .96f, 1));
                auto area = Make(UIWidgetType::Panel, "Area", {0, 0});
                area.ID = id + 3;
                area.Properties["BackgroundColor"] = UIEncode(glm::vec4(0));
                Stretch(area);
                // The handle's centre travels between the half-size insets on either axis.
                area.Rect.Offsets = {8, 14, 8, 14};
                auto handle = Make(UIWidgetType::Panel, "Handle", {16, 28});
                handle.ID = id + 4;
                handle.Properties["BackgroundColor"] = UIEncode(glm::vec4(.82f, .85f, .9f, 1));
                area.Children.push_back(handle);
                w.Children = {track, fill, area};
                break;
            }
            case UIWidgetType::ScrollView: {
                w                 = Make(type, named("ScrollView"), {400, 300});
                w.Properties["Color"] = UIEncode(DefaultFill(type));
                UIWidget viewport = Make(UIWidgetType::Panel, "Viewport", {0, 0});
                viewport.ID       = id + 1;
                Stretch(viewport);
                viewport.Properties["ClipChildren"] = true;
                UIWidget content                    = Make(UIWidgetType::Panel, "Content", {400, 600});
                content.ID                          = id + 2;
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
                placeholder.ID       = id + 1;
                Stretch(placeholder);
                placeholder.Properties["Text"]  = "Enter text...";
                placeholder.Properties["Size"]  = 24;
                placeholder.Properties["Opacity"] = .45f;
                w.Children.push_back(placeholder);
                break;
            }
            case UIWidgetType::UIInstance:
                w = Make(type, named("UI"), {400, 300});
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
        if (ProjectUIStyles()->count(type))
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
        targets.push_back(std::move(w));
        m_Selected = id;
        Changed();
        TrackEdits();
        return id;
    }

    bool UIDesignerPanel::DeleteSelected()
    {
        TrackEdits(); // Each of these edits is an undo step of its own (a canvas drag is one).
        std::vector<UIWidget>* siblings = nullptr;
        UIWidget*              parent   = nullptr;
        UIWidget*              w        = Find(m_Selected, &siblings, &parent);
        if (!w)
            return false;
        UpdateWidgetLinks(m_Data, *w, w->Name, true);
        auto removed = [&](auto&& self, const UIWidget& node, uint64_t id) -> bool {
            if (node.ID == id)
                return true;
            for (auto& child : node.Children)
                if (self(self, child, id))
                    return true;
            return false;
        };
        for (auto& animation : m_Data.Animations)
        {
            auto& tracks = animation.Tracks;
            tracks.erase(std::remove_if(tracks.begin(),
                                        tracks.end(),
                                        [&](const auto& t) { return removed(removed, *w, t.WidgetID); }),
                         tracks.end());
        }
        auto& exposed = m_Data.Exposed;
        exposed.erase(
            std::remove_if(exposed.begin(),
                           exposed.end(),
                           [&](const UIExposedProperty& item) { return removed(removed, *w, item.WidgetID); }),
            exposed.end());
        siblings->erase(siblings->begin() + (w - siblings->data()));
        m_Selected = parent ? parent->ID : 0;
        Changed();
        TrackEdits();
        return true;
    }

    namespace
    {
        std::optional<UIWidget> CopiedWidget;

        std::filesystem::path CopiedFrom;
        void Renumber(UIWidget& widget, uint64_t& next, std::map<uint64_t, uint64_t>& ids, const UIData& data)
        {
            ids.emplace(widget.ID, next);
            widget.ID = next++;
            if (const YAML::Node states = std::as_const(widget.Properties)["States"])
                for (const auto& entry : states)
                    if (const YAML::Node trigger = entry.second["Animation"])
                        if (std::none_of(data.Animations.begin(), data.Animations.end(), [&](const auto& clip) {
                                return clip.Name == trigger.Scalar();
                            }))
                            widget.Properties["States"][entry.first.Scalar()].remove("Animation");
            for (auto& child : widget.Children)
                Renumber(child, next, ids, data);
        }

        // "Button2" becomes the first of "Button3", "Button4", ... that no sibling has.
        std::string FreeWidgetName(const std::vector<UIWidget>& siblings, const std::string& name)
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

    uint64_t UIDesignerPanel::Insert(UIWidget widget, bool copyTracks)
    {
        std::vector<UIWidget>* siblings = nullptr;
        UIWidget*              parent   = nullptr;
        UIWidget*              selected = Find(m_Selected, &siblings, &parent);
        if (parent && parent->Type == UIWidgetType::BackgroundBlur)
        {
            m_Status = BlurChildError;
            return 0;
        }
        TrackEdits();
        auto&                  target   = selected ? *siblings : m_Data.Widgets;
        const auto             at       = selected ? selected - target.data() + 1 : std::ptrdiff_t(target.size());
        uint64_t               next     = MaxID(m_Data.Widgets) + 1;
        const uint64_t         id       = next;
        std::map<uint64_t, uint64_t> ids;
        Renumber(widget, next, ids, m_Data);
        if (copyTracks)
            for (auto& clip : m_Data.Animations)
            {
                const auto count = clip.Tracks.size();
                for (size_t i = 0; i < count; ++i)
                    if (auto found = ids.find(clip.Tracks[i].WidgetID); found != ids.end())
                    {
                        auto track     = clip.Tracks[i];
                        track.WidgetID = found->second;
                        clip.Tracks.push_back(std::move(track));
                    }
            }
        // Beside the original, not hidden exactly on it.
        const auto covers = [&](const UIWidget& w) {
            return w.Rect.AnchorsMin == widget.Rect.AnchorsMin && w.Rect.AnchorsMax == widget.Rect.AnchorsMax &&
                   w.Rect.Position == widget.Rect.Position && w.Rect.Offsets == widget.Rect.Offsets;
        };
        while (std::any_of(target.begin(), target.end(), covers))
        {
            widget.Rect.Position += glm::vec2(20);
            widget.Rect.Offsets += glm::vec4(20, 20, -20, -20);
        }
        widget.Name = FreeWidgetName(target, widget.Name);
        target.insert(target.begin() + at, std::move(widget));
        m_Selected = id;
        Changed();
        TrackEdits();
        return id;
    }

    bool UIDesignerPanel::CopySelected() const
    {
        const UIWidget* selected = const_cast<UIDesignerPanel*>(this)->Find(m_Selected);
        if (selected)
            CopiedWidget = *selected, CopiedFrom = m_File;
        return selected != nullptr;
    }

    uint64_t UIDesignerPanel::Paste() { return CopiedWidget ? Insert(*CopiedWidget, CopiedFrom == m_File) : 0; }

    uint64_t UIDesignerPanel::DuplicateSelected()
    {
        const UIWidget* selected = Find(m_Selected);
        return selected ? Insert(*selected, true) : 0;
    }

    void UIDesignerPanel::HandleClipboardKeys()
    {
        const auto& io = ImGui::GetIO();
        if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || io.WantTextInput || !io.KeyCtrl)
            return;
        if (ImGui::IsKeyPressed(ImGuiKey_C, false))
            CopySelected();
        else if (ImGui::IsKeyPressed(ImGuiKey_X, false) && CopySelected())
            DeleteSelected();
        else if (ImGui::IsKeyPressed(ImGuiKey_V, false))
            Paste();
        else if (ImGui::IsKeyPressed(ImGuiKey_D, false))
            DuplicateSelected();
    }

    void UIDesignerPanel::MoveSelected(glm::vec2 delta, bool resize)
    {
        TrackEdits(); // Each of these edits is an undo step of its own (a canvas drag is one).
        UIWidget* w = Find(m_Selected);
        if (!w || delta == glm::vec2(0))
            return;
        const float scale = std::max(Layout().PixelScale(), 1e-6f);
        const auto  d     = delta / scale;
        if (m_Recording && SelectedAnimation())
        {
            auto runtime = RuntimeOf(w->ID);
            if (!runtime || runtime->Driven)
                return;
            auto rect  = runtime->EffectiveRect();
            auto value = resize ? rect.Size : rect.Position;
            for (int i = 0; i < 2; ++i)
                if (rect.AnchorsMin[i] == rect.AnchorsMax[i])
                    value[i] += d[i];
            if (resize)
                value = glm::max(value, glm::vec2(0));
            KeyProperty(resize ? "Rect.Size" : "Rect.Position", {value, 0, 0});
            return;
        }
        auto&       r     = w->Rect;
        for (int i = 0; i < 2; ++i)
        {
            const bool stretched = r.AnchorsMin[i] != r.AnchorsMax[i];
            if (!resize)
            {
                if (stretched)
                    r.Offsets[i] += d[i], r.Offsets[i + 2] -= d[i];
                else
                    r.Position[i] += d[i];
            }
            else if (stretched)
                r.Offsets[i + 2] -= d[i];
            else
            {
                // The top-left corner stays put: the pivot moves with a share of the growth.
                const float grown = std::max(1.0f, r.Size[i] + d[i]) - r.Size[i];
                r.Size[i] += grown;
                r.Position[i] += grown * r.Pivot[i];
            }
        }
        Changed();
        TrackEdits();
    }

    void UIDesignerPanel::SetAnchors(glm::vec2 anchorMin, glm::vec2 anchorMax)
    {
        TrackEdits(); // Each of these edits is an undo step of its own (a canvas drag is one).
        UIWidget*   w  = Find(m_Selected);
        const auto* rt = w ? RuntimeOf(w->ID) : nullptr;
        if (!w || !rt)
            return;
        const auto      parent = ParentBounds(w->ID);
        const float     scale  = std::max(Layout().PixelScale(), 1e-6f);
        const glm::vec2 parentSize {parent.z - parent.x, parent.w - parent.y};
        const glm::vec2 localMin {rt->Bounds.x - parent.x, rt->Bounds.y - parent.y};
        const glm::vec2 size {rt->Bounds.z - rt->Bounds.x, rt->Bounds.w - rt->Bounds.y};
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
    }

    void UIDesignerPanel::DrawWidgetTree()
    {
        HandleClipboardKeys();
        DrawTree(m_Data.Widgets);
        // Dropping a widget on empty space moves it to the root.
        const ImVec2 rest = ImGui::GetContentRegionAvail();
        ImGui::InvisibleButton("##root", {std::max(rest.x, 1.0f), std::max(rest.y, 1.0f)});
        if (ImGui::IsItemClicked())
            m_Selected = 0;
        if (ImGui::BeginDragDropTarget())
        {
            if (const auto* payload = ImGui::AcceptDragDropPayload("ui_widget"))
                m_Drop = std::make_pair(*static_cast<const uint64_t*>(payload->Data), uint64_t(0));
            ImGui::EndDragDropTarget();
        }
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
        TrackEdits(); // A step of its own.
        UIWidget moved = std::move(*dragged);
        siblings->erase(siblings->begin() + (dragged - siblings->data()));
        // Found again by its ID: the erase moved the widgets after the dragged one.
        if (UIWidget* target = parent ? Find(parent) : nullptr)
            target->Children.push_back(std::move(moved));
        else
            m_Data.Widgets.push_back(std::move(moved));
        Changed();
        TrackEdits();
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
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Preview resolution (the asset's layout adapts to it)");
        ImGui::SameLine();
        ImGui::Checkbox(ICON_FA_MAGNET, &m_Snap);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Snap to whole pixels and to the parent's edges and centre");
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
        UpdateSavedStatus(m_Service, m_File, m_Status);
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
        ImGui::SetNextItemWidth(EditorTheme::Px(100.0f));
        ImGui::BeginDisabled(!states);
        if (ImGui::BeginCombo("##state", names[states ? int(m_PreviewState) : 0]))
        {
            for (int i = 0; i < 5; ++i)
                if (ImGui::Selectable(names[i], int(m_PreviewState) == i))
                    SetPreviewState(UIVisualState(i)); // A look to preview, not an edit of the asset.
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip(states ? "Show the selected widget in this state (preview only, not saved)" :
                                       "The selected widget has no Normal / Hover / Pressed / Disabled looks");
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
        const float        width = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 2) / 3;
        for (size_t i = 0; i < std::size(types); ++i)
        {
            if (i % 3)
                ImGui::SameLine();
            const std::string label = std::string(TypeIcon(types[i])) + "##add" + std::to_string(i);
            if (ImGui::Button(label.c_str(), {width, ImGui::GetFrameHeight() * 1.3f}))
                AddWidget(types[i]);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", TypeName(types[i]));
        }
    }

    void UIDesignerPanel::DrawTree(std::vector<UIWidget>& widgets)
    {
        std::optional<std::pair<uint64_t, int>> move; // Widget and direction among its siblings.
        uint64_t (UIDesignerPanel::*edit)() = nullptr;    // Done after the loop: it adds widgets to the list.
        for (auto& w : widgets)
        {
            ImGui::PushID(reinterpret_cast<const void*>(uintptr_t(w.ID)));
            ImGuiTreeNodeFlags flags =
                ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_DefaultOpen;
            if (w.Children.empty())
                flags |= ImGuiTreeNodeFlags_Leaf;
            if (w.ID == m_Selected)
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
                m_Selected = w.ID;
            if (ImGui::BeginDragDropSource())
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
                m_Selected = w.ID;
                if (ImGui::MenuItem(ICON_FA_ARROW_UP "  Move up"))
                    move = {w.ID, -1};
                if (ImGui::MenuItem(ICON_FA_ARROW_DOWN "  Move down"))
                    move = {w.ID, 1};
                ImGui::Separator();
                if (ImGui::MenuItem(ICON_FA_CLONE "  Duplicate", "Ctrl+D"))
                    edit = &UIDesignerPanel::DuplicateSelected;
                if (ImGui::MenuItem(ICON_FA_COPY "  Copy", "Ctrl+C"))
                    CopySelected();
                if (ImGui::MenuItem(ICON_FA_PASTE "  Paste", "Ctrl+V", false, CopiedWidget.has_value()))
                    edit = &UIDesignerPanel::Paste;
                ImGui::Separator();
                if (ImGui::MenuItem(ICON_FA_TRASH "  Delete", "Del"))
                    move = {w.ID, 0};
                ImGui::EndPopup();
            }
            if (open)
            {
                DrawTree(w.Children);
                ImGui::TreePop();
            }
            ImGui::PopID();
            if (move || edit)
                break;
        }
        if (edit)
            (this->*edit)();
        if (!move)
            return;
        auto [id, direction] = *move;
        if (direction == 0)
        {
            m_Selected = id;
            DeleteSelected();
            return;
        }
        std::vector<UIWidget>* siblings = nullptr;
        if (UIWidget* w = Find(id, &siblings))
        {
            const long index = long(w - siblings->data()), to = index + direction;
            if (to >= 0 && to < long(siblings->size()))
                std::swap((*siblings)[size_t(index)], (*siblings)[size_t(to)]), Changed();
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
        if (m_Data.ScaleMode == UIScaleMode::ConstantPixelSize)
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
        if (m_PreviewState != UIVisualState::Normal && SelectionHasStates())
            if (const auto* w = RuntimeOf(m_Selected))
                options.StateOverride = UIStateOverride {w->Path, m_PreviewState};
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
        const float  zoom = std::max(0.01f, std::min((avail.x - 24) / m_Resolution.x, (avail.y - 24) / m_Resolution.y));
        const ImVec2 origin {start.x + (avail.x - m_Resolution.x * zoom) * 0.5f,
                             start.y + (avail.y - m_Resolution.y * zoom) * 0.5f};
        m_Canvas         = {origin, zoom, avail};
        const ImVec2 end = ToScreen(m_Resolution);
        draw->AddRectFilled(origin, end, Color(p.Inset));
        const auto& layout = Layout();

        ImGui::SetCursorScreenPos(start);
        ImGui::InvisibleButton("##surface", {std::max(avail.x, 1.0f), std::max(avail.y, 1.0f)});
        const bool      hovered = ImGui::IsItemHovered();
        const glm::vec2 mouse {(io.MousePos.x - origin.x) / zoom, (io.MousePos.y - origin.y) / zoom};
        // The topmost visible widget under the mouse (children draw over their parents).
        m_Hovered                                                     = 0;
        std::function<void(const std::vector<UIRuntimeWidget>&)> pick = [&](const std::vector<UIRuntimeWidget>& list) {
            for (const auto& w : list)
            {
                if (!w.Data.Visible || w.Key.find(':') != std::string::npos)
                    continue;
                if (mouse.x >= w.Bounds.x && mouse.y >= w.Bounds.y && mouse.x <= w.Bounds.z && mouse.y <= w.Bounds.w)
                    m_Hovered = w.Data.ID;
                pick(w.Children);
            }
        };
        if (hovered)
            pick(layout.Widgets());
        const auto* selected = RuntimeOf(m_Selected);
        const float handle   = EditorTheme::Px(4.0f);
        ImVec2      corner {};
        if (selected)
            corner = ToScreen({selected->Bounds.z, selected->Bounds.w});
        const bool overCorner = selected && std::abs(io.MousePos.x - corner.x) <= handle * 2 &&
                                std::abs(io.MousePos.y - corner.y) <= handle * 2;
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            if (overCorner)
                m_Drag = Drag::Resize;
            else
            {
                m_Selected = m_Hovered;
                m_Drag     = m_Hovered ? Drag::Move : Drag::None;
            }
            m_DragLast = mouse;
            m_DragRest = {0, 0};
        }
        if (overCorner || m_Drag == Drag::Resize)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
        m_Guides.clear();
        if (m_Drag != Drag::None)
        {
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
                m_Drag = Drag::None;
            else if (mouse != m_DragLast)
            {
                glm::vec2 raw  = mouse - m_DragLast + m_DragRest;
                glm::vec2 step = m_Snap ? glm::round(raw) : raw;
                m_DragRest     = raw - step;
                m_DragLast     = mouse;
                MoveSelected(step, m_Drag == Drag::Resize);
                // Guides: an edge or the centre near the parent's edges or centre snaps to them.
                if (m_Snap && m_Drag == Drag::Move)
                    if (const auto* rt = RuntimeOf(m_Selected))
                    {
                        const auto parent = ParentBounds(m_Selected);
                        glm::vec2  adjust {0};
                        for (int axis = 0; axis < 2; ++axis)
                        {
                            const float lo = rt->Bounds[axis], hi = rt->Bounds[axis + 2];
                            const float plo = parent[axis], phi = parent[axis + 2];
                            const float mine[] {lo, (lo + hi) * 0.5f, hi}, theirs[] {plo, (plo + phi) * 0.5f, phi};
                            float       best = 6.0f / zoom;
                            for (float m : mine)
                                for (float t : theirs)
                                    if (std::abs(t - m) < best)
                                    {
                                        best                 = std::abs(t - m);
                                        adjust[axis]         = t - m;
                                        const glm::vec4 line = axis == 0 ? glm::vec4(t, parent.y, t, parent.w) :
                                                                           glm::vec4(parent.x, t, parent.z, t);
                                        if (m_Guides.size() <= size_t(axis))
                                            m_Guides.resize(size_t(axis) + 1);
                                        m_Guides[size_t(axis)] = line;
                                    }
                        }
                        if (adjust != glm::vec2(0))
                        {
                            MoveSelected(adjust);
                            m_DragRest -= adjust;
                        }
                    }
            }
        }
        HandleClipboardKeys();
        // Keyboard: arrows nudge (Shift: 10 px), Delete removes.
        if (ImGui::IsWindowFocused() && m_Selected)
        {
            const float step = io.KeyShift ? 10.0f : 1.0f;
            glm::vec2   nudge {0};
            if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow))
                nudge.x -= step;
            if (ImGui::IsKeyPressed(ImGuiKey_RightArrow))
                nudge.x += step;
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
                nudge.y -= step;
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
                nudge.y += step;
            if (nudge != glm::vec2(0))
                MoveSelected(nudge);
            if (ImGui::IsKeyPressed(ImGuiKey_Delete))
                DeleteSelected();
        }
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
        if (const auto hover = ScreenRect(m_Hovered); hover && m_Hovered != m_Selected)
            draw->AddRect({hover->x, hover->y}, {hover->z, hover->w}, Color(p.Accent, 0.5f));
        if (const auto* sel = RuntimeOf(m_Selected))
        {
            const ImVec2 a = ToScreen({sel->Bounds.x, sel->Bounds.y});
            const ImVec2 b = ToScreen({sel->Bounds.z, sel->Bounds.w});
            draw->AddRect(a, b, Color(p.Accent), 0, 0, 2.0f);
            for (ImVec2 c : {a, ImVec2(b.x, a.y), ImVec2(a.x, b.y), b})
                draw->AddRectFilled({c.x - handle, c.y - handle},
                                    {c.x + handle, c.y + handle},
                                    Color(c.x == b.x && c.y == b.y ? p.Accent : p.Text));
            if (sel->Interactable && !m_ShowTip && !m_ShowPopup)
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
            const ImVec2 pivot {a.x + (b.x - a.x) * r.Pivot.x, a.y + (b.y - a.y) * r.Pivot.y};
            draw->AddCircle(pivot, handle * 1.2f, Color(p.Warning), 0, 2.0f);
            const auto parent = ParentBounds(m_Selected);
            for (glm::vec2 anchor : {r.AnchorsMin,
                                     r.AnchorsMax,
                                     glm::vec2(r.AnchorsMin.x, r.AnchorsMax.y),
                                     glm::vec2(r.AnchorsMax.x, r.AnchorsMin.y)})
            {
                const ImVec2 at = ToScreen({parent.x + (parent.z - parent.x) * anchor.x,
                                            parent.y + (parent.w - parent.y) * anchor.y});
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
            if (choice.ID == id)
                current = AssetChoiceImport::Get().Label(choice);
        bool changed = false;
        ImGui::PushID(label);
        if (ImGui::BeginCombo("##asset", current.c_str(), ImGuiComboFlags_HeightLarge))
        {
            Picker::Filter();
            if (Picker::None("(none)", value.empty()))
                value.clear(), changed = true;
            for (const auto& choice : m_Choices)
                if (choice.Type == type && Picker::Matches(choice.Name) && AssetChoiceRow(choice, choice.ID == id))
                    value = choice.ID.ToString(), changed = true;
            ImGui::EndCombo();
        }
        if (type == AssetType::UIStyle && ImGui::BeginPopupContextItem("##styleMenu"))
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
                    if (!UIProperty<std::string>(*parent, "Style", "").empty() || defaults->count(parent->Type))
                        owner = parent;
                    break;
                }
                Find(parent->ID, nullptr, &parent);
            }
        }
        const auto project = defaults->find(owner->Type);
        const AssetID styleID = AssetID::FromString(UIProperty<std::string>(*owner, "Style", ""));
        const AssetID projectID = project == defaults->end() ? AssetID() : project->second;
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
        const auto flag = [&](const char* name, bool fallback) {
            if (styledRow(name, name, nullptr, YAML::Node(fallback)))
                return;
            bool value = UIProperty<bool>(w, name, fallback);
            if (PropertyGrid::Checkbox(name, value, &fallback))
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
                // The colour of a panel tints its picture: the dark one of a new panel would hide it.
                if (w.Type == UIWidgetType::Panel && std::string(name) == "Texture" && !value.empty() &&
                    !props["Texture"].IsDefined())
                    if (const auto tint = UIVec4(props["BackgroundColor"]); tint == NewPanelFill || tint.a == 0)
                        props["BackgroundColor"] = UIEncode(glm::vec4(1));
                if (value.empty())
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
                    auto picture = m_PreviewAssets->GetAssetManager().Request<TextureAsset>(cursorID);
                    if (picture.State == AssetLoadState::Failed ||
                        (picture.IsReady() && !ValidCursor(picture.Asset->GetData(), hotspot)))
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
                asset("GamepadTexture", AssetType::Texture, "Gamepad picture");
            styledRow("Material", "Material", nullptr, YAML::Node(""));
            bool pictured = !UIProperty<std::string>(w, "Texture", "").empty();
            if (const auto states = std::as_const(props)["States"])
                for (const auto& state : states)
                    pictured |= state.second["Texture"].IsDefined();
            if (!pictured && !style && !projectStyle)
                return;
            choice("DrawMode", {"Simple", "Sliced", "Tiled"});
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
                        for (int j = 0; items && j < int(items.size()); ++j)
                        {
                            ImGui::PushID(j);
                            bool key = items[j].IsMap() && items[j]["TextKey"] && !items[j]["TextKey"].Scalar().empty();
                            std::string value = items[j].IsMap() ?
                                                    items[j][key ? "TextKey" : "Text"].as<std::string>("") :
                                                    items[j].Scalar();
                            if (PropertyGrid::Row("Item") && ImGui::InputText("##item", &value))
                            {
                                if (key)
                                    props["Items"][j]["TextKey"] = value;
                                else
                                    props["Items"][j] = value;
                                changed = true;
                            }
                            bool action = false;
                            if (PropertyGrid::Row("Key"))
                            {
                                if (ImGui::Checkbox("##key", &key))
                                {
                                    YAML::Node replacement;
                                    if (key)
                                        replacement["TextKey"] = value;
                                    else
                                        replacement = value;
                                    props["Items"][j] = replacement;
                                    changed           = true;
                                }
                                ImGui::SameLine();
                                int dest = j;
                                if (ImGui::SmallButton(ICON_FA_ARROW_UP) && j > 0)
                                    --dest;
                                ImGui::SameLine();
                                if (ImGui::SmallButton(ICON_FA_ARROW_DOWN) && j + 1 < int(items.size()))
                                    ++dest;
                                ImGui::SameLine();
                                bool erase = ImGui::SmallButton(ICON_FA_TRASH);
                                if (dest != j || erase)
                                {
                                    YAML::Node next(YAML::NodeType::Sequence);
                                    for (int k = 0; k < int(items.size()); ++k)
                                        if (!erase || k != j)
                                            next.push_back(YAML::Clone(items[k == j ? dest : k == dest ? j : k]));
                                    props["Items"] = next;
                                    changed = action = true;
                                }
                            }
                            ImGui::PopID();
                            if (action)
                                break;
                        }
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
        auto clip = SelectedAnimation();
        if (!clip || !Find(m_Selected))
            return;
        auto& tracks = clip->Tracks;
        auto  it     = std::find_if(tracks.begin(), tracks.end(), [&](const UIAnimationTrack& t) {
            return t.WidgetID == m_Selected && t.Property == property;
        });
        if (it == tracks.end())
        {
            tracks.push_back({m_Selected, property, {}});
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
        TrackEdits();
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
                m_Selected   = track.WidgetID;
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

    void UIDesignerPanel::DrawDetails()
    {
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
