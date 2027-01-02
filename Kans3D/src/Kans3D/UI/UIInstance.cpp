#include "kspch.h"
#include "UIInstance.h"
#include <charconv>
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
        void Sort(std::vector<UIRuntimeWidget>& widgets, bool pages = false)
        {
            // YAML::Node assignment changes shared node contents. Sort indices and move-construct
            // into fresh storage so neither property bags nor runtime state alias another sibling.
            std::vector<size_t> order(widgets.size());
            for (size_t i = 0; i < order.size(); ++i)
                order[i] = i;
            std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
                return !pages && widgets[a].Data.SortOrder < widgets[b].Data.SortOrder;
            });
            std::vector<UIRuntimeWidget> sorted;
            sorted.reserve(widgets.size());
            for (auto i : order)
                sorted.push_back(std::move(widgets[i]));
            widgets = std::move(sorted);
            for (auto& w : widgets)
                Sort(w.Children, w.Data.Type == UIWidgetType::Tabs);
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
        Visit(snapshot->m_Widgets, [&](auto& w) {
            detach(w);
            Visit(w.Captions, detach);
        });
        Visit(snapshot->m_Overlay, detach);
        for (auto& [key, properties] : snapshot->m_Changes)
            for (auto& [property, value] : properties)
                value.reset(YAML::Clone(value));
        return snapshot;
    }

    std::vector<UIRuntimeWidget> UIInstance::Expand(Expansion&                   expansion,
                                                    const std::vector<UIWidget>& roots,
                                                    const Addition*              addition,
                                                    const std::string&           parentPath)
    {
        std::set<AssetID>                     active;
        if (m_ID.IsValid())
            active.insert(m_ID);
        size_t depth = 0;
        for (size_t at = 0; at < parentPath.size();)
        {
            auto slash    = parentPath.find('/', at);
            auto ancestor = Find(parentPath.substr(0, slash));
            if (ancestor && ancestor->Data.Type == UIWidgetType::UIInstance)
                active.insert(AssetID::FromString(UIProperty<std::string>(ancestor->Data, "UI", "")));
            ++depth;
            if (slash == std::string::npos)
                break;
            at = slash + 1;
        }
        std::unordered_map<std::string, std::vector<uint64_t>> additions;
        if (!addition)
            for (const auto& [id, item] : m_Additions)
                additions[item.Parent].push_back(id);
        std::function<std::vector<UIRuntimeWidget>(
            const std::vector<UIWidget>&, const std::string&, const std::string&, size_t)>
            expand;
        auto append =
            [&](std::vector<UIRuntimeWidget>& nodes, const std::string& parent, const std::string& path, size_t depth) {
                auto found = additions.find(parent);
                if (found == additions.end())
                    return;
                for (auto id : found->second)
                {
                    const auto& item = m_Additions.at(id);
                    expansion.Replayed.insert(id);
                    auto added = expand(item.Nodes, item.Scope, path, depth);
                    for (auto& child : added)
                    {
                        for (const auto& sibling : nodes)
                            if (child.Data.Name == sibling.Data.Name)
                                throw std::runtime_error("Duplicate runtime widget: " + child.Path);
                        child.TreeOrder = nodes.size();
                        nodes.push_back(std::move(child));
                    }
                }
            };
        expand =
            [&](const std::vector<UIWidget>& nodes, const std::string& scope, const std::string& path, size_t depth) {
                if (depth > 128)
                    throw std::runtime_error("UI instance nesting limit exceeded");
                std::vector<UIRuntimeWidget> result;
                for (auto& node : nodes)
                {
                    if (m_Removed.count(scope + std::to_string(node.ID)))
                        continue;
                    ++m_Stats.Expanded;
                    if (++expansion.Count > 100000)
                        throw std::runtime_error("Expanded UI widget limit exceeded");
                    UIRuntimeWidget w;
                    w.TreeOrder = result.size();
                    // Copy this node only. The recursive descent below owns the child copies.
                    w.Data.ID        = node.ID;
                    w.Data.Name      = node.Name;
                    w.Data.Type      = node.Type;
                    w.Data.Visible   = node.Visible;
                    w.Data.Enabled   = node.Enabled;
                    w.Data.Rect      = node.Rect;
                    w.Data.SortOrder = node.SortOrder;
                    if (node.Type == UIWidgetType::ListView)
                        w.List.emplace();
                    if (node.Properties.size())
                        w.Data.Properties.reset(YAML::Clone(node.Properties));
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
                        expansion.Sources[id] = nested;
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
                            expansion.Placements.emplace(prefix, nested);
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
                    append(w.Children, w.Key, w.Path, depth + 1);
                    if (node.Type == UIWidgetType::BackgroundBlur && w.Children.size() > 1)
                        throw std::runtime_error(BlurChildError);
                    for (size_t child = 0; child < w.Children.size(); ++child)
                        w.Children[child].TreeOrder = child;
                    result.push_back(std::move(w));
                }
                return result;
            };
        auto tree = expand(roots, addition ? addition->Scope : "", parentPath, depth);
        if (!addition)
            append(tree, "", "", 0);
        return tree;
    }

    namespace
    {
        void SetControlDefaults(std::vector<UIRuntimeWidget>& tree)
        {
            Visit(tree, [](auto& w) {
                if (w.Data.Type == UIWidgetType::Toggle && !w.Data.Properties["IsOn"])
                    w.Data.Properties["IsOn"] = false;
                if (w.List && w.Data.Properties["ScrollPosition"])
                    w.List->Position = UIVec2(w.Data.Properties["ScrollPosition"]).y;
                if (w.Data.Type == UIWidgetType::Slider && !w.Data.Properties["Value"])
                    w.Data.Properties["Value"] = 0.f;
                if (w.Data.Type == UIWidgetType::ScrollView && !w.Data.Properties["ScrollPosition"])
                    w.Data.Properties["ScrollPosition"] = UIEncode(glm::vec2(0));
                if (w.Data.Type == UIWidgetType::InputField && !w.Data.Properties["Text"])
                    w.Data.Properties["Text"] = "";
            });
        }
    } // namespace

    void UIInstance::InitializeControl(UIRuntimeWidget& w)
    {
        if (w.Data.Type == UIWidgetType::Slider || w.Data.Type == UIWidgetType::ProgressBar)
            SetValue(w.Path, YAML::Node(UIProperty<float>(w.Data, "Value", 0)));
        if (w.Data.Type == UIWidgetType::Toggle)
            SetValue(w.Path, YAML::Node(UIProperty<bool>(w.Data, "IsOn", false)));
    }

    void UIInstance::IndexBranch(UIRuntimeWidget& w, size_t index)
    {
        ++m_IDCounts[w.Data.ID];
        m_ChildIndex[w.Path] = index;
        if (!w.List)
            for (size_t i = 0; i < w.Children.size(); ++i)
                IndexBranch(w.Children[i], i);
    }

    std::variant<bool, AssetError> UIInstance::Refresh()
    {
        m_Unavailable = {};
        auto asset    = m_Resolver && m_ID.IsValid() ? m_Resolver(m_ID) : m_Asset;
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
        Expansion expansion;
        auto&     sources    = expansion.Sources;
        auto&     placements = expansion.Placements;
        auto&     replayed   = expansion.Replayed;
        if (!asset->GetData().Animations.empty())
            placements.emplace("", asset);
        try
        {
            auto valid = ValidateUI(asset->GetData());
            if (auto e = std::get_if<AssetError>(&valid))
                return *e;
            auto                                              tree = Expand(expansion, asset->GetData().Widgets);
            std::unordered_map<std::string, UIRuntimeWidget*> previous;
            Visit(m_Widgets, [&](auto& w) { previous[w.Key] = &w; });
            Visit(tree, [&](auto& w) {
                if (auto old = previous.find(w.Key); old != previous.end())
                {
                    const auto& state  = *old->second;
                    w.State            = YAML::Clone(state.State);
                    w.Caret            = state.Caret;
                    w.Anchor           = state.Anchor;
                    w.EditOriginal     = state.EditOriginal;
                    if (w.List && state.List)
                        w.List->Offset = state.List->Offset;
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
            SetControlDefaults(tree);
            Sort(tree);
            if (replayed.size() != m_Additions.size())
                for (auto it = m_Additions.begin(); it != m_Additions.end();)
                {
                    if (replayed.count(it->first))
                    {
                        ++it;
                        continue;
                    }
                    const auto& item = it->second;
                    if (Log::GetCoreLogger())
                        CORE_WARN("Removed runtime widget {} because its parent disappeared", item.Nodes.front().Name);
                    for (auto at = m_Changes.lower_bound(item.Scope);
                         at != m_Changes.end() && at->first.find(item.Scope) == 0;)
                        at = m_Changes.erase(at);
                    for (auto at = m_Removed.lower_bound(item.Scope);
                         at != m_Removed.end() && at->find(item.Scope) == 0;)
                        at = m_Removed.erase(at);
                    it = m_Additions.erase(it);
                }
            m_NodeCount = expansion.Count;
            m_IDCounts.clear();
            m_ChildIndex.clear();
            if (!m_Additions.empty())
                for (size_t i = 0; i < tree.size(); ++i)
                    IndexBranch(tree[i], i);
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
            m_Dirty = true;
            ++m_Revision;
            ++m_RenderRevision;
            Visit(m_Widgets, [&](auto& w) { InitializeControl(w); });
            return true;
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
    }
    void UIInstance::EnsureIndex()
    {
        if (m_ChildIndex.empty())
            for (size_t i = 0; i < m_Widgets.size(); ++i)
                IndexBranch(m_Widgets[i], i);
    }

    void UIInstance::ChildrenChanged(UIRuntimeWidget* parent, size_t first, bool placementsChanged)
    {
        auto& nodes = parent ? parent->Children : m_Widgets;
        for (size_t i = first; i < nodes.size(); ++i)
            m_ChildIndex.at(nodes[i].Path) = i;
        if (parent)
        {
            Invalidate(parent->Path, false);
            parent->GroupDirty = true;
        }
        // Bindings store sibling indices. Repair shifted paths without sampling or releasing any pose.
        if (placementsChanged || (!m_AnimationPaths.empty() && first < nodes.size()))
        {
            std::vector<size_t> path;
            if (parent)
            {
                for (auto slash = parent->Path.find('/'); slash != std::string::npos;
                     slash      = parent->Path.find('/', slash + 1))
                    path.push_back(m_ChildIndex.at(parent->Path.substr(0, slash)));
                path.push_back(m_ChildIndex.at(parent->Path));
            }
            auto repair = [&](auto&& self, auto& siblings, size_t begin) -> void {
                for (size_t i = begin; i < siblings.size(); ++i)
                {
                    auto& node = siblings[i];
                    path.push_back(i);
                    m_AnimationPaths[node.Key] = path;
                    if (!node.List)
                        self(self, node.Children, 0);
                    path.pop_back();
                }
            };
            repair(repair, nodes, first);
            for (auto it = m_Playbacks.begin(); it != m_Playbacks.end();)
            {
                auto&      bindings  = it->Bindings;
                const bool hadTracks = !bindings.empty();
                bindings.erase(std::remove_if(bindings.begin(),
                                              bindings.end(),
                                              [&](auto& binding) {
                                                  auto id    = it->Clip->Tracks[binding.Track].WidgetID;
                                                  auto found = m_AnimationPaths.find(it->Scope + std::to_string(id));
                                                  if (found == m_AnimationPaths.end())
                                                      return true;
                                                  binding.Path = found->second;
                                                  return false;
                                              }),
                               bindings.end());
                if (!m_Placements.count(it->Scope) || (hadTracks && bindings.empty()) ||
                    (!it->StateOwner.empty() && !m_AnimationPaths.count(it->StateOwner)))
                    it = m_Playbacks.erase(it);
                else
                    ++it;
            }
        }
        ++m_Revision;
        ++m_RenderRevision;
    }

    bool UIInstance::AddChild(const std::string& path, UIWidget child)
    {
        if (!m_Revision && std::holds_alternative<AssetError>(Refresh()))
            return false;
        EnsureIndex();
        auto parent = path.empty() ? nullptr : MutableFind(path);
        if ((!path.empty() && !parent) || (parent && (parent->List || parent->Key.find("runtime:row:") == 0)))
            return false;
        if (parent && parent->Data.Type == UIWidgetType::BackgroundBlur && !parent->Children.empty())
            return false;
        const auto addedPath = path.empty() ? child.Name : path + '/' + child.Name;
        if (m_ChildIndex.count(addedPath))
            return false;
        UIData data;
        data.Widgets.emplace_back(std::move(child));
        if (std::holds_alternative<AssetError>(ValidateUI(data)))
            return false;
        auto duplicate = [&](auto&& self, const UIWidget& node) -> bool {
            if (m_IDCounts.count(node.ID))
                return true;
            for (const auto& descendant : node.Children)
                if (self(self, descendant))
                    return true;
            return false;
        };
        if (duplicate(duplicate, data.Widgets.front()))
            return false;
        static std::atomic<uint64_t> sequence {0};
        const auto                   serial = ++sequence;
        Addition                     addition {
            parent ? parent->Key : "", "runtime:" + std::to_string(serial) + ":", std::move(data.Widgets)};
        Expansion expansion;
        expansion.Count = m_NodeCount;
        std::vector<UIRuntimeWidget> branch;
        try
        {
            branch = Expand(expansion, addition.Nodes, &addition, path);
            SetControlDefaults(branch);
            Sort(branch);
        }
        catch (const std::exception& error)
        {
            if (Log::GetCoreLogger())
                CORE_WARN("Cannot add UI widget {}: {}", addedPath, error.what());
            return false;
        }

        auto& nodes    = parent ? parent->Children : m_Widgets;
        auto& root     = branch.front();
        root.TreeOrder = nodes.size();
        size_t index   = nodes.size();
        if (!parent || parent->Data.Type != UIWidgetType::Tabs)
            while (index && nodes[index - 1].Data.SortOrder > root.Data.SortOrder)
                --index;
        if (index == nodes.size())
            nodes.emplace_back(std::move(root));
        else
        {
            // YAML nodes alias on assignment, so construct each sibling in fresh storage.
            std::vector<UIRuntimeWidget> sorted;
            sorted.reserve(nodes.size() + 1);
            for (size_t i = 0; i < nodes.size(); ++i)
            {
                if (i == index)
                    sorted.emplace_back(std::move(root));
                sorted.emplace_back(std::move(nodes[i]));
            }
            nodes = std::move(sorted);
        }
        m_Additions.emplace(serial, std::move(addition));
        m_NodeCount = expansion.Count;
        auto& added = nodes[index];
        IndexBranch(added, index);
        m_Sources.insert(expansion.Sources.begin(), expansion.Sources.end());
        m_Placements.insert(expansion.Placements.begin(), expansion.Placements.end());
        ChildrenChanged(parent, expansion.Placements.empty() ? index + 1 : index, !expansion.Placements.empty());
        BindStyles(&added);
        auto initialize = [&](UIRuntimeWidget& w) {
            InitializeControl(w);
            if (m_Shown && w.Data.Visible && w.Data.Type == UIWidgetType::UIInstance)
            {
                auto scope = AnimationScope(w.Path);
                if (auto it = m_Placements.find(scope);
                    it != m_Placements.end() && !it->second->GetData().OnOpen.empty())
                    StartAnimation(it->second->GetData().OnOpen, scope);
            }
        };
        initialize(added);
        Visit(added.Children, initialize);
        return true;
    }

    bool UIInstance::Remove(const std::string& path)
    {
        EnsureIndex();
        auto found = m_ChildIndex.find(path);
        if (found == m_ChildIndex.end())
            return false;
        auto         slash  = path.rfind('/');
        auto         parent = slash == std::string::npos ? nullptr : MutableFind(path.substr(0, slash));
        auto&        nodes  = parent ? parent->Children : m_Widgets;
        const size_t index  = found->second;
        auto&        target = nodes[index];
        const auto   key    = target.Key;
        const size_t order  = target.TreeOrder;
        m_Removed.insert(key);
        bool              placementsChanged = false;
        std::set<AssetID> detached;
        auto              collect = [&](auto&& self, const UIRuntimeWidget& node) -> void {
            m_Changes.erase(node.Key);
            // Each independently added root owns its replay entry, including additions under this one.
            constexpr std::string_view prefix = "runtime:";
            if (node.Key.compare(0, prefix.size(), prefix) == 0)
            {
                uint64_t   serial = 0;
                const auto end    = node.Key.data() + node.Key.size();
                auto       parsed = std::from_chars(node.Key.data() + prefix.size(), end, serial);
                auto       it     = m_Additions.find(serial);
                if (parsed.ec == std::errc {} && it != m_Additions.end() &&
                    node.Key == it->second.Scope + std::to_string(it->second.Nodes.front().ID))
                {
                    const auto& scope = it->second.Scope;
                    for (auto at = m_Removed.lower_bound(scope); at != m_Removed.end() && at->find(scope) == 0;)
                        at = m_Removed.erase(at);
                    m_Additions.erase(it);
                }
            }
            m_AnimationPaths.erase(node.Key);
            m_ChildIndex.erase(node.Path);
            if (--m_IDCounts.at(node.Data.ID) == 0)
                m_IDCounts.erase(node.Data.ID);
            --m_NodeCount;
            if (node.Data.Type == UIWidgetType::UIInstance)
            {
                placementsChanged |=
                    m_Placements.erase(node.Key + ':' + UIProperty<std::string>(node.Data, "UI", "") + ':') != 0;
                detached.insert(AssetID::FromString(UIProperty<std::string>(node.Data, "UI", "")));
            }
            if (!node.List)
                for (const auto& child : node.Children)
                    self(self, child);
        };
        collect(collect, target);
        if (index + 1 == nodes.size())
            nodes.pop_back();
        else
        {
            std::vector<UIRuntimeWidget> remaining;
            remaining.reserve(nodes.capacity());
            for (size_t i = 0; i < nodes.size(); ++i)
                if (i != index)
                    remaining.emplace_back(std::move(nodes[i]));
            nodes = std::move(remaining);
        }
        for (auto& sibling : nodes)
            if (sibling.TreeOrder > order)
                --sibling.TreeOrder;
        if (!detached.empty())
        {
            Visit(m_Widgets, [&](const auto& widget) {
                if (widget.Data.Type == UIWidgetType::UIInstance)
                    detached.erase(AssetID::FromString(UIProperty<std::string>(widget.Data, "UI", "")));
            });
            for (auto id : detached)
                m_Sources.erase(id);
        }
        ChildrenChanged(parent, index, placementsChanged || !m_Playbacks.empty());
        return true;
    }

    void UIInstance::PreviewPopup(std::string path, int highlight)
    {
        if (path == m_PopupPath && highlight == m_Highlight)
            return;
        ++m_RenderRevision;
        if (path != m_PopupPath)
            m_FirstOption = 0;
        m_PopupPress = -1;
        m_PopupPath = std::move(path);
        m_Highlight = highlight;
    }
    void UIInstance::PreviewTooltip(std::string path, glm::vec2 point)
    {
        if (m_TipPath == path && (path.empty() || point == m_TipPoint))
            return;
        ++m_RenderRevision;
        m_TipPath  = std::move(path);
        m_TipPoint = point;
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
        bool         layoutAgain     = false;
        const float  elapsed         = std::exchange(m_PartTime, 0.f);
        float        partTime        = elapsed;
        const size_t previousOptions = m_Overlay.size();
        auto         caption         = [&](const UIRuntimeWidget&        owner,
                           std::vector<UIRuntimeWidget>& nodes,
                           size_t                        index,
                           glm::vec2                     position,
                           glm::vec2                     size,
                           const std::string&            text,
                           int                           item,
                           bool                          enabled,
                           int                           count) {
            if (index >= nodes.size())
            {
                nodes.emplace_back();
                auto& node           = nodes.back();
                node.Data.Rect.Pivot = {};
                node.Children.emplace_back();
                auto& label                = node.Children.front();
                label.Data.Type            = UIWidgetType::Text;
                label.Data.Rect.AnchorsMax = {1, 1};
                label.Data.Rect.Offsets    = {
                    8, 0, owner.Data.Type == UIWidgetType::Dropdown && &nodes != &m_Overlay ? 28.f : 8.f, 0};
                label.Data.Properties["Size"]              = 16.f;
                label.Data.Properties["VerticalAlignment"] = "Center";
                label.Data.Properties["Color"]             = UIEncode(glm::vec4(1));
                node.Data.Properties["ClipChildren"]       = true;
            }
            auto&       node      = nodes[index];
            auto&       label     = node.Children.front();
            auto&       rect      = node.Data.Rect;
            const bool  popup     = &nodes == &m_Overlay;
            const bool  hint      = popup && m_PopupPath.empty();
            const bool  closed    = !popup && owner.Data.Type == UIWidgetType::Dropdown;
            const float pointSize = UIProperty<float>(owner.Data, "Size", 16);
            const auto  font      = UIProperty<std::string>(owner.Data, "Font", "");
            if (!closed)
            {
                StylePart(node, owner, item, enabled, hint, popup ? elapsed : partTime);
                if (popup && previousOptions != size_t(count))
                    node.GeometryToken = 0;
                if (popup && !hint && count > 1)
                {
                    auto& shape = node.Shape;
                    shape.CornerRadius += glm::vec4(shape.HalfHeight * size.y * .5f);
                    shape.HalfHeight = 0;
                    if (index)
                        shape.CornerRadius.x = shape.CornerRadius.y = 0;
                    if (index + 1 < size_t(count))
                        shape.CornerRadius.z = shape.CornerRadius.w = 0;
                }
            }
            const auto ink =
                closed ? (owner.Styled ? owner.TextTint : UIVec4(owner.Data.Properties["TextColor"], glm::vec4(1))) :
                              node.TextTint;
            if (label.TextTint != ink)
            {
                label.GeometryToken = 0;
                label.TextTint = ink;
                label.Styled   = true;
                ++m_RenderRevision;
            }
            if (node.RectDirty || rect.Position != position || rect.Size != size || node.Data.Enabled != enabled ||
                UIProperty<float>(label.Data, "Size", 16) != pointSize ||
                UIProperty<std::string>(label.Data, "Font", "") != font ||
                UIProperty<std::string>(label.Data, "Text", "") != text)
            {
                rect.Position                 = position;
                rect.Size                     = size;
                node.Data.Enabled             = enabled;
                label.Data.Properties["Size"] = pointSize;
                if (!font.empty())
                    label.Data.Properties["Font"] = font;
                else
                    label.Data.Properties.remove("Font");
                label.Data.Properties["Overflow"]       = hint ? "Wrap" : "Ellipsis";
                if (closed)
                    node.Data.Properties["BackgroundColor"] = UIEncode(glm::vec4(0));
                label.Data.Properties["Text"]           = text;
                node.RectDirty = label.LayoutDirty = true;
            }
        };
        auto option = [&](const UIRuntimeWidget& widget, int index) {
            const YAML::Node items = widget.Data.Properties["Items"];
            if (!items || index < 0 || size_t(index) >= items.size())
                return std::string();
            const YAML::Node item = items[index];
            return item.IsScalar() ?
                       item.Scalar() :
                       Translate(widget, item["TextKey"].as<std::string>(""), item["Text"].as<std::string>(""));
        };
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
                if (w.InactivePage)
                    continue;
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
                if (rectDirty || w.Clip != clip)
                    w.GeometryToken = 0;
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
                const float previousOpacity = w.Opacity;
                w.Opacity                = opacity * (w.Pose && w.Pose->Opacity ? *w.Pose->Opacity :
                                                      hasProperties ? w.Data.Properties["Opacity"].as<float>(1.f) :
                                                                      1.f);
                if (w.Data.Type == UIWidgetType::Text || w.Data.Type == UIWidgetType::InputField)
                {
                    auto id =
                        hasProperties ? AssetID::FromString(UIProperty<std::string>(w.Data, "Font", "")) : AssetID {};
                    auto font = fontsByID && id.IsValid() ? fontsByID(id) : Ref<const FontAsset>();
                    if (w.LayoutDirty || canvasChanged || font != w.Font || !AtlasGeometryCurrent(w.Text))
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
                        w.GeometryToken = 0;
                        ++m_Stats.TextsLaidOut;
                    }
                    else
                        w.Text.TouchGlyphs();
                }
                Arrange(w);
                if (w.Data.Type == UIWidgetType::InputField)
                {
                    if (w.DrawnCaret != w.Caret || w.DrawnAnchor != w.Anchor || w.DrawnBlink != w.CaretVisible)
                    {
                        w.GeometryToken = 0;
                        w.DrawnCaret  = w.Caret;
                        w.DrawnAnchor = w.Anchor;
                        w.DrawnBlink  = w.CaretVisible;
                        ++m_RenderRevision;
                    }
                    auto caret     = UICaretPosition(w);
                    w.TextScroll.x = std::max(0.f, std::max(w.TextScroll.x, caret.x - w.Size.x + 2));
                    w.TextScroll.x = std::min(w.TextScroll.x, caret.x);
                    w.TextScroll.y = std::max(0.f, std::max(w.TextScroll.y, caret.y - w.Size.y));
                    w.TextScroll.y = std::min(w.TextScroll.y, std::max(0.f, caret.y - w.Text.SizeUsed));
                }
                if (!w.GeometryToken || previousOpacity != w.Opacity)
                    w.GeometryToken = ++m_NextGeometryToken;
                auto childClip = w.Clip;
                if (w.List || (hasProperties && UIProperty<bool>(w.Data, "ClipChildren", false)) ||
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
                if (w.List)
                    UpdateRows(w, scale);
                if (w.Data.Type == UIWidgetType::Dropdown || w.Data.Type == UIWidgetType::Tabs)
                {
                    const bool  tabs   = w.Data.Type == UIWidgetType::Tabs;
                    const int   chosen = w.Selection();
                    const float height = tabs ? UIProperty<float>(w.Data, "HeaderHeight", 36) : w.Size.y / scale;
                    size_t      shown  = 0;
                    if (tabs)
                    {
                        const auto count = std::count_if(
                            w.Children.begin(), w.Children.end(), [](const auto& page) { return page.Data.Visible; });
                        const float width = w.Size.x / scale / std::max<size_t>(1, count);
                        for (int j = 0; j < int(w.Children.size()); ++j)
                        {
                            auto& page   = w.Children[j];
                            bool  hidden = j != chosen;
                            if (hidden)
                            {
                                page.Visible = page.Enabled = false;
                                Visit(page.Children, [](auto& child) { child.Visible = child.Enabled = false; });
                            }
                            else
                            {
                                const glm::vec2 size(w.Size.x, std::max(0.f, w.Size.y - height * scale));
                                if (page.InactivePage || !page.Driven || page.LayoutSize != size)
                                    page.RectDirty = page.MeasureDirty = true;
                                page.Driven         = true;
                                page.LayoutPosition = {};
                                page.LayoutSize     = size;
                            }
                            page.InactivePage = hidden;
                            if (!page.Data.Visible)
                                continue;
                            auto text = Translate(page,
                                                  UIProperty<std::string>(page.Data, "TabKey", ""),
                                                  UIProperty<std::string>(page.Data, "TabTitle", page.Data.Name));
                            caption(w,
                                    w.Captions,
                                    shown,
                                    {shown * width, 0},
                                    {width, height},
                                    text,
                                    j,
                                    w.Enabled && w.Interactable && page.Data.Enabled,
                                    0);
                            w.Captions[shown].RowIndex = j;
                            w.Captions[shown].Children.front().Data.Properties["Opacity"] =
                                page.Data.Enabled || !w.Captions[shown].Looks.empty() ? 1.f : .45f;
                            ++shown;
                        }
                    }
                    else
                        caption(w,
                                w.Captions,
                                shown++,
                                {},
                                {w.Size.x / scale, height},
                                option(w, chosen),
                                chosen,
                                w.Enabled,
                                0);
                    w.Captions.resize(shown);
                    self(self, w.Captions, w.Size, childMatrix, childClip, w.Opacity, w.Visible, w.Enabled, rectDirty);
                    if (tabs)
                    {
                        childMatrix = glm::translate(childMatrix, glm::vec3(0, height * scale, 0));
                        self(self,
                             w.Children,
                             {w.Size.x, std::max(0.f, w.Size.y - height * scale)},
                             childMatrix,
                             childClip,
                             w.Opacity,
                             w.Visible,
                             w.Enabled,
                             rectDirty);
                        continue;
                    }
                }
                self(self, w.Children, w.Size, childMatrix, childClip, w.Opacity, w.Visible, w.Enabled, rectDirty);
                if (w.List)
                {
                    const bool       styled    = w.ItemStyle.IsValid() || m_Defaults.Item.IsValid();
                    const YAML::Node selection = w.Data.Properties["SelectedIndex"];
                    const int        selected  = selection ? selection.as<int>() : -1;
                    size_t           shown     = 0;
                    for (auto& row : w.Children)
                    {
                        const auto oldInk = row.RowInk;
                        row.RowInk.reset();
                        if (!styled && row.RowIndex != selected &&
                            (row.RowIndex != m_HoverIndex || m_ItemHover != w.Path))
                        {
                            if (oldInk)
                                row.GeometryToken = ++m_NextGeometryToken;
                            continue;
                        }
                        if (shown == w.Captions.size())
                            w.Captions.emplace_back();
                        auto& part = w.Captions[shown++];
                        StylePart(part, w, row.RowIndex, w.Enabled && w.Interactable, false, partTime);
                        if (!part.GeometryToken || part.Transform != row.Transform || part.Size != row.Size ||
                            part.Clip != row.Clip || part.Opacity != row.Opacity)
                            part.GeometryToken = ++m_NextGeometryToken;
                        part.Size      = row.Size;
                        part.Transform = row.Transform;
                        part.Bounds    = row.Bounds;
                        part.Clip      = row.Clip;
                        part.Visible   = row.Visible;
                        part.Opacity   = row.Opacity;
                        if (!part.Looks.empty())
                            row.RowInk = part.TextTint;
                        if (row.RowInk != oldInk)
                            row.GeometryToken = ++m_NextGeometryToken;
                    }
                    if (shown != w.Captions.size())
                    {
                        ++m_RenderRevision;
                        w.Captions.resize(shown);
                    }
                }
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
            if (layoutAgain)
                partTime = 0;
            if (!layoutAgain)
                break;
        }
        size_t overlays = 0;
        if (auto w = m_PopupPath.empty() ? nullptr : Find(m_PopupPath); w && w->Visible && w->Enabled && w->ItemCount())
        {
            float height = UIProperty<float>(w->Data, "RowHeight", 32) * scale;
            height       = std::min(height, canvas.y);
            float below  = canvas.y - w->Bounds.w;
            int   count  = std::min(8, w->ItemCount());
            bool  upward = below < count * height && w->Bounds.y > below;
            count        = std::min(count, int(std::clamp((upward ? w->Bounds.y : below) / height, 1.f, 8.f)));
            float y      = std::clamp(
                upward ? w->Bounds.y - height * count : w->Bounds.w, 0.f, std::max(0.f, canvas.y - height * count));
            float width   = std::min(canvas.x, w->Size.x);
            m_Highlight   = std::clamp(m_Highlight, 0, w->ItemCount() - 1);
            m_FirstOption = std::clamp(
                m_FirstOption, std::max(0, m_Highlight - count + 1), std::min(m_Highlight, w->ItemCount() - count));
            for (int j = 0; j < count; ++j)
                caption(*w,
                        m_Overlay,
                        overlays++,
                        {std::clamp(w->Bounds.x, 0.f, canvas.x - width) / scale, (y + j * height) / scale},
                        {width / scale, height / scale},
                        option(*w, m_FirstOption + j),
                        m_FirstOption + j,
                        w->Enabled && w->Interactable,
                        count);
        }
        else if (auto tip = m_TipPath.empty() ? nullptr : Find(m_TipPath); tip && tip->Visible)
        {
            auto        text   = Translate(*tip,
                                  UIProperty<std::string>(tip->Data, "TooltipKey", ""),
                                  UIProperty<std::string>(tip->Data, "Tooltip", ""));
            const auto  screen = canvas / scale;
            const float width  = std::min(screen.x, 320.f);
            glm::vec2   size(width, 36);
            if (!m_Overlay.empty() && !canvasChanged && m_Overlay.front().Path == tip->Path &&
                UIProperty<std::string>(m_Overlay.front().Children.front().Data, "Text", "") == text)
                size = m_Overlay.front().Data.Rect.Size;
            else
            {
                auto req       = tip->TextRequest({width * scale, 0}, scale);
                req.Text       = text;
                req.Rich       = {};
                req.WrapWidth  = std::max(1.f, width - 16) * scale;
                req.Overflow   = TextOverflow::Wrap;
                req.Fonts      = fonts;
                req.FontLookup = fontsByID;
                req.Font       = tip->Font;
                auto box       = Layout(req).Bounds;
                size           = glm::min(glm::vec2(width, screen.y),
                                glm::ceil(glm::vec2(box.z - box.x, box.w - box.y) / scale) + 16.f);
            }
            auto pointer = m_TipPoint / scale;
            auto pos     = pointer + glm::vec2(12, 16);
            if (pos.x + size.x > screen.x)
                pos.x = pointer.x - size.x - 12;
            if (pos.y + size.y > screen.y)
                pos.y = pointer.y - size.y - 16;
            caption(*tip,
                    m_Overlay,
                    overlays++,
                    glm::clamp(pos, glm::vec2(0), screen - size),
                    size,
                    text,
                    -1,
                    tip->Enabled,
                    1);
            m_Overlay.front().Path = tip->Path;
        }
        if (m_Overlay.size() != overlays)
        {
            m_Overlay.resize(overlays);
            ++m_RenderRevision;
        }
        if (overlays)
            resolve(resolve, m_Overlay, canvas, glm::mat4(1), {0, 0, canvas.x, canvas.y}, 1, true, true, canvasChanged);
        if (canvasChanged || m_Stats.RectsResolved || m_Stats.TextsLaidOut)
            ++m_RenderRevision;
    }
    UIRuntimeWidget* UIInstance::MutableFind(const std::string& path)
    {
        if (path.empty())
            return &m_CanvasRoot;
        if (auto it = m_ChildIndex.find(path); it != m_ChildIndex.end())
        {
            auto slash = path.rfind('/');
            if (slash == std::string::npos)
                return &m_Widgets[it->second];
            return &MutableFind(path.substr(0, slash))->Children[it->second];
        }
        auto   nodes = &m_Widgets;
        size_t start = 0;
        while (true)
        {
            auto end   = path.find('/', start);
            auto match = std::find_if(nodes->begin(), nodes->end(), [&](const UIRuntimeWidget& node) {
                return path.compare(start, end - start, node.Data.Name) == 0;
            });
            if (match == nodes->end())
                return nullptr;
            if (end == std::string::npos)
                return &*match;
            nodes = &match->Children;
            start = end + 1;
        }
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
        if (w && w->Data.Type == UIWidgetType::ProgressBar &&
            ((p == "Min" && v.as<float>(0) > UIProperty<float>(w->Data, "Max", 1)) ||
             (p == "Max" && v.as<float>(1) < UIProperty<float>(w->Data, "Min", 0))))
            return false;
        if (w && w->List && p == "ScrollPosition")
        {
            if (!ApplyProperty(path, p, v))
                return false;
            MutableFind(path)->List->Position = UIVec2(v).y;
            return true;
        }
        if (w && p == "SelectedIndex")
            return SetValue(path, v);
        if (w &&
            ((p == "Value" && (w->Data.Type == UIWidgetType::Slider || w->Data.Type == UIWidgetType::ProgressBar)) ||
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
        if (w->List && (p == "Items" || p == "ItemCount" || p == "ItemTemplate" || p == "RowHeight"))
            w->List->First = -1;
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
        if (p == "ItemStyle" || p == "TooltipStyle")
        {
            auto& id = p == "ItemStyle" ? w->ItemStyle : w->TooltipStyle;
            id       = AssetID::FromString(v.Scalar());
            LoadStyle(id);
        }
        if (w->Authored && p != "Visible" && p != "Enabled" && p != "Rect")
        {
            w->Authored[p] = YAML::Clone(v);
            if (p == "Texture")
                w->PictureID = AssetID::FromString(v.Scalar());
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
                    w->Interactable = w->Data.Type != UIWidgetType::BackgroundBlur &&
                                      w->Data.Type != UIWidgetType::ProgressBar && v.as<bool>();
                    w->Interactive = UIInteractive(w->Data.Type) || w->Interactable;
                }
            }
            w->Looks.clear();
            if (p == "Interactable" || p == "Style" || p == "States" ||
                std::find(UIStyleKeys().begin(), UIStyleKeys().end(), p) != UIStyleKeys().end())
                UpdateInteraction(0, {}, {}, {}, false, nullptr, true);
        }
        w->GeometryToken = 0;
        ++m_RenderRevision;
        if (path.empty())
        {
            if (p == "Rect")
                m_CustomCanvasRect = true;
            m_Dirty = true;
        }
        else if (w->Key.find("runtime:row:") != 0)
            m_Changes[w->Key][p] = YAML::Clone(v);
        if (p == "TextKey" || p == "StringTable" || p == "RichText" || (p == "Text" && w->Label))
            ResolveLabels(true, path.empty() ? nullptr : w, p == "StringTable");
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
        if (w->Data.Type == UIWidgetType::ProgressBar && (p == "Min" || p == "Max"))
            return SetValue(path, YAML::Node(UIProperty<float>(w->Data, "Value", 0)));
        if ((p == "Items" || p == "ItemCount") && UIProperty<int>(w->Data, "SelectedIndex", -1) >= w->ItemCount())
            return SetValue(path, YAML::Node(-1));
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
            w->GeometryToken    = 0;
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
        w->GeometryToken = 0;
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
