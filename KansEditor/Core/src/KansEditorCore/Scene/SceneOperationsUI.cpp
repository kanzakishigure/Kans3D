#include "SceneOperations.h"
#include <array>
#include <exception>
#include <functional>
#include <map>
#include <stdexcept>
#include <system_error>
#include <utility>
#include "Kans3D/Renderer/View/Sorting.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <charconv>
#include <cmath>
#include <set>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Animation/AnimationData.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/MaterialBindings.h"
#include "Kans3D/Asset/Runtime/TextureData.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Core/Utilities/YamlFields.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"
#include "Kans3D/Text/FontAsset.h"
#include "Kans3D/UI/StringTable.h"
#include "Kans3D/UI/UIAsset.h"
#include "Kans3D/UI/UIInstance.h"
#include "KansEditorCore/Animation/ControllerEditing.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "EntityCreation.h"
#include "SceneFieldTypes.h"
#include "KansEditorCore/Assets/SourceEditing.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include "SceneCommandFields.h"

namespace Kans
{
    using namespace SceneCommand;

    namespace
    {
        const std::array<std::string, 5> VisualStates {"Normal", "Hovered", "Pressed", "Selected", "Disabled"};

        template<class T>
        T CheckedUI(std::variant<T, AssetError> value)
        {
            if (auto error = std::get_if<AssetError>(&value))
                throw std::invalid_argument(error->Message);
            return std::get<T>(std::move(value));
        }

        const char* LookProperty(const std::string& key)
        {
            if (key == "itemStyle")
                return "ItemStyle";
            if (key == "tooltipStyle")
                return "TooltipStyle";
            return key == "style" ? "Style" : key == "material" ? "Material" : "BlurRadius";
        }

        void SetLook(UIWidget& widget, const J& fields, const std::string& state)
        {
            Require(state.empty() || std::find(VisualStates.begin(), VisualStates.end(), state) != VisualStates.end(),
                    "Unknown visual state " + state);
            auto& props = widget.Properties;
            for (const std::string key : {"material", "style", "itemStyle", "tooltipStyle", "blurRadius"})
            {
                if (!fields.contains(key))
                    continue;
                const auto& value = fields.at(key);
                Require(state.empty() || key == "material", "Only material can be set for a state");
                const char* property = LookProperty(key);
                if (key == "itemStyle")
                    Require(UIHasItems(widget.Type), "Item style requires a List View, Dropdown or Tabs");
                if (key == "blurRadius")
                {
                    Require(widget.Type == UIWidgetType::BackgroundBlur, "Only Background Blur has a radius");
                    Require(value.is_null() || (value.is_number_integer() && value >= 0 && value <= 32),
                            "Blur radius must be a whole number from 0 to 32");
                }
                else
                {
                    Require(value.is_null() || value.is_string(), key + " must be an asset ID or null");
                    if (key == "material")
                        Require(widget.Type != UIWidgetType::Text && widget.Type != UIWidgetType::UIInstance,
                                "This widget cannot use a material");
                }
                if (value.is_null())
                {
                    if (state.empty())
                        props.remove(property);
                    else if (const YAML::Node states = std::as_const(props)["States"];
                             states && states[state] && props["States"][state].remove(property))
                    {
                        if (!props["States"][state].size())
                            props["States"].remove(state);
                        if (!props["States"].size())
                            props.remove("States");
                    }
                }
                else
                {
                    auto block = state.empty() ? props : props["States"][state];
                    if (value.is_string())
                        block[property] = value.get<std::string>();
                    else
                        block[property] = value.get<int>();
                }
            }
        }

