#include "kspch.h"
#include <charconv>
#include <cmath>
#include <mutex>
#include <set>
#include "Kans3D/Animation/SpriteAnimation.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Asset/Runtime/TextureData.h"
#include "Kans3D/Core/Log/Log.h"
#include "UIInput.h"
#include "UIInstance.h"
#include "UIStyleEdits.h"
namespace Kans
{
    YAML::Node UIInstance::Value(const std::string& path) const
    {
        auto w = Find(path);
        if (!w)
            return {};
        if (w->List || w->Data.Type == UIWidgetType::Dropdown || w->Data.Type == UIWidgetType::Tabs)
            return YAML::Node(w->Selection());
        const char* key = w->Data.Type == UIWidgetType::Toggle ? "IsOn" :
                          (w->Data.Type == UIWidgetType::Slider || w->Data.Type == UIWidgetType::ProgressBar) ?
                                                                 "Value" :
                          w->Data.Type == UIWidgetType::ScrollView ? "ScrollPosition" :
                                                                     "Text";
        return YAML::Clone(w->Data.Properties[key]);
    }
    bool UIInstance::SetValue(const std::string& path, const YAML::Node& value)
    try
    {
        auto w = MutableFind(path);
        if (!w)
            return false;
        if (w->List || w->Data.Type == UIWidgetType::Dropdown || w->Data.Type == UIWidgetType::Tabs)
        {
            if (value.IsSequence() && w->Data.Type != UIWidgetType::Tabs)
                return ApplyProperty(path, "Items", value) &&
                       ApplyProperty(path, "ItemCount", YAML::Node(int(value.size())));
            int index = value.as<int>();
            if (index < -1)
                return false;
            index = std::min(index, w->ItemCount() - 1);
            if (w->Data.Type == UIWidgetType::Tabs && index >= 0 &&
                (!w->Children[index].Data.Enabled || !w->Children[index].Data.Visible))
                return false;
            return ApplyProperty(path, "SelectedIndex", YAML::Node(index));
        }
        if (w->Data.Type == UIWidgetType::ProgressBar)
        {
            const float low    = UIProperty<float>(w->Data, "Min", 0);
            const float high   = std::max(low, UIProperty<float>(w->Data, "Max", 1));
            const float number = value.as<float>();
            return std::isfinite(number) && ApplyProperty(path, "Value", YAML::Node(std::clamp(number, low, high)));
        }
        if (w->Data.Type == UIWidgetType::Slider)
        {
            float min = UIProperty<float>(w->Data, "Min", 0), max = std::max(min, UIProperty<float>(w->Data, "Max", 1));
            float v = value.as<float>();
            if (!std::isfinite(v))
                return false;
            if (UIProperty<bool>(w->Data, "WholeNumbers", false))
                v = std::round(v);
            v = glm::clamp(v, min, max);
            if (!ApplyProperty(path, "Value", YAML::Node(v)))
                return false;
            float t        = max > min ? (v - min) / (max - min) : 0;
            auto  dir      = UIProperty<std::string>(w->Data, "Direction", "LeftToRight");
            bool  vertical = dir == "BottomToTop" || dir == "TopToBottom";
            bool  reverse  = dir == "RightToLeft" || dir == "BottomToTop";
            for (auto key : {"Fill", "Handle"})
            {
                auto name = UIProperty<std::string>(w->Data, key, "");
                if (name.empty())
                    continue;
                auto child = MutableFind(path + '/' + name);
                if (!child)
                    child = MutableFind(name);
                if (!child)
                    continue;
                auto r = child->Data.Rect;
                int  a = vertical ? 1 : 0;
                if (std::string(key) == "Handle")
                {
                    r.AnchorsMin[a] = r.AnchorsMax[a] = reverse ? 1 - t : t;
                    r.Position[a]                     = 0;
                }
                else
                {
                    r.AnchorsMin[a] = reverse ? 1 - t : 0;
                    r.AnchorsMax[a] = reverse ? 1 : t;
                    r.Offsets[a] = r.Offsets[a + 2] = 0;
                    r.Size[a]                       = 0;
                }
                SetRect(child->Path, r);
            }
            return true;
        }
        if (w->Data.Type == UIWidgetType::Toggle)
        {
            bool on = value.as<bool>();
            if (on)
            {
                auto group = UIProperty<std::string>(w->Data, "Group", "");
                std::function<void(const std::vector<UIRuntimeWidget>&)> visit = [&](auto& nodes) {
                    for (auto& c : nodes)
                    {
                        if (c.Path != path && c.Data.Type == UIWidgetType::Toggle && !group.empty() &&
                            UIProperty<std::string>(c.Data, "Group", "") == group)
                            ApplyProperty(c.Path, "IsOn", YAML::Node(false));
                        visit(c.Children);
                    }
                };
                visit(m_Widgets);
            }
            return ApplyProperty(path, "IsOn", YAML::Node(on));
        }
        if (w->Data.Type == UIWidgetType::ScrollView)
            return ApplyProperty(
                path, "ScrollPosition", UIEncode(glm::clamp(UIVec2(value), glm::vec2(0), glm::vec2(1))));
        return SetText(path, value.as<std::string>());
    }
    catch (const std::exception&)
    {
        return false;
    }
    int UIRuntimeWidget::ItemCount() const
    {
        if (Data.Type == UIWidgetType::Tabs)
            return int(Children.size());
        const YAML::Node items = Data.Properties["Items"];
        return UIProperty<int>(Data, "ItemCount", items ? int(items.size()) : 0);
    }
    int UIRuntimeWidget::Selection() const
    {
        const int count = ItemCount();
        int       index = UIProperty<int>(Data, "SelectedIndex", List ? -1 : 0);
        if (Data.Type != UIWidgetType::Tabs)
            return std::min(index, count - 1);
        auto available = [&](int j) { return Children[j].Data.Visible && Children[j].Data.Enabled; };
        if (index >= 0 && index < count && available(index))
            return index;
        for (int j = 0; j < count; ++j)
            if (available(j))
                return j;
        return -1;
    }
    glm::vec2 UIRuntimeWidget::ListPosition() const
    {
        const double extent = List ? double(List->Height) * List->Count - Size.y : 0;
        return {0, extent > 0 ? float(List->Offset / extent) : 0};
    }
    std::string UIRuntimeWidget::ItemText(int index) const
    {
        const YAML::Node items = Data.Properties["Items"];
        if (!items || index < 0 || size_t(index) >= items.size())
            return {};
        const YAML::Node item = items[index];
        return item.IsScalar() ? item.Scalar() : item["Text"].as<std::string>("");
    }
    bool UIInstance::ScrollTo(const std::string& path, int index)
    {
        auto w = MutableFind(path);
        if (!w || !w->List || index < 0 || index >= (w->List->First < 0 ? w->ItemCount() : w->List->Count))
            return false;
        w->List->Pending = index;
        return true;
    }
    void UIInstance::UpdateRows(UIRuntimeWidget& w, float scale)
    {
        auto& state = *w.List;
        if (state.First < 0)
        {
            state.Count     = w.ItemCount();
            state.RowHeight = UIProperty<float>(w.Data, "RowHeight", 32);
            state.Template  = AssetID::FromString(UIProperty<std::string>(w.Data, "ItemTemplate", ""));
        }
        const int    count    = state.Count;
        const float  height   = state.RowHeight * scale;
        const double viewport = w.Size.y;
        if (!(height > 0) || !std::isfinite(height))
            return;
        if (state.Position)
        {
            state.Offset = *state.Position * std::max(0., count * double(height) - viewport);
            state.Position.reset();
        }
        if (state.Pending >= 0)
        {
            double top    = double(state.Pending) * height;
            state.Offset  = std::clamp(state.Offset, std::min(top, top + height - viewport), top);
            state.Pending = -1;
        }
        state.Offset = std::clamp(state.Offset, 0., std::max(0., count * double(height) - viewport));
        int first    = int(std::floor(state.Offset / height));
        int end      = w.Visible && w.Size.x > 0 && viewport > 0 ?
                           int(std::min(double(count), std::ceil((state.Offset + viewport) / height))) :
                           first;
        if (w.Transform[1][0] == 0 && w.Transform[1][1] > 0)
        {
            const double y      = w.Transform[3][1];
            const double top    = std::clamp((w.Clip.y - y) / w.Transform[1][1], 0., viewport);
            const double bottom = std::clamp((w.Clip.w - y) / w.Transform[1][1], 0., viewport);
            first = std::max(first, int(std::min(double(count), std::floor((state.Offset + top) / height))));
            end   = std::max(first,
                           std::min(end, int(std::min(double(count), std::ceil((state.Offset + bottom) / height)))));
            if (top >= bottom || w.Bounds.z <= w.Clip.x || w.Bounds.x >= w.Clip.z)
                end = first;
        }
        auto&      rows    = w.Children;
        const auto id      = state.Template;
        auto       source  = id.IsValid() && m_Resolver ? m_Resolver(id) : nullptr;
        bool       changed = source != state.Source;
        for (const auto& [dependency, previous] : state.Dependencies)
            changed |= m_Resolver(dependency) != previous;
        if (changed)
        {
            ++m_RenderRevision;
            state.Dependencies.clear();
            state.Source   = source;
            state.Rejected = false;
            state.First    = -1;
            rows.clear();
        }
        if (state.Rejected || (id.IsValid() && !source))
            return;
        if (end - first > 100000)
        {
            if (!rows.empty())
                ++m_RenderRevision;
            rows.clear();
            if (!std::exchange(state.OverLimit, true) && Log::GetCoreLogger())
                CORE_WARN("List {} exceeds the expanded UI widget limit with {} visible rows", w.Path, end - first);
            return;
        }
        state.OverLimit = false;
        bool grew       = false;
        while (int(rows.size()) < end - first)
        {
            UIRuntimeWidget row;
            row.Data.Type              = source ? UIWidgetType::Panel : UIWidgetType::Text;
            row.Data.Name              = "Row" + std::to_string(rows.size());
            row.Path                   = w.Path + "/" + row.Data.Name;
            row.Data.Rect.Pivot        = {0, 0};
            row.Data.Rect.AnchorsMax.x = 1;
            if (!source && w.Data.Properties["Items"])
            {
                row.Data.Properties["VerticalAlignment"] = "Center";
                row.Data.Properties["Overflow"]          = "Ellipsis";
                const YAML::Node props                   = w.Data.Properties;
                for (auto name : {"Font", "Size", "TextColor"})
                    if (props[name])
                        row.Data.Properties[std::string(name) == "TextColor" ? "Color" : name] =
                            YAML::Clone(props[name]);
            }
            if (source)
            {
                UIInstance entry(source, m_Resolver);
                entry.m_StyleResolver = m_StyleResolver;
                entry.m_Defaults      = m_Defaults;
                auto       loaded = entry.Refresh();
                if (auto error = std::get_if<AssetError>(&loaded))
                {
                    if (Log::GetCoreLogger())
                        CORE_WARN("List template {}: {}", w.Path, error->Message);
                    return;
                }
                state.Dependencies = entry.m_Sources;
                m_Styles.insert(entry.m_Styles.begin(), entry.m_Styles.end());
                bool nested        = false;
                auto prefix        = [&](auto&& self, auto& nodes) -> void {
                    for (auto& child : nodes)
                    {
                        nested |= child.List.has_value();
                        child.Path = row.Path + "/" + child.Path;
                        self(self, child.Children);
                    }
                };
                prefix(prefix, entry.m_Widgets);
                if (nested)
                {
                    state.Rejected = true;
                    if (Log::GetCoreLogger())
                        CORE_WARN("List template {} cannot contain another List View", w.Path);
                    return;
                }
                row.Children = std::move(entry.m_Widgets);
            }
            rows.emplace_back(std::move(row));
            grew = true;
        }
        if (int(rows.size()) > end - first)
            ++m_RenderRevision;
        while (int(rows.size()) > end - first)
            rows.pop_back();
        if (state.First != first || state.Height != height || grew)
            ++m_RenderRevision;
        for (size_t slot = 0; slot < rows.size(); ++slot)
        {
            auto&     row   = rows[slot];
            const int index = first + (int(slot) + int(rows.size()) - first % int(rows.size())) % int(rows.size());
            if (row.RowIndex != index || state.First < 0)
            {
                static std::atomic<uint64_t> binding {0};
                char                         number[24];
                auto                         digits = std::to_chars(number, number + sizeof(number), ++binding);
                auto                         rekey  = [&](auto&& self, auto& widget) -> void {
                    m_Changes.erase(widget.Key);
                    widget.Key.clear();
                    widget.Key.append("runtime:row:");
                    widget.Key.append(number, digits.ptr);
                    widget.Key += ':';
                    widget.Key += widget.Path;
                    for (auto& child : widget.Children)
                        self(self, child);
                };
                rekey(rekey, row);
                row.RowIndex     = index;
                row.NeedsBinding = true;
                if (!source)
                {
                    const YAML::Node items = w.Data.Properties["Items"];
                    if (items || row.Data.Properties["Text"])
                    {
                        auto text = w.ItemText(index);
                        if (items && size_t(index) < items.size() && items[index].IsMap())
                            text = Translate(w, items[index]["TextKey"].as<std::string>(""), text);
                        row.Data.Properties["Text"] = text;
                        if (row.Authored && !row.Authored.is(row.Data.Properties))
                        {
                            row.Authored["Text"] = text;
                            row.Looks.clear();
                        }
                        row.LayoutDirty = true;
                    }
                }
            }
            auto&       rect = row.Data.Rect;
            const float y    = float((double(index) * height - state.Offset) / scale);
            if (rect.Position.y != y || state.Height != height || grew)
            {
                rect.Position.y = y;
                rect.Size.y     = height / scale;
                row.RectDirty   = true;
                ++m_RenderRevision;
            }
        }
        state.First  = first;
        state.Height = height;
        if (grew)
            BindStyles();
    }
    namespace
    {
        std::mutex EditLock;
        std::map<AssetID, Ref<const UIStyle>> Drafts;
    }
    void PublishUIStyleEdit(AssetID id, Ref<const UIStyle> draft)
    {
        std::lock_guard<std::mutex> lock(EditLock);
        if (draft)
            Drafts[id] = std::move(draft);
        else
            Drafts.erase(id);
    }
    Ref<const UIStyle> EditedUIStyle(AssetID id)
    {
        std::lock_guard<std::mutex> lock(EditLock);
        auto it = Drafts.find(id);
        return it != Drafts.end() ? it->second : nullptr;
    }

