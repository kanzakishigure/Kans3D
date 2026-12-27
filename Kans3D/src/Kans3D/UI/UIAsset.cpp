#include "kspch.h"
#include "UIAsset.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <set>
#include "StringTable.h"
#include "UIPropertySchema.h"
namespace Kans
{
    UIWidget::UIWidget(const UIWidget& w) :
        ID(w.ID), Name(w.Name), Type(w.Type), Visible(w.Visible), Enabled(w.Enabled), Rect(w.Rect),
        SortOrder(w.SortOrder), Properties(YAML::Clone(w.Properties)), Children(w.Children)
    {}
    UIWidget& UIWidget::operator=(const UIWidget& w)
    {
        if (this != &w)
        {
            ID        = w.ID;
            Name      = w.Name;
            Type      = w.Type;
            Visible   = w.Visible;
            Enabled   = w.Enabled;
            Rect      = w.Rect;
            SortOrder = w.SortOrder;
            Properties.reset(YAML::Clone(w.Properties));
            Children = w.Children;
        }
        return *this;
    }
    glm::vec2 UIVec2(const YAML::Node& n, glm::vec2 f)
    {
        if (!n)
            return f;
        if (!n.IsSequence() || n.size() != 2)
            throw std::runtime_error("Expected a vec2");
        return {n[0].as<float>(), n[1].as<float>()};
    }
    glm::vec4 UIVec4(const YAML::Node& n, glm::vec4 f)
    {
        if (!n)
            return f;
        if (!n.IsSequence() || n.size() != 4)
            throw std::runtime_error("Expected a vec4");
        return {n[0].as<float>(), n[1].as<float>(), n[2].as<float>(), n[3].as<float>()};
    }
    YAML::Node UIEncode(glm::vec2 v)
    {
        YAML::Node n;
        n.push_back(v.x);
        n.push_back(v.y);
        return n;
    }
    YAML::Node UIEncode(glm::vec4 v)
    {
        auto n = UIEncode(glm::vec2(v));
        n.push_back(v.z);
        n.push_back(v.w);
        return n;
    }
    YAML::Node UIEncode(const UIRect& r)
    {
        YAML::Node n;
        n["AnchorsMin"] = UIEncode(r.AnchorsMin);
        n["AnchorsMax"] = UIEncode(r.AnchorsMax);
        n["Pivot"]      = UIEncode(r.Pivot);
        n["Position"]   = UIEncode(r.Position);
        n["Size"]       = UIEncode(r.Size);
        n["Offsets"]    = UIEncode(r.Offsets);
        n["Rotation"]   = r.Rotation;
        n["Scale"]      = UIEncode(r.Scale);
        return n;
    }
    UIRect UIDecodeRect(const YAML::Node& n)
    {
        UIRect r;
        if (!n)
            return r;
        if (!n.IsMap())
            throw std::runtime_error("Rect must be a map");
        r.AnchorsMin = UIVec2(n["AnchorsMin"], r.AnchorsMin);
        r.AnchorsMax = UIVec2(n["AnchorsMax"], r.AnchorsMax);
        r.Pivot      = UIVec2(n["Pivot"], r.Pivot);
        r.Position   = UIVec2(n["Position"], r.Position);
        r.Size       = UIVec2(n["Size"], r.Size);
        r.Offsets    = UIVec4(n["Offsets"], r.Offsets);
        r.Scale      = UIVec2(n["Scale"], r.Scale);
        if (n["Rotation"])
            r.Rotation = n["Rotation"].as<float>();
        return r;
    }
    namespace
    {
        std::shared_ptr<const UIStyleDefaults> Defaults = std::make_shared<UIStyleDefaults>();
        const char*                            Types[]  = {"Panel",
                                                           "Image",
                                                           "Text",
                                                           "UIInstance",
                                                           "Button",
                                                           "Toggle",
                                                           "Slider",
                                                           "ScrollView",
                                                           "InputField",
                                                           "BackgroundBlur",
                                                           "ListView",
                                                           "Dropdown",
                                                           "ProgressBar",
                                                           "Tabs"};
        bool Finite(glm::vec4 v)
        {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w);
        }
        void CheckRect(const UIRect& r)
        {
            if (!Finite({r.AnchorsMin, r.AnchorsMax}) || !Finite({r.Pivot, r.Position}) || !Finite({r.Size, r.Scale}) ||
                !Finite(r.Offsets) || !std::isfinite(r.Rotation) ||
                glm::any(glm::lessThan(r.AnchorsMin, glm::vec2(0))) ||
                glm::any(glm::greaterThan(r.AnchorsMax, glm::vec2(1))) ||
                glm::any(glm::greaterThan(r.AnchorsMin, r.AnchorsMax)) ||
                glm::any(glm::lessThan(r.Pivot, glm::vec2(0))) || glm::any(glm::greaterThan(r.Pivot, glm::vec2(1))) ||
                glm::any(glm::lessThan(r.Size, glm::vec2(0))))
                throw std::runtime_error("Invalid rect: anchor range, pivot, size or non-finite value");
        }
        // `migrated` collects the Panels whose fill was read from Color as BackgroundColor.
        UIWidget ReadWidget(const YAML::Node& n, size_t depth, size_t& count, std::set<uint64_t>& migrated)
        {
            if (depth > 128 || ++count > 100000)
                throw std::runtime_error("UI widget tree limit exceeded");
            if (!n.IsMap())
                throw std::runtime_error("Widget must be a map");
            UIWidget w;
            w.ID        = n["ID"].as<uint64_t>();
            w.Name      = n["Name"].as<std::string>();
            auto   type = n["Type"].as<std::string>();
            size_t t    = 0;
            while (t < std::size(Types) && type != Types[t])
                ++t;
            if (t == std::size(Types))
                throw std::runtime_error("Unknown UI widget type: " + type);
            w.Type      = UIWidgetType(t);
            w.Visible   = n["Visible"].as<bool>(true);
            w.Enabled   = n["Enabled"].as<bool>(true);
            w.SortOrder = n["SortOrder"].as<int>(0);
            w.Rect      = UIDecodeRect(n["Rect"]);
            if (n["Properties"])
                w.Properties = YAML::Clone(n["Properties"]);
            // Panels saved with their fill as Color (older UI Designer files) fill as BackgroundColor.
            if (w.Type == UIWidgetType::Panel && w.Properties.IsMap() && w.Properties["Color"] &&
                !w.Properties["BackgroundColor"])
            {
                w.Properties["BackgroundColor"] = YAML::Clone(w.Properties["Color"]);
                w.Properties.remove("Color");
                migrated.insert(w.ID);
            }
            // Older UI Designer files say these two in words that nothing read.
            const auto rename = [&](const char* before, bool when, const char* name, const char* value) {
                if (!w.Properties.IsMap() || !w.Properties[before])
                    return;
                if (w.Properties[before].as<bool>(!when) == when && !w.Properties[name])
                    w.Properties[name] = value;
                w.Properties.remove(before);
            };
            if (w.Type == UIWidgetType::Text || w.Type == UIWidgetType::InputField)
                rename("Wrap", false, "Overflow", "Overflow");
            if (w.Type == UIWidgetType::InputField)
                rename("Password", true, "ContentType", "Password");
            if (n["Children"])
            {
                if (!n["Children"].IsSequence())
                    throw std::runtime_error("Children must be a sequence");
                for (auto c : n["Children"])
                    w.Children.push_back(ReadWidget(c, depth + 1, count, migrated));
            }
            return w;
        }
        YAML::Node WriteWidget(const UIWidget& w)
        {
            YAML::Node n;
            n["ID"]         = w.ID;
            n["Name"]       = w.Name;
            n["Type"]       = Types[int(w.Type)];
            n["Visible"]    = w.Visible;
            n["Enabled"]    = w.Enabled;
            n["Rect"]       = UIEncode(w.Rect);
            n["SortOrder"]  = w.SortOrder;
            n["Properties"] = YAML::Clone(w.Properties);
            n["Children"]   = YAML::Node(YAML::NodeType::Sequence);
            for (auto& c : w.Children)
                n["Children"].push_back(WriteWidget(c));
            return n;
        }
        using PropertyCheck = std::function<void(const UIWidget&, const std::string&, const YAML::Node&)>;
        // Every property a widget can have, with the check of its value.
        struct Property
        {
            UIPropertyInfo Info;
            PropertyCheck  Check;
        };
        const std::map<std::string, Property>& PropertyChecks()
        {
            static const auto checks = [] {
                std::map<std::string, Property> all;
                const auto add = [&](const char* type, std::initializer_list<const char*> names, PropertyCheck check) {
                    for (const auto* name : names)
                        all.emplace(name, Property {{type, {}}, check});
                };
                const auto choice = [&](const char* name, std::vector<std::string> values) {
                    all.emplace(name,
                                Property {{"string", values},
                                          [values](const UIWidget&, const std::string& p, const YAML::Node& v) {
                                              const auto value = v.as<std::string>();
                                              if (std::find(values.begin(), values.end(), value) == values.end())
                                                  throw std::runtime_error("Invalid " + p + ": " + value);
                                          }});
                };
                add("boolean",
                    {"Interactable",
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
                     "PreserveAspect"},
                    [](const UIWidget&, const std::string&, const YAML::Node& v) { (void)v.as<bool>(); });
                add("number",
                    {"Min",
                     "Max",
                     "Value",
                     "Step",
                     "WheelSpeed",
                     "BorderWidth",
                     "TransitionDuration",
                     "Spacing",
                     "MinWidth",
                     "MinHeight",
                     "PreferredWidth",
                     "PreferredHeight",
                     "FlexibleWidth",
                     "FlexibleHeight"},
                    [](const UIWidget&, const std::string& p, const YAML::Node& v) {
                        if (!std::isfinite(v.as<float>()))
                            throw std::runtime_error("Non-finite " + p);
                    });
                add("array", {"Items"}, [](const UIWidget&, const std::string&, const YAML::Node& v) {
                    if (!v.IsSequence())
                        throw std::runtime_error("Items must be a sequence");
                    for (const YAML::Node item : v)
                    {
                        if (item.IsScalar())
                            continue;
                        if (!item.IsMap() || (!item["Text"] && !item["TextKey"]) ||
                            (item["Text"] && !item["Text"].IsScalar()) ||
                            (item["TextKey"] && !item["TextKey"].IsScalar()))
                            throw std::runtime_error("An item needs text or a text key");
                    }
                });
                add("number",
                    {"RowHeight", "HeaderHeight"},
                    [](const UIWidget&, const std::string&, const YAML::Node& v) {
                        if (!std::isfinite(v.as<float>()) || v.as<float>() <= 0)
                            throw std::runtime_error("Row height must be positive");
                    });
                add("integer",
                    {"SelectedIndex", "ItemCount"},
                    [](const UIWidget&, const std::string& p, const YAML::Node& v) {
                        if (v.as<int>() < (p == "ItemCount" ? 0 : -1))
                            throw std::runtime_error("Invalid " + p);
                    });
                add("integer", {"BlurRadius"}, [](const UIWidget& w, const std::string&, const YAML::Node& v) {
                    if (w.Type == UIWidgetType::BackgroundBlur && (v.as<int>() < 0 || v.as<int>() > 32))
                        throw std::runtime_error("Blur radius must be a whole number from 0 to 32.");
                });
                add("integer",
                    {"CharacterLimit", "ConstraintCount"},
                    [](const UIWidget&, const std::string& p, const YAML::Node& v) {
                        if (v.as<int>() < 0)
                            throw std::runtime_error("Negative " + p);
                    });
                add("vec2",
                    {"ScrollPosition", "CursorHotspot", "CellSize", "ChildAlignment", "ShadowOffset"},
                    [](const UIWidget&, const std::string& p, const YAML::Node& v) {
                        if (!Finite({UIVec2(v), 0, 0}))
                            throw std::runtime_error("Non-finite " + p);
                    });
                add("vec4",
                    {"Padding",
                     "FillColor",
                     "TextColor",
                     "Color",
                     "BackgroundColor",
                     "UVRect",
                     "Borders",
                     "CornerRadius",
                     "BorderColor",
                     "OutlineColor",
                     "ShadowColor"},
                    [](const UIWidget&, const std::string& p, const YAML::Node& v) {
                        if (!Finite(UIVec4(v)))
                            throw std::runtime_error("Non-finite " + p);
                    });
                add("number",
                    {"Opacity",
                     "Size",
                     "LineSpacing",
                     "LetterSpacing",
                     "OutlineWidth",
                     "ShadowSoftness",
                     "MinimumSize"},
                    [](const UIWidget&, const std::string& p, const YAML::Node& v) {
                        auto f = v.as<float>();
                        if (!std::isfinite(f) || (p != "LetterSpacing" && f < 0) || (p == "Opacity" && f > 1))
                            throw std::runtime_error("Invalid numeric property: " + p);
                    });
                add("string",
                    {"Tooltip",
                     "TooltipKey",
                     "TabTitle",
                     "TabKey",
                     "Group",
                     "NavUp",
                     "NavDown",
                     "NavLeft",
                     "NavRight",
                     "Fill",
                     "Check",
                     "Handle",
                     "Viewport",
                     "Content",
                     "Placeholder",
                     "MaskCharacter",
                     "Text",
                     "Language"},
                    [](const UIWidget&, const std::string&, const YAML::Node& v) { (void)v.as<std::string>(); });
                const PropertyCheck reference = [](const UIWidget&, const std::string& p, const YAML::Node& v) {
                    auto s = v.as<std::string>();
                    if (!s.empty() && s != AssetID().ToString() && !AssetID::FromString(s).IsValid())
                        throw std::runtime_error("Invalid asset reference: " + p);
                };
                add("asset",
                    {"Texture",
                     "GamepadTexture",
                     "CursorTexture",
                     "Font",
                     "UI",
                     "ItemTemplate",
                     "Style",
                     "TooltipStyle",
                     "StringTable"},
                    reference);
                add("asset", {"ItemStyle"}, [reference](const UIWidget& w, const std::string& p, const YAML::Node& v) {
                    if (!UIHasItems(w.Type))
                        throw std::runtime_error("Item style requires a List View, Dropdown or Tabs");
                    reference(w, p, v);
                });
                add("string",
                    {"TextKey", "RichText", "Icons"},
                    [reference](const UIWidget& w, const std::string& p, const YAML::Node& v) {
                        if (w.Type != UIWidgetType::Text)
                            throw std::runtime_error(p + " requires a text widget");
                        if (p == "RichText")
                            (void)v.as<bool>();
                        else if (p == "TextKey")
                        {
                            auto key = v.as<std::string>();
                            if (!key.empty() && !ValidStringKey(key))
                                throw std::runtime_error("Invalid text key");
                        }
                        else
                        {
                            if (!v.IsMap())
                                throw std::runtime_error("Icons must be a map");
                            std::set<std::string> names;
                            for (const auto& icon : v)
                            {
                                auto name = icon.first.as<std::string>();
                                if (!ValidStringKey(name) || !names.insert(name).second)
                                    throw std::runtime_error("Invalid or duplicate icon name");
                                reference(w, name, icon.second);
                            }
                        }
                    });
                all.at("RichText").Info.Type = "boolean";
                all.at("Icons").Info.Type    = "object";
                add("asset",
                    {"Material"},
                    [reference](const UIWidget& w, const std::string& key, const YAML::Node& value) {
                        if (!value.IsScalar() || w.Type == UIWidgetType::Text || w.Type == UIWidgetType::UIInstance)
                            throw std::runtime_error("Invalid widget Material");
                        reference(w, key, value);
                    });
                add("object", {"States"}, [](const UIWidget& w, const std::string&, const YAML::Node& v) {
                    if (!v.IsMap())
                        throw std::runtime_error("States must be a map");
                    for (auto state : v)
                    {
                        if (!state.second.IsMap())
                            throw std::runtime_error("Visual state must be a map");
                        const YAML::Node block = state.second;
                        bool             material = false;
                        for (auto field : block)
                            if (field.first.Scalar() == "Material" && std::exchange(material, true))
                                throw std::runtime_error("Duplicate state Material");
                        for (const auto& key : UIStyleKeys())
                            if (const YAML::Node value = block[key])
                                PropertyChecks().at(key).Check(w, key, value);
                    }
                });
                add("object", {"Overrides"}, [](const UIWidget&, const std::string&, const YAML::Node& v) {
                    if (!v.IsMap())
                        throw std::runtime_error("Overrides must be a map");
                });
                choice("Direction", {"LeftToRight", "RightToLeft", "BottomToTop", "TopToBottom"});
                choice("Movement", {"Clamped", "Elastic"});
                choice("ContentType", {"Any", "Integer", "Decimal", "Alphanumeric", "Password"});
                choice("Layout", {"None", "Horizontal", "Vertical", "Grid"});
                choice("Constraint", {"Columns", "Rows"});
                choice("CornerMode", {"Fixed", "HalfHeight"});
                choice("DrawMode", {"Simple", "Sliced", "Tiled"});
                choice("HorizontalAlignment", {"Left", "Center", "Right"});
                choice("VerticalAlignment", {"Top", "Center", "Bottom"});
                choice("Overflow", {"Overflow", "Wrap", "Ellipsis", "ShrinkToFit"});
                return all;
            }();
            return checks;
        }
        void CheckProperty(const UIWidget& w, const std::string& p, const YAML::Node& v, bool strict)
        {
            const auto check = PropertyChecks().find(p);
            if (check != PropertyChecks().end() && (p != "Overrides" || w.Type == UIWidgetType::UIInstance))
                check->second.Check(w, p, v);
            else if (strict)
                throw std::runtime_error("Unknown property: " + p);
        }
    } // namespace
    namespace
    {
        const std::vector<std::string> TextKeys {
            "Font", "Size", "TextColor", "OutlineWidth", "OutlineColor", "ShadowColor", "ShadowOffset",
            "ShadowSoftness", "LineSpacing", "LetterSpacing", "HorizontalAlignment", "VerticalAlignment"};
        void AddReference(std::map<AssetID, AssetType>& refs, AssetID id, AssetType type)
        {
            if (!id.IsValid())
                return;
            auto [it, inserted] = refs.emplace(id, type);
            if (inserted || type == AssetType::None)
                return;
            if (it->second != AssetType::None && it->second != type)
                throw std::runtime_error("Conflicting UI asset types for " + id.ToString());
            it->second = type;
        }

        void CollectStates(std::map<AssetID, AssetType>& refs, const YAML::Node& states)
        {
            if (!states || !states.IsMap())
                return;
            for (auto state : states)
            {
                const YAML::Node block = state.second;
                if (!block.IsMap())
                    continue;
                for (const auto& field : {std::pair<const char*, AssetType> {"Texture", AssetType::Texture},
                                          {"Material", AssetType::Material},
                                          {"Font", AssetType::Font}})
                    if (const YAML::Node value = block[field.first]; value && value.IsScalar())
                        AddReference(refs, AssetID::FromString(value.Scalar()), field.second);
            }
        }

        void CheckStyle(const YAML::Node& source)
        {
            if (!source.IsMap())
                throw std::runtime_error("UIStyle must be a map");
            if (const YAML::Node types = source["WidgetTypes"])
            {
                if (!types.IsSequence())
                    throw std::runtime_error("WidgetTypes must be a sequence");
                for (const YAML::Node type : types)
                    (void)type.as<std::string>();
            }
            CheckProperty(UIWidget(), "States", source["States"], true);
            (void)UIStyleDependencies(source);
        }
    }
    const char* UITypeName(UIWidgetType type) { return Types[int(type)]; }
    std::shared_ptr<const UIStyleDefaults> ProjectUIStyles() { return std::atomic_load(&Defaults); }
    void SetProjectUIStyles(const std::map<std::string, AssetID>& values)
    {
        UIStyleDefaults defaults;
        for (size_t i = 0; i < std::size(Types); ++i)
            if (auto it = values.find(Types[i]); it != values.end() && it->second.IsValid())
                defaults.Widgets.emplace(UIWidgetType(i), it->second);
        if (auto it = values.find("Item"); it != values.end())
            defaults.Item = it->second;
        if (auto it = values.find("Tooltip"); it != values.end())
            defaults.Tooltip = it->second;
        std::atomic_store(&Defaults, std::make_shared<const UIStyleDefaults>(std::move(defaults)));
    }
    bool UITextKey(const std::string& key)
    {
        return std::find(TextKeys.begin(), TextKeys.end(), key) != TextKeys.end();
    }
    const std::vector<std::string>& UIStyleKeys()
    {
        static const auto keys = [] {
            auto result = TextKeys;
            result.insert(result.end(),
                          {"Color",
                           "BackgroundColor",
                           "FillColor",
                           "Texture",
                           "Material",
                           "DrawMode",
                           "PreserveAspect",
                           "Borders",
                           "UVRect",
                           "CornerRadius",
                           "CornerMode",
                           "BorderWidth",
                           "BorderColor",
                           "Padding",
                           "TransitionDuration"});
            return result;
        }();
        return keys;
    }
    UIResolvedValue ResolveUIValue(const YAML::Node& properties, const std::string& state,
                                   const std::string& key, const UIStyle* style, const UIStyle* project,
                                   const YAML::Node& fallback, bool inherited)
    {
        const auto lookup = [&](const YAML::Node& source, const std::string& name) {
            const YAML::Node states = source["States"];
            if (states)
                if (const YAML::Node block = states[name])
                    return block[key];
            return YAML::Node(YAML::NodeType::Undefined);
        };
        if (const YAML::Node v = lookup(properties, state))
            return {v, UIOrigin::WidgetState};
        if (inherited && properties[key])
            return {properties[key], UIOrigin::Widget};
        if (style && state != "Normal")
            if (const YAML::Node v = lookup(style->Source, state))
                return {v, UIOrigin::StyleState};
        if (properties[key])
            return {properties[key], UIOrigin::Widget};
        if (style)
            if (const YAML::Node v = lookup(style->Source, "Normal"))
                return {v, UIOrigin::Style};
        if (project)
        {
            if (const YAML::Node v = lookup(project->Source, state))
                return {v, UIOrigin::Project};
            if (const YAML::Node v = lookup(project->Source, "Normal"))
                return {v, UIOrigin::Project};
        }
        return {fallback, UIOrigin::Engine};
    }
    std::variant<YAML::Node, AssetError> ParseUIStyle(const std::byte* data, size_t size)
    try
    {
        auto source = YAML::Load(std::string(reinterpret_cast<const char*>(data), size));
        CheckStyle(source);
        return source;
    }
    catch (const std::exception& error)
    {
        return AssetError {AssetErrorCode::InvalidData, std::string("UIStyle: ") + error.what()};
    }
    std::variant<std::string, AssetError> SerializeUIStyle(const YAML::Node& source)
    try
    {
        CheckStyle(source);
        return YAML::Dump(source);
    }
    catch (const std::exception& error)
    {
        return AssetError {AssetErrorCode::InvalidData, std::string("UIStyle: ") + error.what()};
    }
    std::map<AssetID, AssetType> UIStyleDependencies(const YAML::Node& source)
    {
        std::map<AssetID, AssetType> result;
        CollectStates(result, source["States"]);
        return result;
    }
    const std::map<std::string, AssetType>& UIAssetProperties()
    {
        static const std::map<std::string, AssetType> fields {{"Font", AssetType::Font},
                                                              {"Texture", AssetType::Texture},
                                                              {"GamepadTexture", AssetType::Texture},
                                                              {"CursorTexture", AssetType::Texture},
                                                              {"Material", AssetType::Material},
                                                              {"Style", AssetType::UIStyle},
                                                              {"ItemStyle", AssetType::UIStyle},
                                                              {"TooltipStyle", AssetType::UIStyle},
                                                              {"StringTable", AssetType::StringTable},
                                                              {"ItemTemplate", AssetType::UI},
                                                              {"UI", AssetType::UI}};
        return fields;
    }

    const std::map<std::string, UIPropertyInfo>& UIPropertySchema()
    {
        static const auto schema = [] {
            std::map<std::string, UIPropertyInfo> result;
            for (const auto& [name, property] : PropertyChecks())
                result.emplace(name, property.Info);
            return result;
        }();
        return schema;
    }

    std::vector<std::string> UIPropertyNames()
    {
        std::vector<std::string> names;
        for (const auto& [name, check] : PropertyChecks())
            names.push_back(name);
        return names;
    }
    namespace
    {
        constexpr size_t AnimationLimit = 256, TrackLimit = 4096, KeyLimit = 65536;

        unsigned ChannelWidth(const std::string& property)
        {
            if (property == "Opacity" || property == "Rect.Rotation")
                return 1;
            if (property == "Rect.Position" || property == "Rect.Size" || property == "Rect.Scale")
                return 2;
            if (property == "Color" || property == "TextColor")
                return 4;
            if (property.size() > 9 && property.compare(0, 9, "Material.") == 0)
                return 0; // Reflected when the effective material is available.
            throw std::runtime_error("Unknown animation property " + property);
        }

        bool AnimationName(const std::string& name)
        {
            if (name.empty() || name.size() > 128)
                return false;
            for (size_t i = 0; i < name.size();)
            {
                unsigned c = static_cast<unsigned char>(name[i++]);
                if (c < 32 || c == 127 || (c >= 128 && c < 194) || c > 244)
                    return false;
                if (c < 128)
                    continue;
                unsigned count = c < 224 ? 1 : c < 240 ? 2 : 3;
                unsigned code  = c & (63 >> count);
                for (unsigned j = 0; j < count; ++j)
                {
                    if (i == name.size() || (name[i] & 192) != 128)
                        return false;
                    code = (code << 6) | (name[i++] & 63);
                }
                if (code < 160 || (count == 2 && code < 2048) || (count == 3 && code < 65536) ||
                    (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff)
                    return false;
            }
            return true;
        }

        void CheckAnimations(const UIData& data, const std::map<uint64_t, const UIWidget*>& ids)
        {
            if (data.Animations.size() > AnimationLimit)
                throw std::runtime_error("Too many UI animations");
            std::set<std::string> names;
            size_t                tracks = 0, keys = 0;
            for (const auto& animation : data.Animations)
            {
                if (!AnimationName(animation.Name) || !names.insert(animation.Name).second)
                    throw std::runtime_error("Invalid or duplicate animation name " + animation.Name);
                if (!(animation.Length > 0 && animation.Length <= 3600 && animation.FrameRate >= 1 &&
                      animation.FrameRate <= 240))
                    throw std::runtime_error("Invalid duration or frame rate for " + animation.Name);
                std::set<std::pair<uint64_t, std::string>> channels;
                for (const auto& track : animation.Tracks)
                {
                    const unsigned width = ChannelWidth(track.Property);
                    keys += track.Curve.Keys.size();
                    if (++tracks > TrackLimit || keys > KeyLimit)
                        throw std::runtime_error("Too many animation tracks or keys");
                    if (!ids.count(track.WidgetID) || !channels.emplace(track.WidgetID, track.Property).second ||
                        !ValidateTimelineCurve(track.Curve, animation.Length, width ? width : 4))
                        throw std::runtime_error("Invalid track in " + animation.Name + " for widget " +
                                                 std::to_string(track.WidgetID) + " " + track.Property);
                }
            }
            for (const auto& trigger : {data.OnOpen, data.OnClose})
                if (!trigger.empty() && !names.count(trigger))
                    throw std::runtime_error("Unknown UI animation " + trigger);
            for (const auto& entry : ids)
                if (const YAML::Node states = entry.second->Properties["States"])
                    for (const auto& state : states)
                        if (const YAML::Node trigger = state.second["Animation"])
                        {
                            const auto key = state.first.Scalar();
                            if ((key != "Normal" && key != "Hovered" && key != "Pressed" && key != "Selected" &&
                                 key != "Disabled") ||
                                !names.count(trigger.as<std::string>()))
                                throw std::runtime_error("Invalid state animation on " + entry.second->Name);
                        }
        }

        void ReadAnimations(UIData& data, const YAML::Node& root)
        {
            if (root["OnOpen"])
                data.OnOpen = root["OnOpen"].as<std::string>();
            if (root["OnClose"])
                data.OnClose = root["OnClose"].as<std::string>();
            const YAML::Node list = root["Animations"];
            if (!list)
                return;
            if (!list.IsSequence() || list.size() > AnimationLimit)
                throw std::runtime_error("Invalid animation list");
            size_t tracks = 0, keys = 0;
            for (const YAML::Node item : list)
            {
                auto& animation = data.Animations.emplace_back();
                animation.Name  = item["Name"].as<std::string>();
                if (item["Length"])
                    animation.Length = item["Length"].as<double>();
                if (item["FrameRate"])
                    animation.FrameRate = item["FrameRate"].as<double>();
                const YAML::Node rows = item["Tracks"];
                if (!rows)
                    continue;
                if (!rows.IsSequence() || (tracks += rows.size()) > TrackLimit)
                    throw std::runtime_error("Invalid animation track list");
                for (const YAML::Node row : rows)
                {
                    auto& track             = animation.Tracks.emplace_back();
                    track.WidgetID          = row["WidgetID"].as<uint64_t>();
                    track.Property          = row["Property"].as<std::string>();
                    const YAML::Node values = row["Keys"];
                    if ((keys += values.size()) > KeyLimit)
                        throw std::runtime_error("Too many animation keys");
                    track.Curve = DecodeTimelineCurve(values, ChannelWidth(track.Property));
                }
            }
        }
    } // namespace
    std::variant<std::monostate, AssetError> ValidateUI(const UIData& d)
    {
        try
        {
            if (!Finite({d.ReferenceResolution, d.Match, 0}) || d.ReferenceResolution.x <= 0 ||
                d.ReferenceResolution.y <= 0 || d.Match < 0 || d.Match > 1 || int(d.ScaleMode) > 1)
                throw std::runtime_error("Invalid UI reference resolution or scale mode/match");
            std::map<uint64_t, const UIWidget*>                       ids;
            size_t                                                    count = 0;
            std::function<void(const std::vector<UIWidget>&, size_t)> visit = [&](const std::vector<UIWidget>& nodes,
                                                                                  size_t                       depth) {
                std::set<std::string> names;
                if (depth > 128)
                    throw std::runtime_error("UI nesting limit exceeded");
                for (const auto& w : nodes)
                {
                    if (++count > 100000 || !w.ID || !ids.emplace(w.ID, &w).second)
                        throw std::runtime_error("Duplicate or invalid widget ID");
                    if (w.Name.empty() || w.Name.find('/') != std::string::npos || !names.insert(w.Name).second)
                        throw std::runtime_error("Duplicate sibling name or invalid widget name: " + w.Name);
                    if (int(w.Type) < 0 || int(w.Type) >= int(std::size(Types)))
                        throw std::runtime_error("Invalid widget type");
                    if (w.Type == UIWidgetType::ProgressBar &&
                        UIProperty<float>(w, "Max", 1) < UIProperty<float>(w, "Min", 0))
                        throw std::runtime_error("Progress bar maximum is below its minimum");
                    if (w.Type == UIWidgetType::ListView && !w.Children.empty())
                        throw std::runtime_error("Use an item template for List View rows");
                    if (w.Type == UIWidgetType::BackgroundBlur && w.Children.size() > 1)
                        throw std::runtime_error(BlurChildError);
                    CheckRect(w.Rect);
                    if (!w.Properties.IsMap())
                        throw std::runtime_error("Properties must be a map");
                    bool material = false;
                    for (auto p : w.Properties)
                    {
                        if (p.first.Scalar() == "Material" && std::exchange(material, true))
                            throw std::runtime_error("Duplicate widget Material");
                        CheckProperty(w, p.first.as<std::string>(), p.second, false);
                    }
                    if (w.Type == UIWidgetType::UIInstance &&
                        !AssetID::FromString(UIProperty<std::string>(w, "UI", "")).IsValid())
                        throw std::runtime_error("UIInstance requires a UI asset");
                    visit(w.Children, depth + 1);
                }
            };
            visit(d.Widgets, 0);
            CheckAnimations(d, ids);
            (void)UIDependencies(d);
            std::set<std::string> names;
            for (const auto& e : d.Exposed)
            {
                if (e.Name.empty() || !names.insert(e.Name).second || !ids.count(e.WidgetID))
                    throw std::runtime_error("Invalid or duplicate exposed property: " + e.Name);
                UIWidget copy(*ids.at(e.WidgetID));
                if (e.Property != "Visible" && e.Property != "Enabled" && e.Property != "Rect")
                {
                    if (!copy.Properties[e.Property])
                        throw std::runtime_error("Exposed property is absent: " + e.Property);
                    CheckProperty(copy, e.Property, copy.Properties[e.Property], true);
                }
            }
            return std::monostate {};
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, std::string("UI: ") + e.what()};
        }
    }
    std::variant<UIData, AssetError> ParseUISource(const std::byte* bytes, size_t size)
    {
        try
        {
            if (!bytes || size > 16 * 1024 * 1024)
                throw std::runtime_error("Invalid source size");
            auto n = YAML::Load(std::string(reinterpret_cast<const char*>(bytes), size));
            if (!n.IsMap() || (n["Version"] && n["Version"].as<int>() != 1 && n["Version"].as<int>() != 2))
                throw std::runtime_error("Unsupported UI source version");
            UIData d;
            d.ReferenceResolution = UIVec2(n["ReferenceResolution"], d.ReferenceResolution);
            auto mode             = n["ScaleMode"].as<std::string>("ConstantPixelSize");
            if (mode == "ScaleWithScreenSize")
                d.ScaleMode = UIScaleMode::ScaleWithScreenSize;
            else if (mode != "ConstantPixelSize")
                throw std::runtime_error("Unknown scale mode");
            d.Match = n["Match"].as<float>(.5f);
            if (!n["Widgets"] || !n["Widgets"].IsSequence())
                throw std::runtime_error("Widgets must be a sequence");
            size_t             count = 0;
            std::set<uint64_t> migrated;
            for (auto w : n["Widgets"])
                d.Widgets.push_back(ReadWidget(w, 0, count, migrated));
            if (n["Exposed"])
            {
                if (!n["Exposed"].IsSequence())
                    throw std::runtime_error("Exposed must be a sequence");
                for (auto e : n["Exposed"])
                    d.Exposed.push_back(
                        {e["Name"].as<std::string>(), e["WidgetID"].as<uint64_t>(), e["Property"].as<std::string>()});
                // An exposed fill of a migrated Panel follows it; its public name stays.
                for (auto& e : d.Exposed)
                    if (e.Property == "Color" && migrated.count(e.WidgetID))
                        e.Property = "BackgroundColor";
            }
            ReadAnimations(d, n);
            auto valid = ValidateUI(d);
            if (auto e = std::get_if<AssetError>(&valid))
                return *e;
            return d;
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, std::string("UI source: ") + e.what()};
        }
    }
    std::variant<std::string, AssetError> SerializeUISource(const UIData& d)
    {
        auto valid = ValidateUI(d);
        if (auto e = std::get_if<AssetError>(&valid))
            return *e;
        auto text = DumpUISource(d);
        if (text.size() > 16 * 1024 * 1024)
            return AssetError {AssetErrorCode::InvalidData, "UI source exceeds 16 MiB"};
        return text;
    }
    std::string DumpUISource(const UIData& d)
    {
        YAML::Node n;
        n["Version"]             = d.Animations.empty() ? 1 : 2;
        n["ReferenceResolution"] = UIEncode(d.ReferenceResolution);
        n["ScaleMode"] = d.ScaleMode == UIScaleMode::ConstantPixelSize ? "ConstantPixelSize" : "ScaleWithScreenSize";
        n["Match"]     = d.Match;
        n["Widgets"]   = YAML::Node(YAML::NodeType::Sequence);
        for (auto& w : d.Widgets)
            n["Widgets"].push_back(WriteWidget(w));
        for (auto& e : d.Exposed)
        {
            YAML::Node p;
            p["Name"]     = e.Name;
            p["WidgetID"] = e.WidgetID;
            p["Property"] = e.Property;
            n["Exposed"].push_back(p);
        }
        if (!d.OnOpen.empty())
            n["OnOpen"] = d.OnOpen;
        if (!d.OnClose.empty())
            n["OnClose"] = d.OnClose;
        for (const auto& animation : d.Animations)
        {
            YAML::Node item;
            item["Name"]      = animation.Name;
            item["Length"]    = animation.Length;
            item["FrameRate"] = animation.FrameRate;
            item["Tracks"]    = YAML::Node(YAML::NodeType::Sequence);
            for (const auto& track : animation.Tracks)
            {
                YAML::Node row;
                row["WidgetID"] = track.WidgetID;
                row["Property"] = track.Property;
                row["Keys"]     = EncodeTimelineCurve(track.Curve);
                item["Tracks"].push_back(row);
            }
            n["Animations"].push_back(item);
        }
        return YAML::Dump(n);
    }
    std::map<AssetID, AssetType> UIDependencies(const UIData& d) { return UIDependencies(d, {}); }

    std::map<AssetID, AssetType> UIDependencies(const UIData& d, const std::function<const UIData*(AssetID)>& resolve)
    {
        auto defaults = ProjectUIStyles();
        std::map<AssetID, AssetType>                      out;
        std::function<void(const std::vector<UIWidget>&)> visit = [&](const std::vector<UIWidget>& nodes) {
            for (auto& w : nodes)
            {
                if (UIHasItems(w.Type))
                    AddReference(out, defaults->Item, AssetType::UIStyle);
                if (w.Properties["Tooltip"] || w.Properties["TooltipKey"])
                    AddReference(out, defaults->Tooltip, AssetType::UIStyle);
                if (auto it = defaults->Widgets.find(w.Type); it != defaults->Widgets.end())
                    AddReference(out, it->second, AssetType::UIStyle);
                const auto& fields = UIAssetProperties();
                for (const auto& entry : fields)
                {
                    auto id = AssetID::FromString(UIProperty<std::string>(w, entry.first, ""));
                    AddReference(out, id, entry.second);
                }
                if (const YAML::Node icons = w.Properties["Icons"])
                    for (const auto& icon : icons)
                        AddReference(out, AssetID::FromString(icon.second.Scalar()), AssetType::Texture);
                CollectStates(out, w.Properties["States"]);
                if (resolve && w.Type == UIWidgetType::UIInstance && w.Properties["Overrides"])
                    if (auto* source = resolve(AssetID::FromString(UIProperty<std::string>(w, "UI", ""))))
                    {
                        const YAML::Node values = w.Properties["Overrides"];
                        for (const auto& item : source->Exposed)
                        {
                            const YAML::Node value = values[item.Name];
                            if (!value)
                                continue;
                            if (item.Property == "States")
                                CollectStates(out, value);
                            else if (item.Property == "Icons" && value.IsMap())
                            {
                                for (const auto& icon : value)
                                    AddReference(out, AssetID::FromString(icon.second.Scalar()), AssetType::Texture);
                            }
                            else if (value.IsScalar())
                                for (const auto& field : fields)
                                    if (item.Property == field.first)
                                        AddReference(out, AssetID::FromString(value.Scalar()), field.second);
                        }
                        visit(w.Children);
                        continue;
                    }
                // Conservative inventory when the referenced source is unavailable.
                if (w.Type == UIWidgetType::UIInstance && w.Properties["Overrides"])
                    for (auto p : w.Properties["Overrides"])
                    {
                        if (p.second.IsMap())
                        {
                            CollectStates(out, p.second);
                            for (const auto& icon : p.second)
                                if (icon.second.IsScalar())
                                    AddReference(out, AssetID::FromString(icon.second.Scalar()), AssetType::Texture);
                        }
                        else if (p.second.IsScalar())
                        {
                            auto id = AssetID::FromString(p.second.Scalar());
                            AddReference(out, id, AssetType::None);
                        }
                    }
                visit(w.Children);
            }
        };
        visit(d.Widgets);
        return out;
    }
    std::variant<std::monostate, AssetError> UISetProperty(UIWidget& w, const std::string& p, const YAML::Node& v)
    {
        try
        {
            if (p == "Visible")
                w.Visible = v.as<bool>();
            else if (p == "Enabled")
                w.Enabled = v.as<bool>();
            else if (p == "Rect")
            {
                auto r = UIDecodeRect(v);
                CheckRect(r);
                w.Rect = r;
            }
            else
            {
                CheckProperty(w, p, v, true);
                w.Properties[p] = YAML::Clone(v);
            }
            return std::monostate {};
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, std::string("UI property ") + p + ": " + e.what()};
        }
    }
    TextLayoutRequest UITextRequest(const UIWidget& w, glm::vec2 size, float s)
    {
        TextLayoutRequest r;
        r.Text          = UIProperty<std::string>(w, "Text", "");
        r.Language      = UIProperty<std::string>(w, "Language", "");
        r.Size          = UIProperty<float>(w, "Size", 16) * s;
        r.MinimumSize   = UIProperty<float>(w, "MinimumSize", 4) * s;
        r.WrapWidth     = size.x;
        r.BoxHeight     = size.y;
        r.LineSpacing   = UIProperty<float>(w, "LineSpacing", 1);
        r.LetterSpacing = UIProperty<float>(w, "LetterSpacing", 0);
        auto h          = UIProperty<std::string>(w, "HorizontalAlignment", "Left"),
             v          = UIProperty<std::string>(w, "VerticalAlignment", "Top"),
             o          = UIProperty<std::string>(w, "Overflow", "Wrap");
        r.Horizontal    = h == "Center" ? TextHorizontalAlignment::Center :
                          h == "Right"  ? TextHorizontalAlignment::Right :
                                          TextHorizontalAlignment::Left;
        r.Vertical      = v == "Center" ? TextVerticalAlignment::Center :
                          v == "Bottom" ? TextVerticalAlignment::Bottom :
                                          TextVerticalAlignment::Top;
        r.Overflow      = o == "Overflow"    ? TextOverflow::Overflow :
                          o == "Ellipsis"    ? TextOverflow::Ellipsis :
                          o == "ShrinkToFit" ? TextOverflow::ShrinkToFit :
                                               TextOverflow::Wrap;
        return r;
    }
    TextComponent UITextStyle(const UIWidget& w, float s)
    {
        auto          r = UITextRequest(w, {}, s);
        TextComponent c;
        c.Text     = r.Text;
        c.Language = r.Language;
        c.Size     = r.Size;
        const bool textColor = w.Type == UIWidgetType::InputField || w.Properties["TextColor"];
        c.Color = UIVec4(w.Properties[textColor ? "TextColor" : "Color"], glm::vec4(1));
        c.Outline.Width   = UIProperty<float>(w, "OutlineWidth", 0);
        c.Outline.Color   = UIVec4(w.Properties["OutlineColor"], {0, 0, 0, 1});
        c.Shadow.Color    = UIVec4(w.Properties["ShadowColor"], {});
        c.Shadow.Offset   = UIVec2(w.Properties["ShadowOffset"]);
        c.Shadow.Softness = UIProperty<float>(w, "ShadowSoftness", 0);
        return c;
    }
} // namespace Kans