        UIWidget NewWidget(const J& item, uint64_t& next, size_t depth)
        {
            Require(depth <= 128 && item.is_object(), "Invalid widget or too many levels");
            static const std::set<std::string> keys {
                "type",      "name",         "rect",          "text",         "children",   "ui",
                "material",  "style",        "itemStyle",     "tooltipStyle", "states",     "textKey",
                "richText",  "icons",        "stringTable",   "blurRadius",   "items",      "itemTemplate",
                "itemCount", "rowHeight",    "selectedIndex", "tooltip",      "tooltipKey", "tabTitle",
                "tabKey",    "headerHeight", "fillColor",     "min",          "max",        "value",
                "direction", "texture"};
            for (const auto& entry : item.items())
                Require(keys.count(entry.key()), "Unknown widget field " + entry.key());
            UIWidget widget;
            widget.ID        = next++;
            widget.Name = item.at("name").get<std::string>();
            const auto type  = item.at("type").get<std::string>();
            int        index = 0;
            while (index <= int(UIWidgetType::Tabs) && type != UITypeName(UIWidgetType(index)))
                ++index;
            Require(index <= int(UIWidgetType::Tabs), "Unknown widget type " + type);
            widget.Type = UIWidgetType(index);
            for (std::string field : {"items", "itemTemplate", "itemCount", "rowHeight", "selectedIndex", "tooltip",
                                      "tooltipKey", "tabTitle", "tabKey", "headerHeight", "fillColor", "min", "max", "value", "direction"})
                if (item.contains(field))
                {
                    auto value = YAML::Load(item.at(field).dump());
                    if (field == "items" && value.IsSequence())
                        for (YAML::Node option : value)
                            if (option.IsMap())
                                for (const auto& [input, property] :
                                     {std::pair {"text", "Text"}, std::pair {"textKey", "TextKey"}})
                                    if (std::as_const(option)[input])
                                    {
                                        option[property] = YAML::Clone(option[input]);
                                        option.remove(input);
                                    }
                    field.front()            = char(std::toupper(field.front()));
                    widget.Properties[field] = value;
                }
            Require(item.at("rect").is_array() && item.at("rect").size() == 4, "Give x, y, width and height");
            const auto rect = item.at("rect").get<std::array<float, 4>>();
            Require(rect[2] > 0 && rect[3] > 0, "Choose a positive widget size");
            widget.Rect.AnchorsMin = widget.Rect.AnchorsMax = glm::vec2(.5f);
            widget.Rect.Position = {rect[0], rect[1]};
            widget.Rect.Size = {rect[2], rect[3]};
            if (item.contains("ui"))
            {
                Require(type == "UIInstance", "Only UIInstance takes a UI asset");
                widget.Properties["UI"] = item.at("ui").get<std::string>();
            }
            if (item.contains("texture"))
                widget.Properties["Texture"] = item.at("texture").get<std::string>();
            if (type == "Button")
            {
                widget.Properties["Color"] = UIEncode(glm::vec4(.08f, .16f, .3f, 1.f));
                auto& caption              = widget.Children.emplace_back();
                caption.ID                 = next++;
                caption.Type = UIWidgetType::Text;
                caption.Name = "Caption";
                caption.Rect.AnchorsMin = caption.Rect.AnchorsMax = glm::vec2(.5f);
                caption.Rect.Size = widget.Rect.Size;
                caption.Properties["HorizontalAlignment"]         = "Center";
                caption.Properties["VerticalAlignment"]           = "Center";
                caption.Properties["Size"]                        = 32;
                caption.Properties["Text"]                        = item.value("text", "");
            }
            else if (item.contains("text"))
            {
                Require(type == "Text" || type == "InputField", "Use a Text child for a caption");
                widget.Properties["Text"] = item.at("text").get<std::string>();
            }
            if (item.contains("stringTable"))
                widget.Properties["StringTable"] = item.at("stringTable").get<std::string>();
            if (item.contains("textKey"))
                widget.Properties["TextKey"] = item.at("textKey").get<std::string>();
            if (item.contains("richText"))
                widget.Properties["RichText"] = item.at("richText").get<bool>();
            if (item.contains("icons"))
            {
                Require(item.at("icons").is_object(), "Icons must be a map");
                for (const auto& entry : item.at("icons").items())
                    widget.Properties["Icons"][entry.key()] = entry.value().get<std::string>();
            }
            SetLook(widget, item, {});
            if (item.contains("states"))
            {
                Require(item.at("states").is_object(), "Expected a map of states");
                for (const auto& [state, fields] : item.at("states").items())
                {
                    Require(!state.empty() && fields.is_object() && fields.size() == 1 && fields.contains("material"),
                            "Each state takes a material");
                    SetLook(widget, fields, state);
                }
            }
            if (item.contains("children"))
            {
                const auto& children = item.at("children");
                Require(children.is_array(), "Expected a list of children");
                Require(widget.Type != UIWidgetType::BackgroundBlur || children.size() <= 1, BlurChildError);
                for (const auto& child : children)
                    widget.Children.push_back(NewWidget(child, next, depth + 1));
            }
            return widget;
        }

        template<class T>
        Ref<const T> UIProduct(AssetManager* assets, AssetID id)
        {
            Require(assets != nullptr, "Cannot check asset " + id.ToString());
            return CheckedUI(assets->Load<T>(id));
        }

        struct LookProducts
        {
            AssetManager*                         Assets;
            std::map<AssetID, Ref<const UIStyle>> Styles;
            std::map<AssetID, J>                  Parameters;

            void Validate(const std::map<AssetID, AssetType>& refs)
            {
                for (const auto& [id, type] : refs)
                {
                    if (type == AssetType::UIStyle && !Styles.count(id))
                    {
                        auto style = UIProduct<UIStyle>(Assets, id);
                        Styles.emplace(id, style);
                        Validate(UIStyleDependencies(style->Source));
                    }
                    else if (type == AssetType::Material && !Parameters.count(id))
                    {
                        auto        material = UIProduct<MaterialDataAsset>(Assets, id);
                        const auto& data     = material->GetData();
                        auto        program  = UIProduct<ShaderDataAsset>(Assets, data.Shader);
                        const auto& shader   = program->GetData();
                        Require(shader.Domain == ShaderDomain::UI && data.Bindings,
                                "Choose a UI material " + id.ToString());
                        CheckedUI(PackMaterialUniforms(
                            data, shader.Reflection, *data.Bindings, 64 * 1024 * 1024, shader.Domain));
                        for (const auto& texture : data.Textures)
                            UIProduct<TextureAsset>(Assets, texture.Texture);
                        J                     params = J::array();
                        std::set<std::string> names;
                        for (const auto& stage : shader.Reflection)
                            for (const auto& binding : stage.Bindings)
                                if (binding.Set == 1)
                                    for (const auto& member : binding.Members)
                                        if (names.insert(member.Name).second)
                                            params.push_back({{"name", member.Name}, {"width", member.Components}});
                        Parameters.emplace(id, std::move(params));
                    }
                    else if (type == AssetType::Texture)
                    {
                        Require(Assets != nullptr, "Cannot check picture " + id.ToString());
                        auto record = Assets->GetRegistry()->Find(id, Assets->GetTarget());
                        if (record && record->Metadata.Type == AssetType::Sprite)
                            UIProduct<SpriteAsset>(Assets, id);
                        else
                            UIProduct<TextureAsset>(Assets, id);
                    }
                    else if (type == AssetType::Font)
                        UIProduct<FontAsset>(Assets, id);
                    else if (type == AssetType::StringTable)
                        UIProduct<StringTableAsset>(Assets, id);
                    else if (type == AssetType::UI)
                        UIProduct<UIAsset>(Assets, id);
                }
            }
        };