    void UIInstance::SetStyles(UIStyleResolver resolver, std::map<UIWidgetType, AssetID> defaults)
    {
        m_StyleResolver = std::move(resolver);
        m_ProjectStyles = defaults.empty() ? ProjectUIStyles() : nullptr;
        m_Defaults      = m_ProjectStyles ? *m_ProjectStyles : UIStyleDefaults {std::move(defaults)};
        m_Styles.clear();
        BindStyles();
        ++m_RenderRevision;
    }

    void UIInstance::LoadStyle(AssetID id)
    {
        if (!id.IsValid() || m_Styles.count(id))
            return;
        auto draft = m_StyleResolver ? EditedUIStyle(id) : nullptr;
        m_Styles.emplace(id, draft || !m_StyleResolver ? draft : m_StyleResolver(id));
    }

    void UIInstance::BindStyles(UIRuntimeWidget* target)
    {
        auto bind = [&](auto&& self, UIRuntimeWidget* nodes, size_t count) -> void {
            for (size_t index = 0; index < count; ++index)
            {
                auto& w = nodes[index];
                if (!w.Authored)
                    w.Authored.reset(w.Data.Properties);
                const YAML::Node own = w.Authored;
                if (w.Data.Type == UIWidgetType::Image && own["SpriteAnimation"])
                    w.SpriteLibrary = AssetID::FromString(own["SpriteAnimation"].Scalar());
                if (own["Texture"])
                    w.PictureID = AssetID::FromString(own["Texture"].Scalar());
                if (own["CursorTexture"])
                    w.CursorTexture = AssetID::FromString(own["CursorTexture"].Scalar());
                if (w.Data.Type == UIWidgetType::Image)
                    w.GamepadTexture = AssetID::FromString(UIProperty<std::string>(w.Data, "GamepadTexture", ""));
                if (own["Material"] ||
                    (own["States"] && own["States"]["Normal"] && own["States"]["Normal"]["Material"]))
                    w.VisualState = "Normal";
                w.Interactive = w.Data.Type != UIWidgetType::ProgressBar &&
                                w.Data.Type != UIWidgetType::BackgroundBlur &&
                                (UIInteractive(w.Data.Type) || UIProperty<bool>(w.Data, "Interactable", false));
                w.Interactable = w.Data.Type != UIWidgetType::ProgressBar &&
                                 w.Data.Type != UIWidgetType::BackgroundBlur &&
                                 UIProperty<bool>(w.Data, "Interactable", UIInteractive(w.Data.Type));
                w.StyleID = AssetID::FromString(UIProperty<std::string>(w.Data, "Style", ""));
                auto it     = m_Defaults.Widgets.find(w.Data.Type);
                w.ProjectID = it == m_Defaults.Widgets.end() ? AssetID() : it->second;
                if (own["ItemStyle"])
                    w.ItemStyle = AssetID::FromString(own["ItemStyle"].Scalar());
                if (own["TooltipStyle"])
                    w.TooltipStyle = AssetID::FromString(own["TooltipStyle"].Scalar());
                for (auto id : {w.StyleID, w.ProjectID, w.ItemStyle, w.TooltipStyle})
                    LoadStyle(id);
                w.Looks.clear();
                for (auto& part : w.Captions)
                    part.Looks.clear();
                self(self, w.Children.data(), w.Children.size());
            }
        };
        if (!target)
            for (auto& part : m_Overlay)
                part.Looks.clear();
        bind(bind, target ? target : m_Widgets.data(), target ? 1 : m_Widgets.size());
        ResolveLabels(true, target);
        UpdateInteraction(0, {}, {}, {}, true, nullptr, false, target);
    }

