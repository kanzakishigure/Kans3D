#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <functional>
#include <set>
#include <unordered_map>
#include "Kans3D/Asset/Runtime/ModelData.h"
#include "UIAsset.h"
namespace Kans
{
    class AssetManager;
    class StringTableAsset;
    const std::string& UILocale();
    bool SetUILocale(std::string locale);
    struct UILabel
    {
        std::string Text, Language;
        std::optional<RichText> Rich;
    };
    using UIAssetResolver = std::function<Ref<const UIAsset>(AssetID)>;
    enum class UIVisualState
    {
        Normal,
        Hover,
        Pressed,
        Disabled,
        Selected
    };
    struct UIStateOverride
    {
        std::string   WidgetPath;
        UIVisualState State = UIVisualState::Normal;
        bool          operator==(const UIStateOverride& other) const
        {
            return WidgetPath == other.WidgetPath && State == other.State;
        }
    };
    struct UIShape
    {
        glm::vec4 CornerRadius {0};
        float HalfHeight = 0; // Weight during a fade, resolved after aspect fitting.
        float BorderWidth = 0;
        glm::vec4 BorderColor {1};

        static UIShape Read(const YAML::Node& properties, const YAML::Node& state = {});
        glm::vec4 Radii(glm::vec2 size, float pixelScale) const;
    };
    using UIStyleResolver = std::function<Ref<const UIStyle>(AssetID)>;
    struct UIAppearance
    {
        YAML::Node Properties;
        UIShape Shape;
        glm::vec4 Fill {1}, Text {1};
        float Duration = 0;
        AssetID Texture;
        bool StateTexture = false;
    };
    struct ShaderData;
    struct UIAnimationPose
    {
        std::optional<glm::vec2> Position, Size, Scale;
        std::optional<float> Rotation, Opacity;
        std::optional<glm::vec4> Color, TextColor;
        Ref<InstanceMaterialParameters> Parameters;
        UIRect Rect;
    };
    struct UIListState
    {
        double                                Offset = 0, Reported = 0;
        std::optional<float>                  Position;
        int                                   First = -1, Pending = -1, Count = 0;
        float                                 RowHeight = 32;
        AssetID                               Template;
        bool                                  Rejected = false;
        float                                 Height   = 0;
        Ref<const UIAsset>                    Source;
        std::map<AssetID, Ref<const UIAsset>> Dependencies;
        bool                                  OverLimit = false;
    };
    struct UIRuntimeWidget
    {
        UIWidget Data;
        std::optional<UIListState>             List;
        bool                                   InactivePage = false;
        std::vector<UIRuntimeWidget>           Captions;
        AssetID                                TableID;
        std::optional<glm::vec4>               RowInk;
        int                                    RowIndex     = -1;
        bool                                   NeedsBinding = false;
        int                                    ItemCount() const;
        int                                    Selection() const;
        glm::vec2                              ListPosition() const;
        std::string                            ItemText(int index) const;
        std::shared_ptr<const UILabel> Label;
        KANS_API TextLayoutRequest             TextRequest(glm::vec2 size, float scale) const;
        Ref<UIAnimationPose> Pose;
        void ResolveAnimatedRect();
        const UIRect& EffectiveRect() const { return Pose ? Pose->Rect : Data.Rect; }
        const Ref<InstanceMaterialParameters>& EffectiveParameters() const
        {
            return Pose && Pose->Parameters ? Pose->Parameters : Parameters;
        }
        YAML::Node Authored {YAML::NodeType::Undefined};
        AssetID                             StyleID, ProjectID, ItemStyle, TooltipStyle;
        std::map<std::string, UIAppearance> Looks;
        bool Interactive = false, Interactable = false, Styled = false;
        float                               Duration = 0, StateProgress = 1;
        AssetID                             VisualMaterial;
        std::optional<AssetID>              MaterialOverride;
        AssetID                             Material() const { return MaterialOverride.value_or(VisualMaterial); }
        // Only unverified writes belong to a particular material. Verified values follow compatible states.
        mutable std::map<std::pair<std::string, uint32_t>, AssetID> PendingParameters;
        void                            ValidatePendingParameters(const ShaderData& shader) const;
        Ref<InstanceMaterialParameters> Parameters;
        glm::vec4 TextTint {1}, TextFrom {1}, TextTo {1};
        // Unique within a surface. A zero token requests new vertices at the next layout.
        uint64_t GeometryToken = 0;
        size_t   TreeOrder = 0;
        // Instance IDs prefix the source widget ID, so repeated reusable widgets have independent state.
        std::string           Key, Path;
        glm::vec2             Size {0};
        glm::mat4             Transform {1}; // Widget local Y-down pixels -> canvas pixels.
        glm::vec4             Bounds {0}, Clip {0};
        bool                  Visible = true, Enabled = true, LayoutDirty = true;
        bool                  RectDirty = true, MeasureDirty = true, GroupDirty = true;
        bool                  Driven = false;
        glm::vec2             MeasureAvailable {-1};
        glm::vec2             Preferred {0}, LayoutPosition {0}, LayoutSize {0};
        glm::vec4             Tint {1};
        AssetID                               PictureID;
        AssetID                               SpriteLibrary;
        std::shared_ptr<struct SpriteClock>   SpritePlayer;
        uint32_t                              DrawnCaret = 0, DrawnAnchor = 0;
        bool                                  DrawnBlink = false;
        AssetID               VisualTexture, GamepadTexture, CursorTexture;
        bool                  HasVisualTexture = false;
        std::string           VisualState;
        glm::vec4             FadeFrom {1}, FadeTo {1};
        UIShape               Shape, ShapeFrom, ShapeTo;
        float                 FadeTime = 0;
        uint32_t              Caret = 0, Anchor = 0;
        std::string           EditOriginal;
        std::shared_ptr<struct UIInputMethod> Composition;
        std::vector<uint32_t> EditBoundaries;            // Display caret index -> original UTF-8 byte boundary.
        glm::vec2  TextScroll {0}, ScrollOffset {0}, ScrollVelocity {0}, ElasticOffset {0}, ExternalOffset {0};
        float      CaretTime = 0;
        bool       Editing = false, CaretVisible = false;
        float      Opacity = 1;
        TextLayout Text;
        Ref<const FontAsset> Font;
        YAML::Node State {YAML::NodeType::Map}; // UI4/UI5 state survives rebuilds by source ID within instance scope.
        std::vector<UIRuntimeWidget> Children;
    };
    class UIInstance
    {
    public:
        explicit UIInstance() : UIInstance(Ref<const UIAsset> {}) {}
        explicit KANS_API UIInstance(Ref<const UIAsset> asset, UIAssetResolver resolver = {});
        KANS_API          UIInstance(AssetID asset, UIAssetResolver resolver);
        // Transactional rebuild on root/nested pointer changes. Last good tree remains usable on failure/loading.
        KANS_API std::variant<bool, AssetError> Refresh();
        KANS_API void                           SetTableAssets(AssetManager* assets);
        KANS_API void                           SetPreviewLocale(std::string locale);
        KANS_API void SetStyles(UIStyleResolver resolver, std::map<UIWidgetType, AssetID> defaults = {});
        using FontResolver = std::function<Ref<const FontAsset>(AssetID)>;
        KANS_API void          Update(glm::vec2 canvasSize, FontSystem* fonts = nullptr, FontResolver fontsByID = {});
        void                   Tick(float              seconds,
                                    const std::string& hovered = {},
                                    const std::string& pressed = {},
                                    const std::string& focused = {});
        bool                   PlaySprite(const std::string& path, const std::string& name);
        KANS_API bool          PlayAnimation(const std::string& name, const std::string& placement = {});
        bool StopAnimation(const std::string& name, const std::string& placement = {});
        bool IsAnimationPlaying(const std::string& name, const std::string& placement = {}) const;
        KANS_API void          AdvanceAnimations(double seconds);
        std::shared_ptr<bool> WatchAnimation(const std::string& name, const std::string& placement);
        bool SetSurfaceVisible(bool visible);
        void SetSafeInsets(glm::vec4 insets)
        {
            if (insets != m_SafeInsets)
            {
                m_SafeInsets = insets;
                m_Dirty      = true;
                ++m_RenderRevision;
            }
        }
        uint64_t PromptRevision() const { return m_PromptRevision; }
        bool GamepadPrompts() const { return m_GamepadPrompts; }
        void SetGamepadPrompts(bool enabled)
        {
            if (m_GamepadPrompts != enabled)
            {
                m_GamepadPrompts = enabled;
                ++m_PromptRevision;
                ++m_RenderRevision;
            }
        }
        void SuspendSurface();
        std::shared_ptr<bool> WatchOpen();
        bool Closing() const { return m_Closing; }
        KANS_API std::shared_ptr<UIInstance> CreatePreviewSnapshot() const;
        void                        ApplyStaticVisualState(const UIStateOverride*);
        bool                   SetValue(const std::string& path, const YAML::Node& value);
        YAML::Node             Value(const std::string& path) const;
        std::string Translate(const UIRuntimeWidget&, const std::string& key, std::string fallback) const;
        const std::vector<UIRuntimeWidget>& Overlay() const { return m_Overlay; }
        KANS_API void                       PreviewPopup(std::string path, int highlight = 0);
        KANS_API void                       PreviewTooltip(std::string path, glm::vec2 point);
        bool                                ScrollTo(const std::string& path, int index);
        void                                UpdateRows(UIRuntimeWidget&, float scale);
        bool                   AddChild(const std::string& parent, UIWidget);
        bool                   Remove(const std::string& path);
        bool                   SetText(const std::string& path, const std::string&);
        bool                   SetColor(const std::string& path, glm::vec4);
        bool                   SetVisible(const std::string& path, bool);
        bool                        SetMaterialOverride(const std::string& path, std::optional<AssetID>);
        bool                        SetMaterialParameter(const std::string&          path,
                                                         const std::string&          name,
                                                         uint32_t                    width,
                                                         const std::array<float, 4>* value,
                                                         bool                        pending = false);
        bool                   SetTexture(const std::string& path, AssetID);
        KANS_API bool                       SetRect(const std::string& path, const UIRect&);
        bool                   SetProperty(const std::string& path, const std::string&, const YAML::Node&);
        KANS_API const UIRuntimeWidget*     Find(const std::string& path) const;
        YAML::Node*            State(const std::string& path);
        const std::vector<UIRuntimeWidget>& Widgets() const { return m_Widgets; }
        AssetID                             SourceID() const { return m_ID; }
        const UIData*                       Data() const { return m_Asset ? &m_Asset->GetData() : nullptr; }
        float                               PixelScale() const { return m_PixelScale; }
        uint64_t                            Revision() const { return m_Revision; }
        uint64_t                            RenderRevision() const { return m_RenderRevision; }
        struct Statistics
        {
            size_t Expanded = 0, RectsResolved = 0, TextsLaidOut = 0, LayoutPasses = 0, MeasurePasses = 0;
        };
        const Statistics& Stats() const { return m_Stats; }