        J LookValue(const YAML::Node& value)
        {
            if (!value || value.IsNull())
                return nullptr;
            if (value.IsSequence())
            {
                J items = J::array();
                for (const YAML::Node child : value)
                    items.push_back(LookValue(child));
                return items;
            }
            if (value.Scalar() == "true" || value.Scalar() == "false")
                return value.as<bool>();
            const auto number = value.as<double>(NAN);
            if (std::isfinite(number))
                return number;
            return value.Scalar();
        }

        J DescribeLook(const UIWidget& widget, const UIWidget* control, const LookProducts& products)
        {
            const auto defaults = ProjectUIStyles();
            const auto ownStyle = AssetID::FromString(UIProperty<std::string>(widget, "Style", ""));
            const bool inherited =
                control && widget.Type == UIWidgetType::Text && !ownStyle.IsValid() &&
                (defaults->Widgets.count(control->Type) || !UIProperty<std::string>(*control, "Style", "").empty());
            const auto& owner    = inherited ? *control : widget;
            const auto  styleID  = AssetID::FromString(UIProperty<std::string>(owner, "Style", ""));
            const auto  project  = defaults->Widgets.find(owner.Type);
            const auto  style    = products.Styles.count(styleID) ? products.Styles.at(styleID).get() : nullptr;
            const auto  fallback = project == defaults->Widgets.end() || !products.Styles.count(project->second) ?
                                       nullptr :
                                       products.Styles.at(project->second).get();
            const auto& props    = widget.Properties;
            J           result   = {{"type", UITypeName(widget.Type)},
                                    {"material", LookValue(props["Material"])},
                                    {"style", LookValue(props["Style"])},
                                    {"tooltipStyle", LookValue(props["TooltipStyle"])}};
            if (UIHasItems(widget.Type))
                result["itemStyle"] = LookValue(props["ItemStyle"]);
            if (widget.Type == UIWidgetType::BackgroundBlur)
            {
                result["blurRadius"]       = UIProperty<int>(widget, "BlurRadius", 8);
                result["blurRadiusOrigin"] = props["BlurRadius"] ? "Widget" : "Engine";
            }
            auto authored = YAML::Clone(props);
            if (widget.Type == UIWidgetType::Text && props["Color"] && !props["TextColor"])
                authored["TextColor"] = YAML::Clone(props["Color"]);
            static const J engine = {{"Material", ""},
                                     {"Texture", ""},
                                     {"Font", ""},
                                     {"DrawMode", "Simple"},
                                     {"PreserveAspect", false},
                                     {"CornerMode", "Fixed"},
                                     {"Size", 16},
                                     {"LineSpacing", 1},
                                     {"HorizontalAlignment", "Left"},
                                     {"VerticalAlignment", "Top"},
                                     {"ShadowOffset", {0, 0}},
                                     {"Color", {1, 1, 1, 1}},
                                     {"BorderColor", {1, 1, 1, 1}},
                                     {"TextColor", {1, 1, 1, 1}},
                                     {"OutlineColor", {0, 0, 0, 1}},
                                     {"ShadowColor", {0, 0, 0, 0}},
                                     {"BackgroundColor", {0, 0, 0, 0}},
                                     {"UVRect", {0, 0, 1, 1}},
                                     {"CornerRadius", {0, 0, 0, 0}},
                                     {"Padding", {0, 0, 0, 0}},
                                     {"Borders", {0, 0, 0, 0}}};
            for (const auto& state : VisualStates)
            {
                auto&            row    = result["states"][state];
                const YAML::Node states = props["States"];
                row["material"]         = states && states[state] ? LookValue(states[state]["Material"]) : J(nullptr);
                for (const auto& key : UIStyleKeys())
                {
                    const bool         useStyle  = !inherited || UITextKey(key);
                    const auto         resolved  = ResolveUIValue(authored,
                                                         state,
                                                         key,
                                                         useStyle ? style : nullptr,
                                                         useStyle ? fallback : nullptr,
                                                         YAML::Node(),
                                                         inherited && useStyle);
                    static const char* origins[] = {
                        "WidgetState", "StyleState", "Widget", "Style", "Project", "Engine"};
                    auto& entry = row["resolved"][key];
                    entry       = {{"origin", origins[int(resolved.Origin)]}, {"value", LookValue(resolved.Value)}};
                    if (resolved.Origin == UIOrigin::Engine)
                        entry["value"] = engine.value(key, J(0));
                    if (key == "Material")
                    {
                        const auto id     = AssetID::FromString(resolved.Value.as<std::string>(""));
                        row["parameters"] = products.Parameters.count(id) ? products.Parameters.at(id) : J::array();
                    }
                }
            }
            return result;
        }