    bool UIInstance::RefreshStyles()
    {
        if (!m_StyleResolver)
            return false;
        const auto defaults = m_ProjectStyles ? ProjectUIStyles() : nullptr;
        const bool defaultsChanged = defaults != m_ProjectStyles;
        if (defaultsChanged)
        {
            m_ProjectStyles = defaults;
            m_Defaults = *defaults;
        }
        std::set<AssetID> changed;
        for (auto& [id, old] : m_Styles)
        {
            auto next = EditedUIStyle(id);
            if (!next)
                next = m_StyleResolver(id);
            if (next != old)
            {
                old = next;
                changed.insert(id);
            }
        }
        if (!defaultsChanged && changed.empty())
            return false;
        bool affected = defaultsChanged || changed.count(m_Defaults.Item) || changed.count(m_Defaults.Tooltip);
        std::set<AssetID> used {m_Defaults.Item, m_Defaults.Tooltip};
        for (auto& node : m_Overlay)
            node.Looks.clear();
        auto invalidate = [&](auto&& self, std::vector<UIRuntimeWidget>& nodes, bool inherited) -> void {
            for (auto& w : nodes)
            {
                bool local = false;
                if (defaultsChanged)
                {
                    auto       it = m_Defaults.Widgets.find(w.Data.Type);
                    const auto id = it == m_Defaults.Widgets.end() ? AssetID() : it->second;
                    local = id != w.ProjectID;
                    w.ProjectID = id;
                    if (id.IsValid() && !m_Styles.count(id))
                    {
                        auto draft = EditedUIStyle(id);
                        m_Styles.emplace(id, draft ? draft : m_StyleResolver(id));
                    }
                }
                used.insert(w.ItemStyle);
                used.insert(w.TooltipStyle);
                affected |= changed.count(w.ItemStyle) || changed.count(w.TooltipStyle);
                for (auto& node : w.Captions)
                    node.Looks.clear();
                used.insert(w.StyleID);
                used.insert(w.ProjectID);
                local |= changed.count(w.StyleID) || changed.count(w.ProjectID);
                affected |= local;
                if (local || (inherited && w.Data.Type == UIWidgetType::Text && !w.StyleID.IsValid()))
                    w.Looks.clear();
                self(self, w.Children, w.Data.Type == UIWidgetType::UIInstance ? false :
                     UIInteractive(w.Data.Type) && w.Data.Type != UIWidgetType::ScrollView ? local : inherited);
            }
        };
        invalidate(invalidate, m_Widgets, false);
        for (auto it = m_Styles.begin(); it != m_Styles.end();)
            if (!used.count(it->first))
                it = m_Styles.erase(it);
            else
                ++it;
        if (!affected)
            return false;
        UpdateInteraction(0, {}, {}, {}, true, nullptr, true);
        ++m_RenderRevision;
        return true;
    }