    private:
        friend class UIContext;
        friend class RenderWorld;
        std::shared_ptr<bool> m_OpenWait;
        AssetID               m_Unavailable;
        bool                  m_GamepadPrompts = false;
        glm::vec4             m_SafeInsets {0};
        struct AnimationBinding
        {
            size_t Track;
            std::vector<size_t> Path;
            std::optional<glm::vec4> Last;
        };
        struct Playback
        {
            std::string Scope, StateOwner;
            Ref<const UIAsset> Source;
            const UIAnimation* Clip = nullptr;
            double Time = 0;
            std::vector<AnimationBinding> Bindings;
            std::shared_ptr<bool> Completed;
        };
        std::map<std::string, Ref<const UIAsset>> m_Placements;
        std::vector<Playback> m_Playbacks;
        std::map<std::string, std::vector<size_t>> m_AnimationPaths;
        std::string AnimationScope(const std::string& placement) const;
        bool StartAnimation(const std::string& name, const std::string& scope, const std::string& owner = {});
        void ApplySample(AnimationBinding&, const UIAnimationTrack&, std::optional<glm::vec4>);
        bool m_Closing = false, m_Shown = true;
        void RebindAnimations();
        void StateAnimation(const UIRuntimeWidget&);
        void Sample(Playback&, bool release = false);
        void ReleaseHeld(const UIRuntimeWidget&, const std::string&);
        void          ResolveLabels(bool rebuild, UIRuntimeWidget* target = nullptr, bool subtree = true);
        struct SpriteSignal
        {
            std::string Path, Key, Name;
            bool        Finished;
        };
        std::vector<SpriteSignal>                      m_SpriteSignals;
        AssetManager* m_TableAssets = nullptr;
        std::optional<std::string> m_PreviewLocale;
        std::string m_LastLocale;
        std::map<AssetID, Ref<const StringTableAsset>> m_Tables;
        std::set<std::pair<AssetID,std::string>> m_MissingKeys;
        void                                           BindStyles(UIRuntimeWidget* target = nullptr);
        void                                           LoadStyle(AssetID);
        void            ApplyLook(UIRuntimeWidget&, const char*, UIRuntimeWidget*, float, bool, bool);
        void            StylePart(UIRuntimeWidget&, const UIRuntimeWidget&, int, bool, bool, float);
        std::string     m_ItemHover;
        int             m_HoverIndex = -1, m_PopupPress = -1;
        bool            m_ItemPressed = false;
        float           m_PartTime    = 0;
        bool RefreshStyles();
        UIStyleResolver m_StyleResolver;
        std::shared_ptr<const UIStyleDefaults> m_ProjectStyles;
        UIStyleDefaults m_Defaults;
        std::map<AssetID, Ref<const UIStyle>> m_Styles;
        void                                   UpdateInteraction(float,
                                                                 const std::string&,
                                                                 const std::string&,
                                                                 const std::string&,
                                                                 bool snap,
                                                                 const UIStateOverride*,
                                                                 bool             retain      = false,
                                                                 UIRuntimeWidget* target      = nullptr,
                                                                 float            spriteScale = 1);
        void               Invalidate(const std::string& path, bool geometry = true);
        void               Measure(UIRuntimeWidget&, glm::vec2 available, FontSystem*, const FontResolver&);
        void               Arrange(UIRuntimeWidget&);
        bool               ApplyProperty(const std::string&, const std::string&, const YAML::Node&);
        UIRuntimeWidget*   MutableFind(const std::string&);
        AssetID            m_ID;
        Ref<const UIAsset> m_Asset;
        UIAssetResolver    m_Resolver;
        std::map<AssetID, Ref<const UIAsset>>                    m_Sources;
        std::vector<UIRuntimeWidget>                             m_Overlay;
        std::string                                              m_PopupPath, m_TipPath;
        glm::vec2                                                m_TipPoint {};
        int                                                      m_Highlight = 0, m_FirstOption = 0;
        std::vector<UIRuntimeWidget>                             m_Widgets;
        UIRuntimeWidget                                          m_CanvasRoot;
        bool                                                     m_CustomCanvasRect = false;
        struct Addition
        {
            std::string           Parent, Scope;
            std::vector<UIWidget> Nodes;
        };
        std::map<uint64_t, Addition>                             m_Additions;
        std::set<std::string>                                    m_Removed;
        struct Expansion
        {
            size_t                                    Count = 0;
            std::map<AssetID, Ref<const UIAsset>>     Sources;
            std::map<std::string, Ref<const UIAsset>> Placements;
            std::set<uint64_t>                        Replayed;
        };
        std::vector<UIRuntimeWidget>
        Expand(Expansion&, const std::vector<UIWidget>&, const Addition* = nullptr, const std::string& parent = {});
        void                                    InitializeControl(UIRuntimeWidget&);
        void                                    IndexBranch(UIRuntimeWidget&, size_t index);
        void                                    ChildrenChanged(UIRuntimeWidget*, size_t first, bool placementsChanged);
        void                                    EnsureIndex();
        size_t                                  m_NodeCount = 0;
        std::unordered_map<uint64_t, size_t>    m_IDCounts;
        std::unordered_map<std::string, size_t> m_ChildIndex;
        std::map<std::string, std::map<std::string, YAML::Node>> m_Changes;
        glm::vec2                                                m_Canvas {-1};
        float                                                    m_PixelScale = 1;
        bool                                                     m_Dirty      = true;
        uint64_t                                                 m_Revision   = 0;
        uint64_t                                                 m_RenderRevision = 0;
        uint64_t                                                 m_NextGeometryToken = 0, m_PromptRevision = 0;
        Statistics                                               m_Stats;
    };
} // namespace Kans