        void CheckAnimationMaterials(const UIData& data, const std::string& name, AssetManager* assets)
        {
            LookProducts products {assets, {}, {}};
            for (const auto& clip : data.Animations)
            {
                if (clip.Name != name)
                    continue;
                std::map<uint64_t, const UIWidget*> widgets;
                auto index = [&](auto&& self, const std::vector<UIWidget>& nodes) -> void {
                    for (const auto& widget : nodes)
                    {
                        widgets.emplace(widget.ID, &widget);
                        self(self, widget.Children);
                    }
                };
                for (const auto& track : clip.Tracks)
                {
                    if (track.Property.compare(0, 9, "Material.") != 0)
                        continue;
                    if (widgets.empty())
                        index(index, data.Widgets);
                    const auto& widget   = *widgets.at(track.WidgetID);
                    const auto  style    = AssetID::FromString(UIProperty<std::string>(widget, "Style", ""));
                    auto        defaults = ProjectUIStyles();
                    if (style.IsValid())
                        products.Validate({{style, AssetType::UIStyle}});
                    if (defaults->Widgets.count(widget.Type))
                        products.Validate({{defaults->Widgets.at(widget.Type), AssetType::UIStyle}});
                    const auto fallback = defaults->Widgets.count(widget.Type) ?
                                              products.Styles.at(defaults->Widgets.at(widget.Type)).get() :
                                              nullptr;
                    bool found = false;
                    for (const auto& state : VisualStates)
                    {
                        auto resolved = ResolveUIValue(widget.Properties,
                                                       state,
                                                       "Material",
                                                       style.IsValid() ? products.Styles.at(style).get() : nullptr,
                                                       fallback,
                                                       YAML::Node(),
                                                       false);
                        auto id       = AssetID::FromString(resolved.Value.as<std::string>(""));
                        if (!id.IsValid())
                            continue;
                        products.Validate({{id, AssetType::Material}});
                        for (const auto& parameter : products.Parameters.at(id))
                            if (parameter.at("name") == track.Property.substr(9) &&
                                ValidateTimelineCurve(track.Curve, clip.Length, parameter.at("width").get<unsigned>()))
                                found = true;
                    }
                    Require(found, "No matching material parameter " + track.Property + " on " + widget.Name);
                }
            }
        }