    namespace
    {
        UIAppearance BuildLook(const UIRuntimeWidget& w, const std::string& state,
                               const UIStyle* style, const UIStyle* project, bool inherited)
        {
            UIAppearance look;
            look.Properties.reset(YAML::Clone(w.Authored));
            if (!w.Styled && !w.Authored.size())
                return look;
            const YAML::Node source = look.Properties;
            const bool text = w.Data.Type == UIWidgetType::Text;
            const bool       panel  = w.Data.Type == UIWidgetType::Panel || w.Data.Type == UIWidgetType::BackgroundBlur;
            // Text used Color before controls could style their captions.
            if (text && source["Color"] && !source["TextColor"])
                look.Properties["TextColor"] = YAML::Clone(source["Color"]);
            const YAML::Node missing(YAML::NodeType::Undefined);
            for (const auto& key : UIStyleKeys())
            {
                if (text && key == "Color")
                    continue;
                const bool parent = inherited && UITextKey(key);
                const auto resolved = ResolveUIValue(source, state, key, inherited && !parent ? nullptr : style,
                                                     inherited && !parent ? nullptr : project, missing, parent);
                if (!resolved.Value)
                    continue;
                if (key == "Texture")
                    look.StateTexture = resolved.Origin == UIOrigin::WidgetState || resolved.Origin == UIOrigin::StyleState;
                if (text && key == "TextColor")
                    look.Properties["Color"] = YAML::Clone(resolved.Value);
                if (!w.Styled && key == "Color" && resolved.Origin == UIOrigin::WidgetState)
                    look.Fill = UIVec4(resolved.Value);
                else if (resolved.Origin != UIOrigin::Widget)
                    look.Properties[key] = YAML::Clone(resolved.Value);
            }
            const YAML::Node p = look.Properties;
            if (w.Styled && !text)
                look.Fill =
                    UIVec4(p[panel ? "BackgroundColor" : "Color"],
                           panel && !p["Texture"] &&
                                   !(p["Material"] && AssetID::FromString(p["Material"].as<std::string>()).IsValid()) ?
                               glm::vec4(0) :
                               glm::vec4(1));
            look.Shape = UIShape::Read(p);
            if (p["Texture"])
                look.Texture = AssetID::FromString(p["Texture"].as<std::string>());
            if (p["TransitionDuration"])
                look.Duration = p["TransitionDuration"].as<float>();
            look.Text = UIVec4(p[text && !p["TextColor"] ? "Color" : "TextColor"], glm::vec4(1));
            return look;
        }
    }

