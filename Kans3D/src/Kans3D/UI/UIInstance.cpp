#include "kspch.h"
#include "UIInstance.h"
#include <set>
#include <glm/gtc/matrix_transform.hpp>
#include "Kans3D/Asset/Runtime/ShaderData.h"
#include "Kans3D/Core/Log/Log.h"
#include "UICaret.h"
namespace Kans
{
    namespace
    {
        template<class F>
        void Visit(std::vector<UIRuntimeWidget>& widgets, F&& f)
        {
            for (auto& w : widgets)
            {
                f(w);
                Visit(w.Children, f);
            }
        }
        bool AtlasGeometryCurrent(TextLayout& layout)
        {
            // Inserting unrelated glyphs changes the atlas generation without moving existing glyphs.
            // Keep shaping cached when every ready glyph still occupies the same rectangle/page.
            for (const auto& q : layout.Glyphs)
            {
                if (q.Atlas->Generation() == q.AtlasGeneration)
                    continue;
                auto entry = q.Atlas->Find(q.Glyph);
                if (!q.Ready || !entry || entry->Page != q.Page)
                    return false;
                auto      r    = entry->Rect;
                float     page = float(GlyphAtlas::PageSize);
                glm::vec4 uv(
                    float(r.X) / page, float(r.Y + r.Height) / page, float(r.X + r.Width) / page, float(r.Y) / page);
                if (q.UV != uv)
                    return false;
            }
            for (auto& q : layout.Glyphs)
                q.AtlasGeneration = q.Atlas->Generation();
            return true;
        }
        void Sort(std::vector<UIRuntimeWidget>& widgets)
        {
            // YAML::Node assignment changes shared node contents. Sort indices and move-construct
            // into fresh storage so neither property bags nor runtime state alias another sibling.
            std::vector<size_t> order(widgets.size());
            for (size_t i = 0; i < order.size(); ++i)
                order[i] = i;
            std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
                return widgets[a].Data.SortOrder < widgets[b].Data.SortOrder;
            });
            std::vector<UIRuntimeWidget> sorted;
            sorted.reserve(widgets.size());
            for (auto i : order)
                sorted.push_back(std::move(widgets[i]));
            widgets = std::move(sorted);
            for (auto& w : widgets)
                Sort(w.Children);
        }
    } // namespace
    UIInstance::UIInstance(Ref<const UIAsset> asset, UIAssetResolver resolver) :
        m_Asset(std::move(asset)), m_Resolver(std::move(resolver))
    {
        if (m_Asset)
            m_ID = m_Asset->assetID;
    }
    UIInstance::UIInstance(AssetID asset, UIAssetResolver resolver) : m_ID(asset), m_Resolver(std::move(resolver)) {}
    std::shared_ptr<UIInstance> UIInstance::CreatePreviewSnapshot() const
    {
        auto       snapshot = std::make_shared<UIInstance>(*this);
        snapshot->m_OpenWait.reset();
        for (auto& play : snapshot->m_Playbacks)
            play.Completed.reset();
        const auto detach = [](auto& w) {
            w.Composition.reset();
            w.Data.Properties.reset(YAML::Clone(w.Data.Properties));
            if (w.Authored)
                w.Authored.reset(YAML::Clone(w.Authored));
            for (auto& [state, look] : w.Looks)
                look.Properties.reset(YAML::Clone(look.Properties));
            w.State.reset(YAML::Clone(w.State));
            if (w.Pose)
            {
                w.Pose = CreateRef<UIAnimationPose>(*w.Pose);
                if (w.Pose->Parameters)
                    w.Pose->Parameters = CreateRef<InstanceMaterialParameters>(*w.Pose->Parameters);
            }
            if (w.Parameters)
                w.Parameters = CreateRef<InstanceMaterialParameters>(*w.Parameters);
        };
        detach(snapshot->m_CanvasRoot);
        Visit(snapshot->m_Widgets, detach);
        for (auto& [key, properties] : snapshot->m_Changes)
            for (auto& [property, value] : properties)
                value.reset(YAML::Clone(value));
        return snapshot;
    }

    std::variant<bool, AssetError> UIInstance::Refresh()
    {
        m_Unavailable = {};
        auto asset = m_Resolver && m_ID.IsValid() ? m_Resolver(m_ID) : m_Asset;
        if (!asset)
        {
            m_Unavailable = m_ID;
            return AssetError {AssetErrorCode::NotFound, "UI root asset unavailable"};
        }
        bool changed = !m_Revision || asset != m_Asset;
        for (auto& [id, old] : m_Sources)
        {
            auto next = m_Resolver ? m_Resolver(id) : Ref<const UIAsset>();
            if (!next && asset != m_Asset)
                continue;
            if (!next)
                return AssetError {AssetErrorCode::NotFound, "Nested UI asset unavailable: " + id.ToString()};
            changed |= next != old;
        }
        if (!changed)
            return RefreshStyles();
        std::map<AssetID, Ref<const UIAsset>> sources;
        std::map<std::string, Ref<const UIAsset>> placements;
        if (!asset->GetData().Animations.empty())
            placements.emplace("", asset);
        std::set<AssetID>                     active;
        if (m_ID.IsValid())
            active.insert(m_ID);
        size_t count = 0;
        std::function<std::vector<UIRuntimeWidget>(
            const std::vector<UIWidget>&, const std::string&, const std::string&, size_t)>
            expand;
        expand =
            [&](const std::vector<UIWidget>& nodes, const std::string& scope, const std::string& path, size_t depth) {
                if (depth > 128)
                    throw std::runtime_error("UI instance nesting limit exceeded");
                std::vector<UIRuntimeWidget> result;
                for (auto& node : nodes)
                {
                    if (++count > 100000)
                        throw std::runtime_error("Expanded UI widget limit exceeded");
                    UIRuntimeWidget w;
                    w.TreeOrder = result.size();
                    w.Data      = node;
                    w.Data.Properties.reset(YAML::Clone(node.Properties));
                    w.Data.Children.clear();
                    w.Key      = scope + std::to_string(node.ID);
                    w.Path     = path.empty() ? node.Name : path + '/' + node.Name;
                    w.Children = expand(node.Children, scope, w.Path, depth + 1);
                    if (node.Type == UIWidgetType::UIInstance)
                    {
                        auto id = AssetID::FromString(UIProperty<std::string>(node, "UI", ""));
                        if (!active.insert(id).second)
                            throw std::runtime_error("UI instance cycle involving " + id.ToString());
                        auto nested = m_Resolver ? m_Resolver(id) : Ref<const UIAsset>();
                        if (!nested)
                        {
                            m_Unavailable = id;
                            throw std::runtime_error("Nested UI asset unavailable: " + id.ToString());
                        }
                        sources[id]      = nested;
                        UIData data      = nested->GetData();
                        auto   overrides = node.Properties["Overrides"];
                        if (overrides)
                            for (auto p : overrides)
                            {
                                auto name = p.first.as<std::string>();
                                auto e    = std::find_if(
                                    data.Exposed.begin(), data.Exposed.end(), [&](auto& e) { return e.Name == name; });
                                if (e == data.Exposed.end())
                                    throw std::runtime_error("Unexposed UI override: " + name);
                                std::function<UIWidget*(std::vector<UIWidget>&)> find = [&](auto& list) -> UIWidget* {
                                    for (auto& n : list)
                                    {
                                        if (n.ID == e->WidgetID)
                                            return &n;
                                        if (auto p = find(n.Children))
                                            return p;
                                    }
                                    return nullptr;
                                };
                                auto target = find(data.Widgets);
                                if (!target)
                                    throw std::runtime_error("Exposed widget ID unavailable: " + name);
                                target->Properties.reset(YAML::Clone(target->Properties));
                                auto applied = UISetProperty(*target, e->Property, p.second);
                                if (auto err = std::get_if<AssetError>(&applied))
                                    throw std::runtime_error(err->Message);
                            }
                        const auto prefix = w.Key + ':' + id.ToString() + ':';
                        if (!data.Animations.empty())
                            placements.emplace(prefix, nested);
                        auto children = expand(data.Widgets, prefix, w.Path, depth + 1);
                        for (auto& c : children)
                        {
                            if (std::any_of(w.Children.begin(), w.Children.end(), [&](auto& old) {
                                    return old.Data.Name == c.Data.Name;
                                }))
                                throw std::runtime_error("Duplicate sibling name in UIInstance: " + c.Data.Name);
                            w.Children.push_back(std::move(c));
                        }
                        active.erase(id);
                    }
                    for (size_t child = 0; child < w.Children.size(); ++child)
                        w.Children[child].TreeOrder = child;
                    result.push_back(std::move(w));
                }
                return result;
            };
        try
        {
            auto valid = ValidateUI(asset->GetData());
            if (auto e = std::get_if<AssetError>(&valid))
                return *e;
            auto                                                    tree = expand(asset->GetData().Widgets, "", "", 0);
            std::unordered_map<std::string, const UIRuntimeWidget*> previous;
            Visit(m_Widgets, [&](auto& w) { previous[w.Key] = &w; });
            Visit(tree, [&](auto& w) {
                if (auto old = previous.find(w.Key); old != previous.end())
                {
                    const auto& state  = *old->second;
                    w.State            = YAML::Clone(state.State);
                    w.Caret            = state.Caret;
                    w.Anchor           = state.Anchor;
                    w.EditOriginal     = state.EditOriginal;
                    w.TextScroll       = state.TextScroll;
                    w.ScrollVelocity   = state.ScrollVelocity;
                    w.ElasticOffset    = state.ElasticOffset;
                    w.CaretTime        = state.CaretTime;
                    w.Editing          = state.Editing;
                    w.CaretVisible     = state.CaretVisible;
                    w.Tint             = state.Tint;
                    w.VisualState      = state.VisualState;
                    w.FadeFrom         = state.FadeFrom;
                    w.FadeTo           = state.FadeTo;
                    w.Shape            = state.Shape;
                    w.ShapeFrom        = state.ShapeFrom;
                    w.ShapeTo          = state.ShapeTo;
                    w.FadeTime         = state.FadeTime;
                    w.StateProgress    = state.StateProgress;
                    if (state.Data.Type == w.Data.Type)
                    {
                        w.MaterialOverride  = state.MaterialOverride;
                        w.Parameters        = state.Parameters;
                        w.PendingParameters = state.PendingParameters;
                    }
                    w.HasVisualTexture = state.HasVisualTexture;
                    w.VisualTexture    = state.VisualTexture;
                }
                if (auto changes = m_Changes.find(w.Key); changes != m_Changes.end())
                    for (auto& [p, v] : changes->second)
                    {
                        auto applied = UISetProperty(w.Data, p, v);
                        if (auto e = std::get_if<AssetError>(&applied))
                            throw std::runtime_error(e->Message);
                    }
            });
            Visit(tree, [](auto& w) {
                if (w.Data.Type == UIWidgetType::Toggle && !w.Data.Properties["IsOn"])
                    w.Data.Properties["IsOn"] = false;
                if (w.Data.Type == UIWidgetType::Slider && !w.Data.Properties["Value"])
                    w.Data.Properties["Value"] = 0.f;
                if (w.Data.Type == UIWidgetType::ScrollView && !w.Data.Properties["ScrollPosition"])
                    w.Data.Properties["ScrollPosition"] = UIEncode(glm::vec2(0));
                if (w.Data.Type == UIWidgetType::InputField && !w.Data.Properties["Text"])
                    w.Data.Properties["Text"] = "";
            });
            Sort(tree);
            m_Widgets = std::move(tree);
            m_Asset   = asset;
            m_Styles.clear();
            BindStyles();
            m_Sources = std::move(sources);
            auto previousPlacements = std::move(m_Placements);
            m_Placements            = std::move(placements);
            RebindAnimations();
            if (m_Shown && !m_Placements.empty())
            {
                auto open = [&](const std::string& scope) {
                    auto placement = m_Placements.find(scope);
                    if (placement != m_Placements.end() && !previousPlacements.count(scope))
                    {
                        const auto& name = placement->second->GetData().OnOpen;
                        if (!name.empty())
                            StartAnimation(name, scope);
                    }
                };
                open({});
                auto visit = [&](auto&& self, const auto& nodes) -> void {
                    for (const auto& node : nodes)
                        if (node.Data.Visible)
                        {
                            if (node.Data.Type == UIWidgetType::UIInstance)
                                open(node.Key + ':' + UIProperty<std::string>(node.Data, "UI", "") + ':');
                            self(self, node.Children);
                        }
                };
                if (!m_Sources.empty())
                    visit(visit, m_Widgets);
            }
            if (m_OpenWait)
            {
                *m_OpenWait = !IsAnimationPlaying(Data()->OnOpen);
                if (!*m_OpenWait)
                    for (auto& play : m_Playbacks)
                        if (play.Scope.empty() && play.Clip->Name == Data()->OnOpen)
                            play.Completed = m_OpenWait;
                m_OpenWait.reset();
            }
            m_Dirty   = true;
            ++m_Revision;
            ++m_RenderRevision;
            Visit(m_Widgets, [&](auto& w) {
                if (w.Data.Type == UIWidgetType::Slider)
                    SetValue(w.Path, YAML::Node(UIProperty<float>(w.Data, "Value", 0)));
                if (w.Data.Type == UIWidgetType::Toggle)
                    SetValue(w.Path, YAML::Node(UIProperty<bool>(w.Data, "IsOn", false)));
            });
            return true;
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
    }
    void UIInstance::Update(glm::vec2 canvas, FontSystem* fonts, FontResolver fontsByID)
    {
        m_Stats = {};
        if (!m_Asset || canvas.x <= 0 || canvas.y <= 0)
            return;
        if (!m_Tables.empty())
            ResolveLabels(false);
        const bool canvasChanged = canvas != m_Canvas;
        m_Dirty |= canvasChanged;
        m_Canvas      = canvas;
        const auto& d = m_Asset->GetData();
        m_PixelScale  = d.ScaleMode == UIScaleMode::ConstantPixelSize ?
                            1 :
                            std::pow(canvas.x / d.ReferenceResolution.x, 1 - d.Match) *
                                std::pow(canvas.y / d.ReferenceResolution.y, d.Match);
        auto scale    = m_PixelScale;
        if (!m_CustomCanvasRect)
            m_CanvasRoot.Data.Rect.Size = canvas;
        m_CanvasRoot.Size   = m_CanvasRoot.Data.Rect.Size;
        auto canvasPosition = m_CanvasRoot.Data.Rect.Position;
        glm::vec4 canvasClip {0, 0, canvas.x, canvas.y};
        if (m_SafeInsets != glm::vec4(0))
        {
            auto safe         = UISafeBounds(canvas, m_SafeInsets);
            auto end          = glm::min(canvasPosition + m_CanvasRoot.Size, glm::vec2(safe.z, safe.w));
            canvasPosition    = glm::max(canvasPosition, glm::vec2(safe));
            m_CanvasRoot.Size = glm::max(end - canvasPosition, glm::vec2(0));
            canvasClip        = {canvasPosition, canvasPosition + m_CanvasRoot.Size};
        }
        m_CanvasRoot.Bounds = {canvasPosition, canvasPosition + m_CanvasRoot.Size};
        auto available      = m_SafeInsets == glm::vec4(0) ? canvas : m_CanvasRoot.Size;
        if (m_Dirty)
            Visit(m_Widgets, [](auto& w) { w.MeasureDirty = w.GroupDirty = true; });
        Visit(m_Widgets, [&](auto& w) {
            if (!w.LayoutDirty && !w.Text.FallbacksCurrent(fonts, fontsByID))
                Invalidate(w.Path, false);
        });
        for (auto& w : m_Widgets)
            Measure(w, available, fonts, fontsByID);
        bool layoutAgain = false;
        auto resolve     = [&](auto&&                        self,
                               std::vector<UIRuntimeWidget>& nodes,
                               glm::vec2                     parent,
                               const glm::mat4&              matrix,
                               glm::vec4                     clip,
                               float                         opacity,
                               bool                          visible,
                               bool                          enabled,
                               bool                          parentDirty) -> void {
            for (auto& w : nodes)
            {
                if (w.MeasureDirty)
                {
                    auto oldPreferred = w.Preferred;
                    Measure(w, parent, fonts, fontsByID);
                    if (w.Preferred != oldPreferred)
                    {
                        Invalidate(w.Path, true);
                        w.MeasureDirty = false;
                        layoutAgain    = true;
                    }
                }
                const auto& r         = w.EffectiveRect();
                bool        rectDirty = parentDirty || w.RectDirty;
                if (rectDirty)
                {
                    glm::vec2 pos, size;
                    for (int i = 0; i < 2; ++i)
                    {
                        if (r.AnchorsMin[i] == r.AnchorsMax[i])
                        {
                            size[i] = r.Size[i] * scale;
                            pos[i]  = parent[i] * r.AnchorsMin[i] + r.Position[i] * scale - size[i] * r.Pivot[i];
                        }
                        else
                        {
                            pos[i]  = parent[i] * r.AnchorsMin[i] + r.Offsets[i] * scale;
                            size[i] = std::max(0.f, parent[i] * r.AnchorsMax[i] - r.Offsets[i + 2] * scale - pos[i]);
                        }
                    }
                    if (w.Driven)
                    {
                        pos  = w.LayoutPosition;
                        size = w.LayoutSize;
                    }
                    pos += w.ExternalOffset;
                    if (w.Data.Properties.size() && UIProperty<bool>(w.Data, "FitWidth", false))
                        size.x = w.Preferred.x;
                    if (w.Data.Properties.size() && UIProperty<bool>(w.Data, "FitHeight", false))
                        size.y = w.Preferred.y;
                    if (size != w.Size)
                        w.GroupDirty = true;
                    if (size != w.Size)
                        w.LayoutDirty = true;
                    w.Size      = size;
                    auto pivot  = size * r.Pivot;
                    w.Transform = matrix * glm::translate(glm::mat4(1), glm::vec3(pos + pivot, 0)) *
                                  glm::rotate(glm::mat4(1), glm::radians(r.Rotation), glm::vec3(0, 0, 1)) *
                                  glm::scale(glm::mat4(1), glm::vec3(r.Scale, 1)) *
                                  glm::translate(glm::mat4(1), glm::vec3(-pivot, 0));
                    glm::vec2 min(std::numeric_limits<float>::max()), max(-std::numeric_limits<float>::max());
                    for (auto p : {glm::vec2(0), glm::vec2(size.x, 0), size, glm::vec2(0, size.y)})
                    {
                        auto v = glm::vec2(w.Transform * glm::vec4(p, 0, 1));
                        min    = glm::min(min, v);
                        max    = glm::max(max, v);
                    }
                    w.Bounds = {min, max};
                    ++m_Stats.RectsResolved;
                    w.RectDirty = false;
                }
                w.Clip    = clip;
                w.Visible = visible && w.Data.Visible;
                w.Enabled = enabled && w.Data.Enabled;
                if (visible && !w.Data.Visible && w.Data.Type == UIWidgetType::UIInstance)
                {
                    w.Enabled = false;
                    for (const auto& play : m_Playbacks)
                        if (play.Time < play.Clip->Length && play.Clip->Name == play.Source->GetData().OnClose &&
                            play.Scope.size() > w.Key.size() && play.Scope[w.Key.size()] == ':' &&
                            play.Scope.compare(0, w.Key.size(), w.Key) == 0)
                        {
                            w.Visible = true;
                            break;
                        }
                }
                const bool hasProperties = w.Data.Properties.size() != 0;
                w.Opacity                = opacity * (w.Pose && w.Pose->Opacity ? *w.Pose->Opacity :
                                                      hasProperties ? UIProperty<float>(w.Data, "Opacity", 1) :
                                                                      1.f);
                if (w.Data.Type == UIWidgetType::Text || w.Data.Type == UIWidgetType::InputField)
                {
                    auto id   = AssetID::FromString(UIProperty<std::string>(w.Data, "Font", ""));
                    auto font = fontsByID && id.IsValid() ? fontsByID(id) : Ref<const FontAsset>();
                    if (w.LayoutDirty || rectDirty || font != w.Font || !AtlasGeometryCurrent(w.Text))
                    {
                        auto req       = w.TextRequest(w.Size, scale);
                        req.Font       = font;
                        req.Fonts      = fonts;
                        req.FontLookup = fontsByID;
                        if (w.Data.Type == UIWidgetType::InputField)
                        {
                            if (!UIProperty<bool>(w.Data, "Multiline", false))
                                req.Overflow = TextOverflow::Overflow;
                            const bool            composing = w.Composition && w.Composition->Active;
                            std::vector<uint32_t> committed;
                            if (composing)
                            {
                                committed.swap(w.EditBoundaries);
                                const auto start = std::min({w.Caret, w.Anchor, uint32_t(req.Text.size())});
                                req.Text.replace(start, std::max(w.Caret, w.Anchor) - start, w.Composition->Preedit);
                            }
                            auto original    = Layout(req);
                            w.EditBoundaries = {0, uint32_t(req.Text.size())};
                            for (auto c : original.Carets)
                                w.EditBoundaries.push_back(c.Byte);
                            std::sort(w.EditBoundaries.begin(), w.EditBoundaries.end());
                            w.EditBoundaries.erase(std::unique(w.EditBoundaries.begin(), w.EditBoundaries.end()),
                                                   w.EditBoundaries.end());
                            if (UIProperty<std::string>(w.Data, "ContentType", "Any") == "Password")
                            {
                                auto mask = UIProperty<std::string>(w.Data, "MaskCharacter", u8"●");
                                if (mask.empty())
                                    mask = "*";
                                req.Text.clear();
                                for (size_t i = 1; i < w.EditBoundaries.size(); ++i)
                                    req.Text += mask;
                                w.Text = Layout(req);
                                for (auto& c : w.Text.Carets)
                                    c.Byte = w.EditBoundaries[std::min(size_t(c.Byte / mask.size()),
                                                                       w.EditBoundaries.size() - 1)];
                            }
                            else
                                w.Text = std::move(original);
                            if (composing)
                                committed.swap(w.EditBoundaries);
                            if (w.Text.Carets.empty())
                                w.Text.Carets.push_back({0, 0, {0, req.Size}});
                        }
                        else
                            w.Text = Layout(req);
                        w.Font        = font;
                        w.LayoutDirty = false;
                        ++m_Stats.TextsLaidOut;
                    }
                    else
                        w.Text.TouchGlyphs();
                }
                Arrange(w);
                if (w.Data.Type == UIWidgetType::InputField)
                {
                    auto caret     = UICaretPosition(w);
                    w.TextScroll.x = std::max(0.f, std::max(w.TextScroll.x, caret.x - w.Size.x + 2));
                    w.TextScroll.x = std::min(w.TextScroll.x, caret.x);
                    w.TextScroll.y = std::max(0.f, std::max(w.TextScroll.y, caret.y - w.Size.y));
                    w.TextScroll.y = std::min(w.TextScroll.y, std::max(0.f, caret.y - w.Text.SizeUsed));
                }
                auto childClip = w.Clip;
                if ((hasProperties && UIProperty<bool>(w.Data, "ClipChildren", false)) ||
                    w.Data.Type == UIWidgetType::ScrollView || w.Data.Type == UIWidgetType::InputField)
                    childClip = {glm::max(glm::vec2(w.Clip), glm::vec2(w.Bounds)),
                                 glm::min(glm::vec2(w.Clip.z, w.Clip.w), glm::vec2(w.Bounds.z, w.Bounds.w))};
                auto childMatrix = w.Transform;
                if (w.Data.Type == UIWidgetType::ScrollView)
                {
                    auto contentPath  = UIProperty<std::string>(w.Data, "Content", "Content");
                    auto viewportPath = UIProperty<std::string>(w.Data, "Viewport", "");
                    auto content      = MutableFind(w.Path + '/' + contentPath);
                    if (!content)
                        content = MutableFind(contentPath);
                    auto viewport = viewportPath.empty() ? nullptr : MutableFind(w.Path + '/' + viewportPath);
                    if (!viewport && !viewportPath.empty())
                        viewport = MutableFind(viewportPath);
                    if (viewport)
                        viewport->Data.Properties["ClipChildren"] = true;
                    if (content)
                    {
                        auto estimate = [&](const UIRuntimeWidget& node, glm::vec2 parentSize) {
                            auto size = node.Driven ? node.LayoutSize : node.EffectiveRect().Size * scale;
                            if (!node.Driven)
                                for (int axis = 0; axis < 2; ++axis)
                                    if (node.Data.Rect.AnchorsMin[axis] != node.Data.Rect.AnchorsMax[axis])
                                        size[axis] = std::max(
                                            0.f,
                                            parentSize[axis] * (node.Data.Rect.AnchorsMax[axis] -
                                                                node.Data.Rect.AnchorsMin[axis]) -
                                                (node.Data.Rect.Offsets[axis] + node.Data.Rect.Offsets[axis + 2]) *
                                                    scale);
                            if (UIProperty<bool>(node.Data, "FitWidth", false))
                                size.x = node.Preferred.x;
                            if (UIProperty<bool>(node.Data, "FitHeight", false))
                                size.y = node.Preferred.y;
                            return size;
                        };
                        auto viewportSize = viewport ? estimate(*viewport, w.Size) : w.Size;
                        auto extent       = glm::max(glm::vec2(0), estimate(*content, viewportSize) - viewportSize);
                        auto fraction =
                            glm::clamp(UIVec2(w.Data.Properties["ScrollPosition"]), glm::vec2(0), glm::vec2(1));
                        auto offset = -fraction * extent + w.ElasticOffset;
                        if (offset != w.ScrollOffset)
                        {
                            w.ScrollOffset          = offset;
                            content->ExternalOffset = offset;
                            content->RectDirty      = true;
                        }
                    }
                }
                self(self, w.Children, w.Size, childMatrix, childClip, w.Opacity, w.Visible, w.Enabled, rectDirty);
            }
        };
        // Width allocation can change wrapped text's preferred height. Propagate that constraint
        // bottom-up before the final top-down pass; cached branches remain untouched.
        for (int pass = 0; pass < 4; ++pass)
        {
            layoutAgain = false;
            for (auto& root : m_Widgets)
                Measure(root, available, fonts, fontsByID);
            resolve(resolve,
                    m_Widgets,
                    m_CanvasRoot.Size,
                    glm::translate(glm::mat4(1), glm::vec3(canvasPosition, 0)),
                    canvasClip,
                    m_CanvasRoot.Data.Properties.size() ? UIProperty<float>(m_CanvasRoot.Data, "Opacity", 1) : 1.f,
                    m_CanvasRoot.Data.Visible,
                    m_CanvasRoot.Data.Enabled,
                    m_Dirty);
            m_Dirty = false;
            if (!layoutAgain)
                break;
        }
        if (canvasChanged || m_Stats.RectsResolved || m_Stats.TextsLaidOut)
            ++m_RenderRevision;
    }
    UIRuntimeWidget* UIInstance::MutableFind(const std::string& path)
    {
        if (path.empty())
            return &m_CanvasRoot;
        UIRuntimeWidget* found = nullptr;
        Visit(m_Widgets, [&](auto& w) {
            if (w.Path == path)
                found = &w;
        });
        return found;
    }
    const UIRuntimeWidget* UIInstance::Find(const std::string& path) const
    {
        return const_cast<UIInstance*>(this)->MutableFind(path);
    }
    YAML::Node* UIInstance::State(const std::string& path)
    {
        auto w = MutableFind(path);
        return w ? &w->State : nullptr;
    }
    bool UIInstance::SetProperty(const std::string& path, const std::string& p, const YAML::Node& v)
    {
        auto w = Find(path);
        if (w && ((p == "Value" && w->Data.Type == UIWidgetType::Slider) ||
                  (p == "IsOn" && w->Data.Type == UIWidgetType::Toggle) ||
                  (p == "ScrollPosition" && w->Data.Type == UIWidgetType::ScrollView)))
            return SetValue(path, v);
        return ApplyProperty(path, p, v);
    }
    bool UIInstance::ApplyProperty(const std::string& path, const std::string& p, const YAML::Node& v)
    {
        auto w = MutableFind(path);
        if (!w)
            return false;
        if (p == "Text" && w->Label && v.IsScalar() &&
            !UIProperty<std::string>(w->Data, "TextKey", "").empty() && !SetProperty(path, "TextKey", YAML::Node("")))
            return false;
        if (p == "Text" && w->Composition)
        {
            w->Composition.reset();
            w->LayoutDirty = true;
        }
        YAML::Node before;
        if (p == "Rect")
            before = UIEncode(w->Data.Rect);
        else if (p == "Visible")
            before = w->Data.Visible;
        else if (p == "Enabled")
            before = w->Data.Enabled;
        else
            before = w->Authored ? w->Authored[p] : w->Data.Properties[p];
        if (p == "IsOn" && w->Data.Type == UIWidgetType::Toggle)
        {
            auto name = UIProperty<std::string>(w->Data, "Check", "");
            if (!name.empty())
            {
                auto mark = MutableFind(path + '/' + name);
                if (!mark)
                    mark = MutableFind(name);
                if (mark)
                    SetVisible(mark->Path, v.as<bool>());
            }
        }
        if (before && YAML::Dump(before) == YAML::Dump(v))
        {
            ReleaseHeld(*w, p);
            return true;
        }
        if (std::holds_alternative<AssetError>(UISetProperty(w->Data, p, v)))
            return false;
        ReleaseHeld(*w, p);
        if (p == "Visible" && m_Shown && !m_Placements.empty() && !m_Sources.empty())
        {
            // A placement owns the playbacks inside it. Tracks on the wrapper belong to its parent.
            auto transition = [&](auto&& self, const UIRuntimeWidget& node) -> void {
                if (node.Data.Type == UIWidgetType::UIInstance)
                {
                    const auto scope  = node.Key + ':' + UIProperty<std::string>(node.Data, "UI", "") + ':';
                    auto       source = m_Placements.find(scope);
                    if (source != m_Placements.end())
                    {
                        auto&      data    = source->second->GetData();
                        const bool closing = !w->Data.Visible && &node == w && !data.OnClose.empty();
                        if (!closing)
                            for (auto it = m_Playbacks.begin(); it != m_Playbacks.end();)
                            {
                                if (it->Scope != scope)
                                {
                                    ++it;
                                    continue;
                                }
                                Sample(*it, true);
                                it = m_Playbacks.erase(it);
                            }
                        if (closing)
                            StartAnimation(data.OnClose, scope);
                        else if (w->Data.Visible && !data.OnOpen.empty())
                            StartAnimation(data.OnOpen, scope);
                    }
                }
                for (const auto& child : node.Children)
                    if (child.Data.Visible)
                        self(self, child);
            };
            transition(transition, *w);
        }
        if (p == "Rect" || p == "FitWidth" || p == "FitHeight")
            w->ResolveAnimatedRect();
        if (w->Authored && p != "Visible" && p != "Enabled" && p != "Rect")
        {
            w->Authored[p] = YAML::Clone(v);
            if (p == "CursorTexture")
                w->CursorTexture = AssetID::FromString(v.Scalar());
            if (p == "GamepadTexture" && w->Data.Type == UIWidgetType::Image)
                w->GamepadTexture = AssetID::FromString(v.Scalar());
            if (p == "Material")
                w->VisualMaterial = AssetID::FromString(v.Scalar());
            if (p == "Style" || p == "Interactable")
            {
                if (p == "Style")
                {
                    w->StyleID = AssetID::FromString(v.as<std::string>());
                    if (w->StyleID.IsValid() && !m_Styles.count(w->StyleID))
                        m_Styles.emplace(w->StyleID, m_StyleResolver ? m_StyleResolver(w->StyleID) : nullptr);
                    Visit(w->Children, [](auto& child) { child.Looks.clear(); });
                }
                else
                {
                    w->Interactable = w->Data.Type != UIWidgetType::BackgroundBlur && v.as<bool>();
                    w->Interactive = UIInteractive(w->Data.Type) || w->Interactable;
                }
            }
            w->Looks.clear();
            if (p == "Interactable" || p == "Style" || p == "States" ||
                std::find(UIStyleKeys().begin(), UIStyleKeys().end(), p) != UIStyleKeys().end())
                UpdateInteraction(0, {}, {}, {}, false, nullptr, true);
        }
        ++m_RenderRevision;
        if (path.empty())
        {
            if (p == "Rect")
                m_CustomCanvasRect = true;
            m_Dirty = true;
        }
        else
            m_Changes[w->Key][p] = YAML::Clone(v);
        if (p == "TextKey" || p == "StringTable" || p == "RichText" || (p == "Text" && w->Label))
            ResolveLabels(true);
        const bool layoutProperty =
            p == "Rect" || p == "Visible" || p == "Text" || p == "Font" || p == "Size" || p == "MinimumSize" ||
            p == "Language" || p == "Overflow" || p == "HorizontalAlignment" || p == "VerticalAlignment" ||
            p == "LineSpacing" || p == "LetterSpacing" || p == "Layout" || p == "Padding" || p == "Spacing" ||
            p == "ChildAlignment" || p == "IgnoreLayout" || p == "CellSize" || p == "Constraint" ||
            p == "ConstraintCount" || p == "ControlWidth" || p == "ControlHeight" || p == "ForceExpandWidth" ||
            p == "ForceExpandHeight" || p == "FitWidth" || p == "FitHeight" || p == "MinWidth" || p == "MinHeight" ||
            p == "PreferredWidth" || p == "PreferredHeight" || p == "FlexibleWidth" || p == "FlexibleHeight" ||
            p == "Multiline" || p == "ContentType" || p == "MaskCharacter";
        if (layoutProperty)
            Invalidate(path, p != "Text");
        return true;
    }
    bool UIInstance::SetText(const std::string& p, const std::string& v)
    {
        auto w = Find(p);
        return w && (w->Data.Type == UIWidgetType::Text || w->Data.Type == UIWidgetType::InputField) &&
               SetProperty(p, "Text", YAML::Node(v));
    }
    bool UIInstance::SetColor(const std::string& p, glm::vec4 v)
    {
        auto w = Find(p);
        return w && SetProperty(p,
                                (w->Data.Type == UIWidgetType::Panel || w->Data.Type == UIWidgetType::BackgroundBlur) ?
                                    "BackgroundColor" :
                                    "Color",
                                UIEncode(v));
    }
    bool UIInstance::SetVisible(const std::string& p, bool v) { return SetProperty(p, "Visible", YAML::Node(v)); }
    bool UIInstance::SetMaterialOverride(const std::string& path, std::optional<AssetID> id)
    {
        auto* w = MutableFind(path);
        if (!w || w->Data.Type == UIWidgetType::Text || w->Data.Type == UIWidgetType::UIInstance)
            return false;
        if (w->MaterialOverride != id)
        {
            w->MaterialOverride = id;
            ++m_RenderRevision;
        }
        return true;
    }

    namespace
    {
        void SyncAnimatedParameters(const UIRuntimeWidget& w)
        {
            if (!w.Pose || !w.Pose->Parameters)
                return;
            // Typed script values precede width-independent animation overrides in the renderer.
            auto& values = *w.Pose->Parameters;
            auto  first =
                std::find_if(values.begin(), values.end(), [](const auto& parameter) { return !parameter.Width; });
            values.erase(values.begin(), first);
            if (w.Parameters)
                values.insert(values.begin(), w.Parameters->begin(), w.Parameters->end());
        }
    } // namespace

    void UIRuntimeWidget::ValidatePendingParameters(const ShaderData& shader) const
    {
        if (PendingParameters.empty())
            return;
        for (auto it = Parameters->begin(); it != Parameters->end();)
        {
            const auto pending = PendingParameters.find({it->Parameter, it->Width});
            if (pending != PendingParameters.end() && pending->second == Material())
            {
                PendingParameters.erase(pending);
                bool fits = false;
                for (const auto& stage : shader.Reflection)
                    for (const auto& binding : stage.Bindings)
                        if (binding.Set == 1)
                            for (const auto& member : binding.Members)
                                fits |= member.Name == it->Parameter && member.Components == it->Width;
                if (!fits)
                {
                    if (Log::GetCoreLogger())
                        CORE_WARN("Widget '{}' material {} dropped incompatible parameter '{}'",
                                  Path,
                                  Material().ToString(),
                                  it->Parameter);
                    it = Parameters->erase(it);
                    SyncAnimatedParameters(*this);
                    continue;
                }
            }
            ++it;
        }
    }

    bool UIInstance::SetMaterialParameter(const std::string&          path,
                                          const std::string&          name,
                                          uint32_t                    width,
                                          const std::array<float, 4>* value,
                                          bool                        pending)
    {
        auto* w = MutableFind(path);
        if (!w || !w->Material().IsValid() || name.empty() || name.size() > 255 || !width || width > 4 ||
            (value && !std::all_of(value->begin(), value->end(), [](float x) { return std::isfinite(x); })))
            return false;
        if (w->Pose)
            ReleaseHeld(*w, "Material." + name);
        if (!w->Parameters)
        {
            if (!value)
                return true;
            w->Parameters = CreateRef<InstanceMaterialParameters>();
        }
        auto& entries = *w->Parameters;
        auto  it      = std::find_if(
            entries.begin(), entries.end(), [&](const auto& v) { return v.Parameter == name && v.Width == width; });
        const auto key = std::make_pair(name, width);
        if (!value)
        {
            if (it == entries.end())
                return true;
            entries.erase(it);
            w->PendingParameters.erase(key);
            if (entries.empty())
                w->Parameters.reset();
        }
        else
        {
            if (it == entries.end())
                entries.push_back({name, *value, true, true, uint8_t(width)});
            else if (it->Value == *value &&
                     (!pending || (w->PendingParameters.count(key) && w->PendingParameters.at(key) == w->Material())))
                return true;
            else
                it->Value = *value;
            if (pending)
                w->PendingParameters[key] = w->Material();
            else
                w->PendingParameters.erase(key);
        }
        SyncAnimatedParameters(*w);
        ++m_RenderRevision;
        return true;
    }

    bool UIInstance::SetTexture(const std::string& p, AssetID v)
    {
        auto w = Find(p);
        return w && w->Data.Type == UIWidgetType::Image && SetProperty(p, "Texture", YAML::Node(v.ToString()));
    }
    bool UIInstance::SetRect(const std::string& p, const UIRect& v) { return SetProperty(p, "Rect", UIEncode(v)); }
} // namespace Kans