        J AnimationFile(const fs::path&                                       file,
                        const std::string&                                    op,
                        const J&                                              args,
                        UIData&                                               data,
                        std::string                                           revision,
                        const std::function<std::string(const std::string&)>& save,
                        AssetManager*                                         assets)
        {
            const bool  edit     = op == "ui_animation_set";
            bool        changed  = false;
            if (edit)
            {
                Require(!args.contains("revision") || revision == args.at("revision"),
                        "UI file changed. Read it again.");
                Require(args.contains("animation") || args.contains("remove") || args.contains("onOpen") ||
                            args.contains("onClose") || args.contains("states"),
                        "Choose an animation or a trigger");
                Require(!args.contains("animation") || !args.contains("remove"), "Choose one animation operation");
                Require((fs::status(file).permissions() & (fs::perms::owner_write | fs::perms::group_write |
                                                           fs::perms::others_write)) != fs::perms::none,
                        "UI file is read-only");
                auto before = DumpUISource(data);
                auto node   = YAML::Load(before);
                if (args.contains("animation") || args.contains("remove"))
                {
                    const bool remove = args.contains("remove");
                    const auto name = (remove ? args.at("remove") : args.at("animation").at("Name")).get<std::string>();
                    auto&      clips = data.Animations;
                    auto       it =
                        std::find_if(clips.begin(), clips.end(), [&](const auto& clip) { return clip.Name == name; });
                    if (remove)
                    {
                        Require(it != clips.end(), "Unknown animation " + name);
                        node["Animations"].remove(size_t(it - clips.begin()));
                    }
                    else if (it != clips.end())
                        node["Animations"][size_t(it - clips.begin())] = Encode(args.at("animation"));
                    else
                        node["Animations"].push_back(Encode(args.at("animation")));
                }
                for (const std::string key : {"onOpen", "onClose"})
                    if (args.contains(key))
                        node[key == "onOpen" ? "OnOpen" : "OnClose"] = args.at(key).get<std::string>();
                if (args.contains("states"))
                    for (const auto& assignment : args.at("states"))
                    {
                        const auto& field  = assignment.at("widgetID");
                        const auto  text   = field.is_string() ? field.get<std::string>() : field.dump();
                        uint64_t    id     = 0;
                        auto        parsed = std::from_chars(text.data(), text.data() + text.size(), id);
                        Require(parsed.ec == std::errc {} && parsed.ptr == text.data() + text.size(),
                                "Invalid widget ID");
                        const auto state = assignment.at("state").get<std::string>();
                        const auto name  = assignment.at("animation").get<std::string>();
                        Require(std::find(VisualStates.begin(), VisualStates.end(), state) != VisualStates.end(),
                                "Unknown widget state");
                        auto apply = [&](auto&& self, YAML::Node widgets) -> bool {
                            for (YAML::Node widget : widgets)
                            {
                                if (widget["ID"].as<uint64_t>() == id)
                                {
                                    auto block = widget["Properties"]["States"][state];
                                    if (name.empty())
                                        block.remove("Animation");
                                    else
                                        block["Animation"] = name;
                                    return true;
                                }
                                if (widget["Children"] && self(self, widget["Children"]))
                                    return true;
                            }
                            return false;
                        };
                        Require(apply(apply, node["Widgets"]), "Unknown widget ID " + std::to_string(id));
                    }
                const auto yaml = YAML::Dump(node);
                data = CheckedUI(ParseUISource(reinterpret_cast<const std::byte*>(yaml.data()), yaml.size()));
                if (args.contains("animation"))
                    CheckAnimationMaterials(data, args.at("animation").at("Name").get<std::string>(), assets);
                const auto source = CheckedUI(SerializeUISource(data));
                changed           = source != before;
                if (changed)
                    revision = save(source);
            }
            J result = {{"file", file.generic_u8string()}, {"changed", changed}, {"revision", revision}};
            if (op == "ui_animation_sample")
            {
                const auto   name    = args.at("name").get<std::string>();
                const double seconds = args.at("seconds").get<double>();
                Require(std::isfinite(seconds), "Choose a finite time");
                auto& values = result["values"] = J::array();
                for (const auto& clip : data.Animations)
                    if (clip.Name == name)
                    {
                        for (const auto& track : clip.Tracks)
                            if (!track.Curve.Keys.empty())
                            {
                                auto value = track.Curve.Sample(seconds);
                                if (track.Property == "Opacity")
                                    value.x = std::clamp(value.x, 0.f, 1.f);
                                if (track.Property == "Rect.Size")
                                    value = glm::max(value, glm::vec4(0));
                                values.push_back({{"widgetID", std::to_string(track.WidgetID)},
                                                  {"property", track.Property},
                                                  {"value", {value.x, value.y, value.z, value.w}}});
                            }
                        return result;
                    }
                throw std::invalid_argument("Unknown UI animation " + name);
            }
            result["onOpen"]  = data.OnOpen;
            result["onClose"] = data.OnClose;
            auto& states = result["states"] = J::array();
            auto  visit                     = [&](auto&& self, const std::vector<UIWidget>& nodes) -> void {
                for (const auto& w : nodes)
                {
                    if (const YAML::Node blocks = w.Properties["States"])
                        for (const auto& entry : blocks)
                            if (const YAML::Node value = entry.second["Animation"])
                                states.push_back({{"widgetID", std::to_string(w.ID)},
                                                  {"state", entry.first.Scalar()},
                                                  {"animation", value.Scalar()}});
                    self(self, w.Children);
                }
            };
            visit(visit, data.Widgets);
            auto& clips = result["animations"] = J::array();
            for (const auto& clip : data.Animations)
            {
                J tracks = J::array();
                for (const auto& track : clip.Tracks)
                {
                    J keys = J::array();
                    for (const YAML::Node key : EncodeTimelineCurve(track.Curve))
                    {
                        J fields = J::object();
                        for (const auto& field : key)
                            fields[field.first.Scalar()] = LookValue(field.second);
                        keys.push_back(std::move(fields));
                    }
                    tracks.push_back({{"WidgetID", std::to_string(track.WidgetID)},
                                      {"Property", track.Property},
                                      {"Keys", std::move(keys)}});
                }
                clips.push_back({{"Name", clip.Name},
                                 {"Length", clip.Length},
                                 {"FrameRate", clip.FrameRate},
                                 {"Tracks", std::move(tracks)}});
            }
            return result;
        }
    } // namespace