    void UIInstance::Tick(float seconds, const std::string& hover, const std::string& press, const std::string& focus)
    {
        AdvanceAnimations(seconds);
        UpdateInteraction(seconds, hover, press, focus, false, nullptr);
    }
    UIShape UIShape::Read(const YAML::Node& properties, const YAML::Node& state)
    {
        const auto field = [&](const char* key) {
            if (state && state[key])
                return state[key];
            return properties[key];
        };
        UIShape shape;
        if (const YAML::Node mode = field("CornerMode"); mode && mode.as<std::string>() == "HalfHeight")
            shape.HalfHeight = 1;
        else
            shape.CornerRadius = glm::max(UIVec4(field("CornerRadius")), glm::vec4(0));
        if (const YAML::Node width = field("BorderWidth"))
            shape.BorderWidth = std::max(0.f, width.as<float>());
        shape.BorderColor = UIVec4(field("BorderColor"), glm::vec4(1));
        return shape;
    }

    glm::vec4 UIShape::Radii(glm::vec2 size, float pixelScale) const
    {
        auto r = CornerRadius * pixelScale + glm::vec4(HalfHeight * size.y * .5f);
        const float horizontal = std::max(r.x + r.y, r.w + r.z);
        const float vertical = std::max(r.x + r.w, r.y + r.z);
        return r * std::min(horizontal > size.x ? size.x / horizontal : 1.f,
                            vertical > size.y ? size.y / vertical : 1.f);
    }

