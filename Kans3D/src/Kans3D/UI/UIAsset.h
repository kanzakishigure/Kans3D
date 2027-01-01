#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <functional>
#include <map>
#include <variant>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Asset.h"
#include "Kans3D/Asset/AssetError.h"
#include "Kans3D/Text/TextComponent.h"
#include "Kans3D/Timeline/TimelineCurve.h"

namespace Kans
{
    enum class UIWidgetType
    {
        Panel,
        Image,
        Text,
        UIInstance,
        Button,
        Toggle,
        Slider,
        ScrollView,
        InputField,
        BackgroundBlur,
        ListView,
        Dropdown,
        ProgressBar,
        Tabs
    };
    inline bool UIInteractive(UIWidgetType t)
    {
        return t == UIWidgetType::Button || t == UIWidgetType::Toggle || t == UIWidgetType::Slider ||
               t == UIWidgetType::ScrollView || t == UIWidgetType::InputField || t == UIWidgetType::ListView ||
               t == UIWidgetType::Dropdown || t == UIWidgetType::Tabs;
    }
    inline constexpr const char* BlurChildError = "Background Blur can hold one child. Use a Panel for more.";
    inline bool                  UIHasItems(UIWidgetType type)
    {
        return type == UIWidgetType::ListView || type == UIWidgetType::Dropdown || type == UIWidgetType::Tabs;
    }
    struct UIStyleDefaults
    {
        std::map<UIWidgetType, AssetID> Widgets;
        AssetID                         Item, Tooltip;
    };
    KANS_API const char* UITypeName(UIWidgetType);
    KANS_API std::shared_ptr<const UIStyleDefaults> ProjectUIStyles();
    KANS_API void                                   SetProjectUIStyles(const std::map<std::string, AssetID>&);
    enum class UIScaleMode
    {
        ConstantPixelSize,
        ScaleWithScreenSize
    };
    struct UIRect
    {
        glm::vec2 AnchorsMin {0}, AnchorsMax {0}, Pivot {.5f};
        glm::vec2 Position {0}, Size {100}, Scale {1};
        glm::vec4 Offsets {0}; // Left, top, right, bottom. Positive offsets inset stretched edges.
        float     Rotation = 0;
    };
    inline bool operator==(const UIRect& a, const UIRect& b)
    {
        return a.AnchorsMin == b.AnchorsMin && a.AnchorsMax == b.AnchorsMax && a.Pivot == b.Pivot &&
               a.Position == b.Position && a.Size == b.Size && a.Scale == b.Scale && a.Offsets == b.Offsets &&
               a.Rotation == b.Rotation;
    }
    struct UIWidget
    {
        uint64_t     ID = 0;
        std::string  Name;
        UIWidgetType Type    = UIWidgetType::Panel;
        bool         Visible = true, Enabled = true;
        UIRect       Rect;
        int          SortOrder = 0;
        // Extensible YAML property bag. Unknown properties survive source/product round trips.
        YAML::Node            Properties {YAML::NodeType::Map};
        std::vector<UIWidget> Children;
        UIWidget() = default;
        KANS_API           UIWidget(const UIWidget&);
        KANS_API UIWidget& operator=(const UIWidget&);
        UIWidget(UIWidget&&) noexcept            = default;
        UIWidget& operator=(UIWidget&&) noexcept = default;
    };
    struct UIExposedProperty
    {
        std::string Name;
        uint64_t    WidgetID = 0;
        std::string Property;
    };
    struct UIAnimationTrack
    {
        uint64_t WidgetID = 0;
        std::string Property;
        TimelineCurve Curve;
    };
    struct UIAnimation
    {
        std::string Name;
        double Length = 1, FrameRate = 30;
        std::vector<UIAnimationTrack> Tracks;
    };
    struct UIData
    {
        glm::vec2                      ReferenceResolution {1920, 1080};
        UIScaleMode                    ScaleMode = UIScaleMode::ConstantPixelSize;
        float                          Match     = .5f;
        std::vector<UIWidget>          Widgets;
        std::vector<UIExposedProperty> Exposed;
        std::vector<UIAnimation> Animations;
        std::string OnOpen, OnClose;
    };
    class UIStyle final : public Asset
    {
    public:
        explicit UIStyle(const YAML::Node& source) : Source(YAML::Clone(source)) {}
        static AssetType GetStaticType() { return AssetType::UIStyle; }
        AssetType GetAssetType() const override { return GetStaticType(); }
        const YAML::Node Source;
    };
    enum class UIOrigin { WidgetState, StyleState, Widget, Style, Project, Engine };
    struct UIResolvedValue
    {
        YAML::Node Value;
        UIOrigin Origin;
    };
    KANS_API const std::vector<std::string>& UIStyleKeys();
    KANS_API bool                            UITextKey(const std::string&);
    KANS_API UIResolvedValue                 ResolveUIValue(const YAML::Node&  properties,
                                                            const std::string& state,
                                                            const std::string& key,
                                                            const UIStyle*     style,
                                                            const UIStyle*     project,
                                                            const YAML::Node&  fallback,
                                                            bool               inherited = false);
    KANS_API std::variant<YAML::Node, AssetError> ParseUIStyle(const std::byte*, size_t);
    KANS_API std::variant<std::string, AssetError> SerializeUIStyle(const YAML::Node&);
    KANS_API std::map<AssetID, AssetType> UIStyleDependencies(const YAML::Node&);
    class UIAsset final : public Asset
    {
    public:
        explicit UIAsset(UIData data) : m_Data(std::move(data)) {}
        static AssetType GetStaticType() { return AssetType::UI; }
        AssetType        GetAssetType() const override { return GetStaticType(); }
        const UIData&    GetData() const { return m_Data; }