    static J CheckScreen(const UIData& data, AssetManager* assets, const J& args)
    {
        UIInstance expanded(CreateRef<UIAsset>(data), [assets](AssetID id) { return UIProduct<UIAsset>(assets, id); });
        CheckedUI(expanded.Refresh());
        J      errors = J::array(), missing = J::array(), dependencies = J::array();
        size_t count = 0;
        std::map<AssetID, Ref<const StringTableAsset>> tables;
        std::map<AssetID, Ref<const UIAsset>>          sources;
        for (const auto& [id, type] : UIDependencies(data, [&](AssetID child) {
                 auto& asset = sources[child];
                 if (!asset)
                     asset = UIProduct<UIAsset>(assets, child);
                 return &asset->GetData();
             }))
            dependencies.push_back(id.ToString());
        auto visit = [&](auto&& self, const std::vector<UIRuntimeWidget>& nodes, AssetID parent) -> void {
            for (const auto& node : nodes)
            {
                ++count;
                auto id = AssetID::FromString(UIProperty<std::string>(node.Data, "StringTable", ""));
                if (!id.IsValid())
                    id = parent;
                auto checkKey = [&](const std::string& key, const std::string& fallback) {
                    if (key.empty() || (!id.IsValid() && !fallback.empty()))
                        return;
                    if (id.IsValid() && !tables.count(id))
                        tables[id] = UIProduct<StringTableAsset>(assets, id);
                    if (!tables[id] || !tables[id]->Data.Entries.count(key))
                    {
                        missing.push_back(key);
                        errors.push_back(node.Path + ": unknown key " + key);
                    }
                };
                checkKey(UIProperty<std::string>(node.Data, "TooltipKey", ""),
                         UIProperty<std::string>(node.Data, "Tooltip", ""));
                checkKey(UIProperty<std::string>(node.Data, "TabKey", ""),
                         UIProperty<std::string>(node.Data, "TabTitle", ""));
                if (const YAML::Node items = node.Data.Properties["Items"])
                    for (const YAML::Node item : items)
                        if (item.IsMap())
                            checkKey(item["TextKey"].as<std::string>(""), item["Text"].as<std::string>(""));
                if (node.Data.Type == UIWidgetType::Text)
                {
                    auto key   = UIProperty<std::string>(node.Data, "TextKey", "");
                    bool rich  = UIProperty<bool>(node.Data, "RichText", false);
                    auto check = [&](const std::string& value, const std::string& field) {
                        if (rich && !ParseRichText(value))
                            errors.push_back(node.Path + " " + field + ": invalid markup");
                    };
                    check(UIProperty<std::string>(node.Data, "Text", ""), "Text");
                    if (!key.empty())
                    {
                        if (id.IsValid() && !tables.count(id))
                            tables[id] = UIProduct<StringTableAsset>(assets, id);
                        auto table = tables[id];
                        if (!table || !table->Data.Entries.count(key))
                        {
                            missing.push_back(key);
                            errors.push_back(node.Path + " TextKey: unknown key " + key);
                        }
                        else if (args.contains("locale"))
                            check(table->Data.Lookup(key, args.at("locale").get<std::string>())->second, key);
                        else
                            for (const auto& [tag, value] : table->Data.Entries.at(key))
                                check(value, key + " " + tag);
                    }
                }
                self(self, node.Children, id);
            }
        };
        visit(visit, expanded.Widgets(), {});
        return {{"valid", errors.empty()},
                {"errors", errors},
                {"warnings", J::array()},
                {"dependencies", dependencies},
                {"widgetCount", count},
                {"missingKeys", missing},
                {"changed", false}};
    }

    J SourceEditing::CheckUIFile(const Access&      access,
                                 Kind               kind,
                                 const std::string& current,
                                 const std::string& snapshot,
                                 const J&           args,
                                 bool               validate)
    {
        if (kind == Kind::Strings)
        {
            J missing = J::array();
            if (validate)
            {
                auto table =
                    CheckedUI(ParseStringTable(reinterpret_cast<const std::byte*>(snapshot.data()), snapshot.size()));
                for (const auto& [key, row] : table.Entries)
                    for (const auto& tag : table.Locales)
                        if (!row.count(tag))
                            missing.push_back({{"key", key}, {"locale", tag}});
            }
            return {{"valid", true}, {"missing", missing}};
        }
        auto*        assets = access.Tools.Assets ? access.Tools.Assets() : nullptr;
        LookProducts products {assets, {}, {}};
        if (kind == Kind::UIStyle)
        {
            products.Validate(UIStyleDependencies(YAML::Load(snapshot)));
            return {{"valid", true}};
        }
        auto parse = [](const std::string& text) {
            return CheckedUI(ParseUISource(reinterpret_cast<const std::byte*>(text.data()), text.size()));
        };
        auto                                  data = parse(snapshot);
        auto                                  old  = UIDependencies(current.empty() ? UIData {} : parse(current));
        std::map<AssetID, Ref<const UIAsset>> screens;
        auto                                  load = [&](AssetID id) -> Ref<const UIAsset> {
            auto& child = screens[id];
            if (!child && validate)
                child = UIProduct<UIAsset>(assets, id);
            if (!child)
            {
                auto asset     = CreateRef<UIAsset>(parse(access.Source(id, "UI")));
                asset->assetID = id;
                child          = asset;
            }
            return child;
        };
        for (const auto& [id, type] : UIDependencies(data, [&](AssetID id) { return &load(id)->GetData(); }))
        {
            if (type == AssetType::UI)
                load(id);
            else if (validate)
                products.Validate({{id, type}});
            else if (!old.count(id) || old.at(id) != type)
            {
                if (type == AssetType::UIStyle || type == AssetType::StringTable)
                {
                    const auto text = access.Source(id, AssetTypeName(type));
                    Get(type == AssetType::UIStyle ? Kind::UIStyle : Kind::Strings).Snapshot(text);
                }
                else
                    products.Validate({{id, type}});
            }
        }
        if (!screens.empty())
        {
            UIInstance expanded(CreateRef<UIAsset>(data), load);
            CheckedUI(expanded.Refresh());
            auto visit = [&](auto&& self, const std::vector<UIRuntimeWidget>& nodes, bool row) -> void {
                for (const auto& node : nodes)
                {
                    if (node.List)
                    {
                        Require(!row, "An item template cannot contain another List View: " + node.Path);
                        auto id = AssetID::FromString(UIProperty<std::string>(node.Data, "ItemTemplate", ""));
                        if (id.IsValid())
                        {
                            UIInstance item(load(id), load);
                            CheckedUI(item.Refresh());
                            self(self, item.Widgets(), true);
                        }
                    }
                    self(self, node.Children, row);
                }
            };
            visit(visit, expanded.Widgets(), false);
        }
        for (const auto& clip : data.Animations)
            CheckAnimationMaterials(data, clip.Name, assets);
        if (validate)
            return CheckScreen(data, assets, args);
        return {{"valid", true}};
    }