    void UIInstance::ApplyLook(UIRuntimeWidget& w,
                               const char*      state,
                               UIRuntimeWidget* control,
                               float            seconds,
                               bool             snap,
                               bool             retain)
    {
        const bool inherited = control != nullptr;
        const bool entered   = !w.VisualState.empty() && w.VisualState != state;
        const bool changed   = w.VisualState != state || w.Looks.empty();
        if (changed)
        {
            const bool initial = w.VisualState.empty();
            if (w.VisualState != state)
                w.VisualState = state;
            if (entered && !w.Key.empty() && !snap && !retain && m_Shown && !m_Placements.empty())
                StateAnimation(w);
            const auto& owner         = inherited ? *control : w;
            const auto  style         = owner.StyleID.IsValid() ? m_Styles.at(owner.StyleID) : nullptr;
            const auto  project       = owner.ProjectID.IsValid() ? m_Styles.at(owner.ProjectID) : nullptr;
            const bool  previousStyle = w.Styled;
            w.Styled                  = bool(style || project);
            auto [it, inserted]       = w.Looks.try_emplace(w.VisualState);
            if (inserted)
                it->second = BuildLook(w, w.VisualState, style.get(), project.get(), inherited);
            const auto&      look = it->second;
            const YAML::Node old  = w.Data.Properties;
            w.Data.Properties.reset(look.Properties);
            w.ShapeFrom        = w.Shape;
            w.ShapeTo          = look.Shape;
            w.FadeFrom         = w.Tint;
            w.FadeTo           = look.Fill;
            w.TextFrom         = w.TextTint;
            w.TextTo           = look.Text;
            w.FadeTime         = 0;
            w.Duration         = inherited ? control->Duration : look.Duration;
            w.HasVisualTexture = look.StateTexture;
            w.VisualTexture    = look.StateTexture ? look.Texture : AssetID {};
            if (!look.StateTexture)
                w.PictureID = look.Texture;
            w.VisualMaterial = AssetID::FromString(UIProperty<std::string>(w.Data, "Material", ""));
            if (!initial)
            {
                ++m_RenderRevision;
                const YAML::Node current = w.Data.Properties;
                const bool       padding = UIVec4(old["Padding"]) != UIVec4(current["Padding"]);
                bool             reflow  = padding;
                if ((previousStyle || w.Styled) &&
                    (w.Data.Type == UIWidgetType::Text || w.Data.Type == UIWidgetType::InputField))
                    for (const char* key :
                         {"Font", "Size", "LineSpacing", "LetterSpacing", "HorizontalAlignment", "VerticalAlignment"})
                    {
                        const YAML::Node before = old[key], after = current[key];
                        if (bool(before) != bool(after) || (before && before.Scalar() != after.Scalar()))
                        {
                            reflow = true;
                            break;
                        }
                    }
                if (reflow && !w.Key.empty())
                    Invalidate(w.Path);
            }
        }
        if (changed || (!retain && (w.FadeTime < w.Duration || w.StateProgress < 1)))
            w.GeometryToken = 0;
        const float previousProgress = w.StateProgress;
        if ((snap && !retain) || w.Duration <= 0)
            w.StateProgress = 1;
        else if (entered)
            w.StateProgress = 0;
        else if (!retain && w.StateProgress < 1)
            w.StateProgress = glm::clamp(w.StateProgress + glm::max(seconds, 0.f) / w.Duration, 0.f, 1.f);
        if (previousProgress != w.StateProgress)
            ++m_RenderRevision;
        if ((snap && (!retain || changed)) || (entered && !w.Interactive && !inherited))
        {
            w.TextTint = w.TextFrom = w.TextTo;
            w.Shape = w.ShapeFrom = w.ShapeTo;
            w.Tint = w.FadeFrom = w.FadeTo;
            w.FadeTime          = 0;
        }
        else if (!retain || changed)
        {
            if (seconds > 0 && w.FadeTime < w.Duration && previousProgress == w.StateProgress)
                ++m_RenderRevision;
            w.FadeTime += std::max(0.f, seconds);
            float       duration = w.Duration;
            const float t        = duration > 0 ? std::min(1.f, w.FadeTime / duration) : 1.f;
            w.TextTint           = glm::mix(w.TextFrom, w.TextTo, t);
            w.Tint               = glm::mix(w.FadeFrom, w.FadeTo, t);
            w.Shape.CornerRadius = glm::mix(w.ShapeFrom.CornerRadius, w.ShapeTo.CornerRadius, t);
            w.Shape.HalfHeight   = glm::mix(w.ShapeFrom.HalfHeight, w.ShapeTo.HalfHeight, t);
            w.Shape.BorderWidth  = glm::mix(w.ShapeFrom.BorderWidth, w.ShapeTo.BorderWidth, t);
            w.Shape.BorderColor  = glm::mix(w.ShapeFrom.BorderColor, w.ShapeTo.BorderColor, t);
        }
    }