    private:
        UIData m_Data;
    };
    template<class T>
    T UIProperty(const UIWidget& w, const std::string& name, T fallback)
    {
        auto n = w.Properties[name];
        return n ? n.as<T>() : fallback;
    }
    KANS_API glm::vec2 UIVec2(const YAML::Node&, glm::vec2 fallback = {});
    KANS_API glm::vec4 UIVec4(const YAML::Node&, glm::vec4 fallback = {});
    KANS_API YAML::Node UIEncode(glm::vec2);
    KANS_API YAML::Node UIEncode(glm::vec4);
    KANS_API YAML::Node UIEncode(const UIRect&);
    KANS_API UIRect     UIDecodeRect(const YAML::Node&);
    KANS_API std::variant<UIData, AssetError> ParseUISource(const std::byte*, size_t);
    KANS_API std::variant<std::string, AssetError> SerializeUISource(const UIData&);
    // The source text as SerializeUISource writes it, without checking the data first (an editor's snapshot of
    // data that may not save yet).
    KANS_API std::string DumpUISource(const UIData&);
    KANS_API std::variant<std::monostate, AssetError> ValidateUI(const UIData&);
    KANS_API std::map<AssetID, AssetType> UIDependencies(const UIData&);
    // Without a source resolver (standalone inventory), a scalar override may be an asset of unknown type.
    KANS_API std::map<AssetID, AssetType> UIDependencies(const UIData&,
                                                         const std::function<const UIData*(AssetID)>& resolve);
    // Every property that the widgets know (the UI Designer has a row for each).
    std::vector<std::string>                 UIPropertyNames();
    // Applies a typed property (or common Visible/Enabled/Rect); reports invalid names/values.
    KANS_API std::variant<std::monostate, AssetError> UISetProperty(UIWidget&, const std::string&, const YAML::Node&);
    TextLayoutRequest                        UITextRequest(const UIWidget&, glm::vec2 size, float pixelScale);
    TextComponent                            UITextStyle(const UIWidget&, float pixelScale);
} // namespace Kans