    bool SceneOperations::IsUIFile(const std::string& op)
    {
        return op.rfind("strings_", 0) == 0 || op == "ui_validate" || op == "ui_new" || op == "ui_visual_get" ||
               op == "ui_visual_set" || op == "ui_animations" || op == "ui_animation_sample" ||
               op == "ui_animation_set";
    }

    J SceneOperations::UIFile(const fs::path&                             directory,
                              const std::string&                          op,
                              const J&                                    args,
                              AssetManager*                               assets,
                              const std::function<bool(const fs::path&)>& dirty,
                              AssetDocuments*                             shared)
    {
        Check(op, args, OperationAccess::Edit);
        Require(!directory.empty(), "Open a project first");
        auto newFile = [&](const std::string& extension) {
            const auto name = args.at("name").get<std::string>();
            Require(!name.empty() && name.find_first_of("/\\:") == name.npos && name.find('\0') == name.npos,
                    "Choose a file name without a folder");
            return fs::canonical(directory) / fs::u8path(name + extension);
        };
        AssetDocuments localDocuments;
        localDocuments.Assets = [assets] { return assets; };
        auto& documents       = shared ? *shared : localDocuments;
        auto  relativeName    = [&](const fs::path& file) {
            return file.lexically_relative(fs::canonical(directory)).generic_u8string();
        };
        J    read;
        auto load = [&](const fs::path& file) {
            read = documents.Call(directory, nullptr, "read", {{"asset", relativeName(file)}}, false);
            return read.at("value").dump();
        };
        auto save = [&](const fs::path& file, const std::string& text) {
            auto path  = relativeName(file);
            auto value = SourceEditing::UIFields(text);
            if (read.is_null())
                return documents.Call(directory,
                                      nullptr,
                                      "create",
                                      {{"kind", file.extension().string().substr(1)}, {"path", path}, {"value", value}},
                                      false);
            Require(!read.at("dirty").get<bool>(), "Save or revert the UI draft first");
            J step = {{"op", "write"},
                      {"asset", path},
                      {"path", "source"},
                      {"value", value},
                      {"revision", read.at("revision")}};
            return documents.Call(directory, nullptr, "batch", {{"steps", J::array({step})}, {"save", true}}, false);
        };
        if (op.rfind("strings_", 0) == 0)
        {
            bool        createTable = op == "strings_new";
            StringTable table {"en", {"en"}, {}};
            fs::path    path;
            if (createTable)
            {
                path = newFile(".kstrings");
            }
            else
            {
                auto name     = args.at("file").get<std::string>();
                auto relative = fs::u8path(name);
                Require(!relative.has_root_path() && relative.extension() == ".kstrings" &&
                            name.find('\0') == name.npos && name.find(':') == name.npos &&
                            std::find(relative.begin(), relative.end(), "..") == relative.end(),
                        "Choose an asset-relative .kstrings file");
                auto root  = fs::canonical(directory);
                path       = fs::canonical(root / relative);
                auto local = path.lexically_relative(root);
                Require(!local.empty() && *local.begin() != ".." && path.extension() == ".kstrings" &&
                            fs::is_regular_file(path),
                        "Choose a string table inside the asset folder");
                Require(!dirty || !dirty(path), "Save or revert unsaved changes first");
                auto text = load(path);
                table     = CheckedUI(ParseStringTable(reinterpret_cast<const std::byte*>(text.data()), text.size()));
            }
            const bool write = createTable || op == "strings_set";
            if (write)
            {
                table.DefaultLocale = args.value("defaultLocale", table.DefaultLocale);
                if (createTable)
                    table.Locales = {table.DefaultLocale};
                table.Locales = args.value("locales", table.Locales);
                if (args.value("replaceEntries", false))
                    table.Entries.clear();
                if (args.contains("entries"))
                {
                    Require(args.at("entries").is_object(), "Entries must be a key map");
                    for (const auto& [key, row] : args.at("entries").items())
                    {
                        if (row.is_null())
                            table.Entries.erase(key);
                        else
                        {
                            Require(row.is_object(), "Expected translations for " + key);
                            auto& translations = table.Entries[key];
                            for (const auto& [language, value] : row.items())
                                if (value.is_null())
                                    translations.erase(language);
                                else
                                    translations[language] = value.get<std::string>();
                            if (translations.empty())
                                table.Entries.erase(key);
                        }
                    }
                }
                auto text = CheckedUI(SerializeStringTable(table));
                table     = CheckedUI(ParseStringTable(reinterpret_cast<const std::byte*>(text.data()), text.size()));
                save(path, text);
            }
            J result = {{"file", path.generic_u8string()},
                        {"source_path", path.lexically_relative(fs::canonical(directory)).generic_u8string()},
                        {"changed", write},
                        {"valid", true},
                        {"locales", table.Locales},
                        {"defaultLocale", table.DefaultLocale}};
            if (op == "strings_get")
                result["entries"] = table.Entries;
            if (op == "strings_missing" || op == "strings_check")
            {
                result["missing"] =
                    documents.Call(directory, nullptr, "validate", {{"asset", relativeName(path)}}, false)
                        .at("missing");
            }
            return result;
        }
        const bool      create = op == "ui_new";
        const bool      edit   = op == "ui_visual_set";
        UIData          data;
        fs::path        file;
        UIWidget*       selected = nullptr;
        const UIWidget* control  = nullptr;
        bool                         changed  = false;
        std::map<AssetID, AssetType> introduced;
        if (create)
        {
            file           = newFile(".kui");
            data.ScaleMode = UIScaleMode::ScaleWithScreenSize;
            uint64_t next  = 1;
            for (const auto& item : args.at("widgets"))
                data.Widgets.push_back(NewWidget(item, next, 1));
            save(file, DumpUISource(data));
            return {{"file", file.generic_u8string()}, {"changed", true}};
        }
        else
        {
            const bool animations = op == "ui_animations" || op == "ui_animation_sample" || op == "ui_animation_set";
            Require(args.contains("file") != args.contains("asset"), "Choose a UI file");
            const auto path     = args.at(args.contains("file") ? "file" : "asset").get<std::string>();
            const auto relative = fs::u8path(path);
            Require(!relative.has_root_path() && relative.extension() == ".kui" && path.find('\0') == path.npos &&
                        path.find(':') == path.npos &&
                        std::find(relative.begin(), relative.end(), "..") == relative.end(),
                    "Choose a .kui file relative to the asset folder");
            const auto root  = fs::canonical(directory);
            file             = fs::canonical(root / relative);
            const auto local = file.lexically_relative(root);
            Require(!local.empty() && *local.begin() != ".." && file.extension() == ".kui" && fs::is_regular_file(file),
                    "Choose a UI file inside the asset folder");
            Require(!dirty || !dirty(file), "Save or revert unsaved changes to " + path + " first");
            if (op == "ui_validate")
                return documents.Call(directory, nullptr, "validate", args, false);
            auto text = load(file);
            data      = CheckedUI(ParseUISource(reinterpret_cast<const std::byte*>(text.data()), text.size()));
            if (animations)
                return AnimationFile(
                    file,
                    op,
                    args,
                    data,
                    read.at("revision").get<std::string>(),
                    [&](const std::string& source) { return save(file, source).at("revision").get<std::string>(); },
                    assets);
            const auto widgetPath = args.at("widget").get<std::string>();
            auto*      nodes      = &data.Widgets;
            size_t     start      = 0;
            for (;;)
            {
                const auto slash = widgetPath.find('/', start);
                const auto part  = widgetPath.substr(start, slash - start);
                auto it = std::find_if(nodes->begin(), nodes->end(), [&](const UIWidget& w) { return w.Name == part; });
                Require(it != nodes->end(),
                        "Widget not found " + widgetPath + ". Use the full slash path from the root widget");
                selected = &*it;
                if (slash == widgetPath.npos)
                    break;
                if (selected->Type == UIWidgetType::UIInstance)
                    control = nullptr;
                else if (UIInteractive(selected->Type) && selected->Type != UIWidgetType::ScrollView)
                    control = selected;
                nodes = &selected->Children;
                start = slash + 1;
            }
            if (edit)
            {
                Require((fs::status(file).permissions() & (fs::perms::owner_write | fs::perms::group_write |
                                                           fs::perms::others_write)) != fs::perms::none,
                        "UI file is read-only");
                Require(args.contains("itemStyle") || args.contains("tooltipStyle") || args.contains("style") ||
                            args.contains("blurRadius") || args.contains("material"),
                        "Choose at least one look value");
                const auto before = YAML::Dump(selected->Properties);
                const auto state  = args.value("state", "");
                Require(!args.contains("state") || !state.empty(), "Choose a visual state");
                J                look  = args;
                const YAML::Node props = selected->Properties;
                for (const std::string key : {"style", "itemStyle", "tooltipStyle", "material"})
                {
                    if (!args.contains(key) || !args.at(key).is_string())
                        continue;
                    auto value = args.at(key).get<std::string>();
                    if (!value.empty() && value != AssetID().ToString() && !AssetID::FromString(value).IsValid() &&
                        documents.Rows)
                    {
                        value =
                            SourceEditing::Reference(documents.Rows(), value, key == "material" ? "Material" : "UIStyle")
                                .at("id")
                                .get<std::string>();
                        look[key] = value;
                    }
                    const auto       id    = AssetID::FromString(value);
                    const YAML::Node block = state.empty()   ? props :
                                             props["States"] ? props["States"][state] :
                                                               YAML::Node();
                    if (id.IsValid() && (!block || block[LookProperty(key)].as<std::string>("") != value))
                        introduced[id] = key == "material" ? AssetType::Material : AssetType::UIStyle;
                }
                SetLook(*selected, look, state);
                changed = before != YAML::Dump(selected->Properties);
            }
        }
        const auto   source = CheckedUI(SerializeUISource(data));
        LookProducts products {assets, {}, {}};
        const auto   dependencies = UIDependencies(data);
        products.Validate(introduced);
        J missing = J::object();
        for (const auto& ref : dependencies)
            try
            {
                products.Validate({ref});
            }
            catch (const std::exception& error)
            {
                missing[ref.first.ToString()] = error.what();
            }
        J result = DescribeLook(*selected, control, products);
        if (!missing.empty())
            result["missingAssets"] = std::move(missing);
        result["file"]    = file.generic_u8string();
        result["changed"] = changed;
        result["id"]      = selected->ID;
        if (changed)
            save(file, source);
        return result;
    }
} // namespace Kans