    void UIInstance::StylePart(UIRuntimeWidget&       part,
                               const UIRuntimeWidget& owner,
                               int                    index,
                               bool                   enabled,
                               bool                   tooltip,
                               float                  seconds)
    {
        auto id = tooltip ? owner.TooltipStyle : owner.ItemStyle;
        if (tooltip)
        {
            auto ancestor = &owner;
            while (!id.IsValid() && !ancestor->Path.empty())
            {
                auto slash = ancestor->Path.rfind('/');
                ancestor   = slash == std::string::npos ? &m_CanvasRoot : Find(ancestor->Path.substr(0, slash));
                if (!ancestor)
                    break;
                id = ancestor->TooltipStyle;
            }
        }
        const auto project = tooltip ? m_Defaults.Tooltip : m_Defaults.Item;
        const bool hovered = !tooltip && (owner.Data.Type == UIWidgetType::Dropdown ?
                                              index == m_Highlight :
                                              index == m_HoverIndex && owner.Path == m_ItemHover);
        const bool selected =
            !tooltip && index == (owner.List ? UIProperty<int>(owner.Data, "SelectedIndex", -1) : owner.Selection());
        const char* state = !enabled                 ? "Disabled" :
                            hovered && m_ItemPressed ? "Pressed" :
                            selected                 ? "Selected" :
                            hovered                  ? "Hovered" :
                                                       "Normal";
        if (part.StyleID != id || part.ProjectID != project || part.RowIndex != index)
        {
            part.StyleID       = id;
            part.ProjectID     = project;
            part.RowIndex      = index;
            part.GeometryToken = 0;
            part.VisualState.clear();
            part.Looks.clear();
            ++m_RenderRevision;
        }
        LoadStyle(id);
        LoadStyle(project);
        if ((id.IsValid() && m_Styles.at(id)) || (project.IsValid() && m_Styles.at(project)))
        {
            if (!part.Authored)
                part.Authored.reset(part.Data.Properties);
            part.Data.Type   = UIWidgetType::Image;
            part.Interactive = true;
            ApplyLook(part, state, nullptr, seconds, part.Looks.empty(), false);
            return;
        }
        if (part.Authored)
        {
            part.Data.Properties.reset(part.Authored);
            part.Authored.reset(YAML::Node(YAML::NodeType::Undefined));
            part.VisualMaterial = part.PictureID = part.VisualTexture = {};
            part.HasVisualTexture                                     = false;
            part.GeometryToken                                        = 0;
            part.Shape                                                = {};
            part.Looks.clear();
            ++m_RenderRevision;
        }
        part.Data.Type   = UIWidgetType::Panel;
        part.Styled      = true;
        part.VisualState = state;
        const auto fill  = owner.List && !tooltip ?
                               (selected ? glm::vec4(.17f, .46f, .87f, .55f) : glm::vec4(1, 1, 1, hovered ? .1f : 0.f)) :
                               ((owner.Data.Type == UIWidgetType::Dropdown && !tooltip ? hovered : selected) ?
                                    glm::vec4(.13f, .36f, .65f, 1) :
                                hovered ? glm::vec4(.19f, .21f, .25f, 1) :
                                          glm::vec4(.1f, .12f, .16f, 1));
        if (part.Tint != fill)
        {
            part.GeometryToken = 0;
            part.Tint          = fill;
            ++m_RenderRevision;
        }
        if (!owner.List || tooltip)
            part.TextTint = owner.Styled ? owner.TextTint : UIVec4(owner.Data.Properties["TextColor"], glm::vec4(1));
    }

