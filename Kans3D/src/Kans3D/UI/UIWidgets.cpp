#include "kspch.h"
#include <cmath>
#include <mutex>
#include <set>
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
        const char* key = w->Data.Type == UIWidgetType::Toggle     ? "IsOn" :
                          w->Data.Type == UIWidgetType::Slider     ? "Value" :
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
    bool UIInstance::AddChild(const std::string& path, UIWidget child)
    {
        UIData data;
        data.Widgets = {child};
        if (std::holds_alternative<AssetError>(ValidateUI(data)))
            return false;
        std::set<uint64_t>                                ids;
        std::function<void(const std::vector<UIWidget>&)> collect = [&](auto& nodes) {
            for (auto& w : nodes)
            {
                ids.insert(w.ID);
                collect(w.Children);
            }
        };
        collect(data.Widgets);
        bool                                                     duplicate = false;
        std::function<void(const std::vector<UIRuntimeWidget>&)> check     = [&](auto& nodes) {
            for (auto& w : nodes)
            {
                duplicate |= ids.count(w.Data.ID) != 0;
                check(w.Children);
            }
        };
        check(m_Widgets);
        if (duplicate)
            return false;
        auto parent = path.empty() ? nullptr : MutableFind(path);
        if (!path.empty() && !parent)
            return false;
        if (parent && parent->Data.Type == UIWidgetType::BackgroundBlur && !parent->Children.empty())
            return false;
        auto& nodes = parent ? parent->Children : m_Widgets;
        for (auto& c : nodes)
            if (c.Data.Name == child.Name)
                return false;
        UIInstance expanded(CreateRef<UIAsset>(data), m_Resolver);
        if (std::holds_alternative<AssetError>(expanded.Refresh()))
            return false;
        auto w      = std::move(expanded.m_Widgets.front());
        w.TreeOrder = 0;
        for (auto& c : nodes)
            w.TreeOrder = std::max(w.TreeOrder, c.TreeOrder + 1);
        std::function<void(UIRuntimeWidget&)> prefix = [&](auto& n) {
            if (!path.empty())
                n.Path = path + '/' + n.Path;
            n.Key = "runtime:" + path + ':' + n.Key;
            for (auto& c : n.Children)
                prefix(c);
        };
        prefix(w);
        nodes.push_back(std::move(w));
        RebindAnimations();
        BindStyles();
        ++m_RenderRevision;
        if (parent)
            Invalidate(path);
        else
            m_Dirty = true;
        return true;
    }
    bool UIInstance::Remove(const std::string& path)
    {
        auto slash      = path.find_last_of('/');
        auto parentPath = slash == std::string::npos ? "" : path.substr(0, slash);
        auto parent     = parentPath.empty() ? nullptr : MutableFind(parentPath);
        if (!parentPath.empty() && !parent)
            return false;
        auto& nodes = parent ? parent->Children : m_Widgets;
        for (auto i = nodes.begin(); i != nodes.end(); ++i)
            if (i->Path == path)
            {
                // YAML nodes alias on assignment; move-construct survivors instead of vector::erase's shifting
                // assignments.
                std::vector<UIRuntimeWidget> survivors;
                survivors.reserve(nodes.size() - 1);
                for (auto at = nodes.begin(); at != nodes.end(); ++at)
                    if (at != i)
                        survivors.push_back(std::move(*at));
                nodes = std::move(survivors);
                RebindAnimations();
                ++m_RenderRevision;
                if (parent)
                    Invalidate(parentPath);
                else
                    m_Dirty = true;
                return true;
            }
        return false;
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
        m_Defaults = m_ProjectStyles ? *m_ProjectStyles : std::move(defaults);
        m_Styles.clear();
        BindStyles();
    }

    void UIInstance::BindStyles()
    {
        auto bind = [&](auto&& self, std::vector<UIRuntimeWidget>& nodes) -> void {
            for (auto& w : nodes)
            {
                if (!w.Authored)
                    w.Authored.reset(w.Data.Properties);
                const YAML::Node own = w.Authored;
                if (own["CursorTexture"])
                    w.CursorTexture = AssetID::FromString(own["CursorTexture"].Scalar());
                if (w.Data.Type == UIWidgetType::Image)
                    w.GamepadTexture = AssetID::FromString(UIProperty<std::string>(w.Data, "GamepadTexture", ""));
                if (own["Material"] ||
                    (own["States"] && own["States"]["Normal"] && own["States"]["Normal"]["Material"]))
                    w.VisualState = "Normal";
                w.Interactive = w.Data.Type != UIWidgetType::BackgroundBlur &&
                                (UIInteractive(w.Data.Type) || UIProperty<bool>(w.Data, "Interactable", false));
                w.Interactable = w.Data.Type != UIWidgetType::BackgroundBlur &&
                                 UIProperty<bool>(w.Data, "Interactable", UIInteractive(w.Data.Type));
                w.StyleID = AssetID::FromString(UIProperty<std::string>(w.Data, "Style", ""));
                auto it = m_Defaults.find(w.Data.Type);
                w.ProjectID = it == m_Defaults.end() ? AssetID() : it->second;
                for (auto id : {w.StyleID, w.ProjectID})
                    if (id.IsValid() && !m_Styles.count(id))
                    {
                        auto draft = m_StyleResolver ? EditedUIStyle(id) : nullptr;
                        m_Styles.emplace(id, draft || !m_StyleResolver ? draft : m_StyleResolver(id));
                    }
                w.Looks.clear();
                self(self, w.Children);
            }
        };
        bind(bind, m_Widgets);
        ResolveLabels(true);
        UpdateInteraction(0, {}, {}, {}, true, nullptr);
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
        bool affected = false;
        std::set<AssetID> used;
        auto invalidate = [&](auto&& self, std::vector<UIRuntimeWidget>& nodes, bool inherited) -> void {
            for (auto& w : nodes)
            {
                bool local = false;
                if (defaultsChanged)
                {
                    auto it = m_Defaults.find(w.Data.Type);
                    const auto id = it == m_Defaults.end() ? AssetID() : it->second;
                    local = id != w.ProjectID;
                    w.ProjectID = id;
                    if (id.IsValid() && !m_Styles.count(id))
                    {
                        auto draft = EditedUIStyle(id);
                        m_Styles.emplace(id, draft ? draft : m_StyleResolver(id));
                    }
                }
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
            if (look.StateTexture && p["Texture"])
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

    void UIInstance::ApplyStaticVisualState(const UIStateOverride* state)
    {
        UpdateInteraction(0, {}, {}, {}, true, state);
    }
    void UIInstance::UpdateInteraction(float                  seconds,
                                       const std::string&     hover,
                                       const std::string&     press,
                                       const std::string&     focus,
                                       bool                   snap,
                                       const UIStateOverride* overrideState, bool retain)
    {
        auto visit = [&](auto&& self, std::vector<UIRuntimeWidget>& nodes, UIRuntimeWidget* control) -> void {
            for (auto& w : nodes)
            {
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
                    const bool entered = !w.VisualState.empty() && w.VisualState != state;
                    const bool changed = w.VisualState != state || w.Looks.empty();
                    if (changed)
                    {
                        const bool initial = w.VisualState.empty();
                        if (w.VisualState != state)
                            w.VisualState = state;
                        if (entered && !snap && !retain && m_Shown && !m_Placements.empty())
                            StateAnimation(w);
                        const auto& owner = inherited ? *control : w;
                        const auto style = owner.StyleID.IsValid() ? m_Styles.at(owner.StyleID) : nullptr;
                        const auto project = owner.ProjectID.IsValid() ? m_Styles.at(owner.ProjectID) : nullptr;
                        const bool previousStyle = w.Styled;
                        w.Styled = bool(style || project);
                        auto [it, inserted] = w.Looks.try_emplace(w.VisualState);
                        if (inserted)
                            it->second = BuildLook(w, w.VisualState, style.get(), project.get(), inherited);
                        const auto& look = it->second;
                        const YAML::Node old = w.Data.Properties;
                        w.Data.Properties.reset(look.Properties);
                        w.ShapeFrom = w.Shape;
                        w.ShapeTo = look.Shape;
                        w.FadeFrom = w.Tint;
                        w.FadeTo = look.Fill;
                        w.TextFrom = w.TextTint;
                        w.TextTo = look.Text;
                        w.FadeTime = 0;
                        w.Duration = inherited ? control->Duration : look.Duration;
                        w.HasVisualTexture = look.StateTexture;
                        w.VisualTexture = look.Texture;
                        w.VisualMaterial   = AssetID::FromString(UIProperty<std::string>(w.Data, "Material", ""));
                        if (!initial)
                        {
                            ++m_RenderRevision;
                            const YAML::Node current = w.Data.Properties;
                            const bool padding = UIVec4(old["Padding"]) != UIVec4(current["Padding"]);
                            bool reflow = padding;
                            if ((previousStyle || w.Styled) &&
                                (w.Data.Type == UIWidgetType::Text || w.Data.Type == UIWidgetType::InputField))
                                for (const char* key : {"Font", "Size", "LineSpacing", "LetterSpacing",
                                                        "HorizontalAlignment", "VerticalAlignment"})
                                {
                                    const YAML::Node before = old[key], after = current[key];
                                    if (bool(before) != bool(after) || (before && before.Scalar() != after.Scalar()))
                                    {
                                        reflow = true;
                                        break;
                                    }
                                }
                            if (reflow)
                                Invalidate(w.Path);
                        }
                    }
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
                        w.FadeTime += std::max(0.f, seconds);
                        float duration = w.Duration;
                        const float t = duration > 0 ? std::min(1.f, w.FadeTime / duration) : 1.f;
                        w.TextTint = glm::mix(w.TextFrom, w.TextTo, t);
                        w.Tint = glm::mix(w.FadeFrom, w.FadeTo, t);
                        w.Shape.CornerRadius = glm::mix(w.ShapeFrom.CornerRadius, w.ShapeTo.CornerRadius, t);
                        w.Shape.HalfHeight = glm::mix(w.ShapeFrom.HalfHeight, w.ShapeTo.HalfHeight, t);
                        w.Shape.BorderWidth = glm::mix(w.ShapeFrom.BorderWidth, w.ShapeTo.BorderWidth, t);
                        w.Shape.BorderColor = glm::mix(w.ShapeFrom.BorderColor, w.ShapeTo.BorderColor, t);
                    }
                    if (w.Data.Type == UIWidgetType::Slider)
                    {
                        auto name = UIProperty<std::string>(w.Data, "Handle", "");
                        if (!name.empty())
                        {
                            auto handle = MutableFind(w.Path + '/' + name);
                            if (!handle)
                                handle = MutableFind(name);
                            if (handle)
                                handle->Tint = w.Tint;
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
                self(self, w.Children, type == UIWidgetType::UIInstance ? nullptr :
                     UIInteractive(type) && type != UIWidgetType::ScrollView ? &w : control);
            }
        };
        visit(visit, m_Widgets, nullptr);
    }
} // namespace Kans