    void UIInstance::ApplyStaticVisualState(const UIStateOverride* state)
    {
        UpdateInteraction(0, {}, {}, {}, true, state);
    }
    bool UIInstance::PlaySprite(const std::string& path, const std::string& name)
    {
        auto w = MutableFind(path);
        if (!w || !m_TableAssets || !w->SpriteLibrary.IsValid())
            return false;
        if (!w->SpritePlayer)
        {
            auto source = m_TableAssets->Load<SpriteAnimation>(w->SpriteLibrary);
            if (auto error = std::get_if<AssetError>(&source))
            {
                if (Log::GetCoreLogger())
                    CORE_WARN("Sprite animation: {}", error->Message);
                return false;
            }
            w->SpritePlayer          = CreateRef<SpriteClock>();
            w->SpritePlayer->Library = std::get<Ref<const SpriteAnimation>>(source);
        }
        return w->SpritePlayer->Play(name.empty() ? UIProperty<std::string>(w->Data, "SpriteMovement", "") : name,
                                     true,
                                     UIProperty<float>(w->Data, "SpriteSpeed", 1) < 0);
    }
    void UIInstance::UpdateInteraction(float                  seconds,
                                       const std::string&     hover,
                                       const std::string&     press,
                                       const std::string&     focus,
                                       bool                   snap,
                                       const UIStateOverride* overrideState,
                                       bool                   retain,
                                       UIRuntimeWidget*       target,
                                       float                  spriteScale)
    {
        m_SpriteSignals.clear();
        m_PartTime += seconds;
        auto visit = [&](auto&& self, UIRuntimeWidget* nodes, size_t count, UIRuntimeWidget* control) -> void {
            for (size_t index = 0; index < count; ++index)
            {
                auto&      w         = nodes[index];
                const bool inherited = control && w.Data.Type == UIWidgetType::Text && !w.StyleID.IsValid() &&
                                       control->Styled;
                if (w.Interactive || !w.VisualState.empty() || inherited || w.VisualMaterial.IsValid() ||
                    w.StyleID.IsValid() || w.ProjectID.IsValid() || w.Styled)
                {
                    const char* state = inherited                        ? control->VisualState.c_str() :
                                        !w.Interactive                   ? "Normal" :
                                        retain && !w.VisualState.empty() ? w.VisualState.c_str() :
                                        w.Interactive && (!w.Enabled || !w.Data.Enabled || !w.Interactable) ?
                                                                           "Disabled" :
                                        w.Path == press ? "Pressed" :
                                        w.Path == hover ? "Hovered" :
                                        w.Path == focus ? "Selected" :
                                                          "Normal";
                    if (overrideState && w.Path == overrideState->WidgetPath)
                    {
                        switch (overrideState->State)
                        {
                            case UIVisualState::Normal:
                                state = "Normal";
                                break;
                            case UIVisualState::Hover:
                                state = "Hovered";
                                break;
                            case UIVisualState::Pressed:
                                state = "Pressed";
                                break;
                            case UIVisualState::Selected:
                                state = "Selected";
                                break;
                            case UIVisualState::Disabled:
                                state = "Disabled";
                                break;
                        }
                    }
                    ApplyLook(w, state, inherited ? control : nullptr, seconds, snap, retain);
                    if (w.Data.Type == UIWidgetType::Slider)
                    {
                        auto name = UIProperty<std::string>(w.Data, "Handle", "");
                        if (!name.empty())
                        {
                            auto handle = MutableFind(w.Path + '/' + name);
                            if (!handle)
                                handle = MutableFind(name);
                            if (handle && handle->Tint != w.Tint)
                            {
                                handle->GeometryToken = 0;
                                handle->Tint = w.Tint;
                            }
                        }
                    }

                }
                if (w.SpriteLibrary.IsValid() && m_TableAssets)
                {
                    if (!w.SpritePlayer)
                    {
                        auto library = m_TableAssets->Request<SpriteAnimation>(w.SpriteLibrary);
                        if (library.IsReady())
                        {
                            w.SpritePlayer          = CreateRef<SpriteClock>();
                            w.SpritePlayer->Library = library.Asset;
                            if (UIProperty<bool>(w.Data, "SpritePlayOnStart", true) &&
                                w.SpritePlayer->Play(UIProperty<std::string>(w.Data, "SpriteMovement", ""),
                                                     true,
                                                     UIProperty<float>(w.Data, "SpriteSpeed", 1) < 0) &&
                                UIProperty<bool>(w.Data, "SpriteRandomStart", false))
                                w.SpritePlayer->Seek(uint64_t(UUID()) % w.SpritePlayer->Clip->Frames.size());
                        }
                    }
                    if (w.SpritePlayer)
                    {
                        w.SpritePlayer->Step(
                            seconds * (UIProperty<bool>(w.Data, "SpriteUnscaled", false) ? 1 : spriteScale) *
                                UIProperty<float>(w.Data, "SpriteSpeed", 1),
                            [&](const SpriteCue* cue) {
                                m_SpriteSignals.push_back(
                                    {w.Path, w.Key, cue ? cue->Name : w.SpritePlayer->Clip->Name, !cue});
                                return true;
                            });
                        if (w.SpritePlayer->Display.IsValid() && w.PictureID != w.SpritePlayer->Display)
                        {
                            auto frame = m_TableAssets->Request<SpriteAsset>(w.SpritePlayer->Display);
                            auto state = frame.State;
                            if (frame.IsReady())
                                state = m_TableAssets->Request<TextureAsset>(frame.Asset->Texture).State;
                            if (state == AssetLoadState::Ready &&
                                m_TableAssets->SpriteTextureReady(frame.Asset->Texture))
                            {
                                w.PictureID     = w.SpritePlayer->Display;
                                w.GeometryToken = 0;
                                ++m_RenderRevision;
                            }
                            else if (state == AssetLoadState::Failed &&
                                     w.SpritePlayer->WarnedFrame != w.SpritePlayer->Frame && Log::GetCoreLogger())
                            {
                                CORE_WARN("Missing sprite or texture {} in {} frame {}",
                                          w.SpritePlayer->Display.ToString(),
                                          w.SpritePlayer->Clip->Name,
                                          w.SpritePlayer->Frame + 1);
                                w.SpritePlayer->WarnedFrame = w.SpritePlayer->Frame;
                            }
                        }
                    }
                }
                if (w.Data.Type == UIWidgetType::InputField)
                {
                    w.CaretTime += seconds;
                    w.CaretVisible   = w.Path == focus && std::fmod(w.CaretTime, 1.f) < .5f;
                    auto placeholder = UIProperty<std::string>(w.Data, "Placeholder", "");
                    if (!placeholder.empty())
                    {
                        auto child = MutableFind(w.Path + '/' + placeholder);
                        if (!child)
                            child = MutableFind(placeholder);
                        if (child)
                            child->Data.Visible = UIProperty<std::string>(w.Data, "Text", "").empty() &&
                                                  (!w.Composition || w.Composition->Preedit.empty());
                    }
                }
                if (!snap && w.Data.Type == UIWidgetType::ScrollView && press != w.Path &&
                    press.compare(0, w.Path.size() + 1, w.Path + '/') != 0)
                    w.ElasticOffset *= std::exp(-12.f * seconds);
                if (!snap && w.Data.Type == UIWidgetType::ScrollView && glm::length(w.ScrollVelocity) > .01f &&
                    press != w.Path && press.compare(0, w.Path.size() + 1, w.Path + '/') != 0)
                {
                    SetValue(w.Path,
                             UIEncode(UIVec2(w.Data.Properties["ScrollPosition"]) + w.ScrollVelocity * seconds));
                    w.ScrollVelocity *= std::exp(-8.f * seconds);
                }
                const auto type = w.Data.Type;
                self(self,
                     w.Children.data(),
                     w.Children.size(),
                     type == UIWidgetType::UIInstance                        ? nullptr :
                     UIInteractive(type) && type != UIWidgetType::ScrollView ? &w :
                                                                               control);
            }
        };
        UIRuntimeWidget* control = nullptr;
        if (target)
            for (auto slash = target->Path.rfind('/'); slash != std::string::npos;
                 slash      = target->Path.rfind('/', slash - 1))
            {
                auto ancestor = MutableFind(target->Path.substr(0, slash));
                if (!ancestor || ancestor->Data.Type == UIWidgetType::UIInstance)
                    break;
                if (UIInteractive(ancestor->Data.Type) && ancestor->Data.Type != UIWidgetType::ScrollView)
                {
                    control = ancestor;
                    break;
                }
            }
        visit(visit, target ? target : m_Widgets.data(), target ? 1 : m_Widgets.size(), control);
    }
} // namespace Kans
