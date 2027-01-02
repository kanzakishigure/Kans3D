#include "KansEditorCore/Gizmo/Planar.h"
#include "Kans3D/Tiles/Tilemap.h"
#include <algorithm>
#include <cstdio>
#include <map>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Renderer/2D/SpriteDeformation.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Renderer/2D/SpritePlacement.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Scene/Components/SortingOrder.h"
#include "Kans3D/Text/TextComponent.h"
#include "Kans3D/UI/UIComponents.h"
#include "Kans3D/UI/UIInstance.h"

namespace Kans::Gizmo
{
    bool Frame2D::Touches(glm::vec2 a, glm::vec2 b, bool enclose) const
    {
        const auto gap  = glm::abs(Center - (a + b) * .5f);
        const auto half = glm::abs(b - a) * .5f;
        if (enclose)
            return glm::all(glm::lessThanEqual(gap + Extent(), half));
        if (glm::any(glm::greaterThan(gap, half + Extent())))
            return false;
        // Test both sets of separating axes. An AABB alone would catch empty corners.
        for (int i = 0; i < 2; ++i)
        {
            glm::vec2 n(-Axes[i].y, Axes[i].x);
            if (std::abs(glm::dot(n, Center - (a + b) * .5f)) >
                glm::dot(glm::abs(n), half) + .5f * std::abs(glm::dot(n, Axes[1 - i])))
                return false;
        }
        return true;
    }

    bool CanTransform(Scene& scene, Entity entity)
    {
        auto parent = scene.GetParent(entity);
        return !parent || glm::determinant(scene.GetWorldTransform(parent)) != 0;
    }

    static AssetID RequestedFrame(Entity e)
    {
        auto id = e.GetComponent<SpriteRendererComponent>().Sprite;
        return e.HasComponent<SpriteAnimatorComponent>() ? e.GetComponent<SpriteAnimatorComponent>().Current(id) : id;
    }

    bool HasFrame(Scene& scene, Entity e)
    {
        if (e.HasComponent<SpriteRendererComponent>())
        {
            const auto& sprite = e.GetComponent<SpriteRendererComponent>();
            return !sprite.Facing.ShadowOnly && sprite.Color.a > 0 && !sprite.SpriteMask &&
                   (!RequestedFrame(e).IsValid() || scene.GetRenderWorld().DisplayedSprite(entt::entity(e)));
        }
        if (e.HasComponent<UIWorldComponent>())
        {
            if (!e.GetComponent<UIWorldComponent>().Visible)
                return false;
            auto instance = scene.GetRenderWorld().GetUIInstance(e, true);
            return instance && instance->Data();
        }
        return true;
    }

    Frame2D ObjectFrame(Scene& scene, Entity entity, Plane plane, bool placing)
    {
        auto    world = scene.GetWorldTransform(entity);
        Frame2D frame;
        frame.Pivot = plane.Project(world[3]);
        if (entity.HasComponent<SpriteRendererComponent>())
        {
            const auto& sprite = entity.GetComponent<SpriteRendererComponent>();
            world              = sprite.PictureTransform(world);
            auto id            = RequestedFrame(entity);
            if (id.IsValid())
            {
                auto displayed = scene.GetRenderWorld().DisplayedSprite(entt::entity(entity));
                if (placing && !displayed)
                    if (auto assets = scene.GetAssetManager())
                    {
                        auto loaded = assets->Load<SpriteAsset>(id);
                        if (auto asset = std::get_if<Ref<const SpriteAsset>>(&loaded))
                            displayed = *asset;
                        else if (Log::GetCoreLogger())
                            CORE_WARN("{}", std::get<AssetError>(loaded).Message);
                    }
                if (!displayed)
                    return {frame.Pivot, frame.Pivot, glm::mat2(0)};
                Ref<const SpriteDeformation> skin;
                if (displayed->Geometry && sprite.DrawMode == SpriteDrawMode::Simple)
                    skin = BindSprite(scene, entity, *displayed);
                if (skin)
                {
                    // Keep the handles in the entity's axes, even on a rotated parent.
                    auto box = skin->WorldBounds(SpriteRigTransform(glm::mat4(1), sprite.FlipX, sprite.FlipY));
                    world = glm::scale(glm::translate(world, box.Center()), glm::vec3(glm::vec2(box.Max - box.Min), 1));
                }
                else
                    world = displayed->Transform(world,
                                                 sprite.FlipX,
                                                 sprite.FlipY,
                                                 sprite.DrawMode == SpriteDrawMode::Simple ? displayed->Size() :
                                                                                             sprite.Size);
            }
        }
        else if (entity.HasComponent<TilemapComponent>())
        {
            const auto map = TilemapComponent::Resolved(scene, entity);
            glm::vec2 low(FLT_MAX), high(-FLT_MAX);
            for (const auto& [key, block] : map.Cells.Chunks())
            {
                constexpr int side = TileChunk::Side;
                const glm::ivec2 base(key.first * side, key.second * side);
                for (int i = 0; i < side * side; ++i)
                    if (block->Cells[i].ID)
                    {
                        auto p = map.Center(base + glm::ivec2(i % side, i / side));
                        low    = glm::mix(low, p, glm::lessThan(p, low));
                        high   = glm::mix(high, p, glm::greaterThan(p, high));
                    }
            }
            if (!map.Cells.Chunks().empty())
                world = glm::scale(glm::translate(world, glm::vec3((low + high) * .5f, 0)),
                                   glm::vec3(high - low + map.CellSize, 1));
        }
        else if (entity.HasComponent<UIWorldComponent>())
        {
            const auto&   ui = entity.GetComponent<UIWorldComponent>();
            TextComponent style;
            style.Billboard = ui.Billboard;
            const auto eye  = plane.Eye ? plane.Eye->Position : plane.Normal();
            const auto view = plane.Eye ? plane.Eye->viewMatrix : glm::lookAt(eye, glm::vec3(0), plane.World({0, 1}));
            world           = TextWorldTransform(style, scene.GetSpringBoneRenderTransform(entity), eye, view);
            world           = glm::scale(world, glm::vec3(ui.WorldSize, 1));
        }
        else if (entity.HasComponent<TextComponent>())
        {
            const auto bounds = scene.GetRenderWorld().GetTextLayout(entity)->LocalBounds();
            if (bounds.IsValid())
                world = glm::scale(glm::translate(world, bounds.Center()),
                                   glm::vec3(glm::vec2(bounds.Max - bounds.Min), 1));
        }
        else
        {
            auto box = scene.GetWorldBounds(entity);
            if (box.IsValid())
            {
                frame.Center    = plane.Project(box.Center());
                frame.Axes      = glm::mat2(1);
                const auto size = glm::abs(plane.Project(box.Max - box.Min));
                frame.Axes[0].x = size.x;
                frame.Axes[1].y = size.y;
                return frame;
            }
        }
        frame.Center = plane.Project(world[3]);
        frame.Axes   = {plane.Project(world[0]), plane.Project(world[1])};
        return frame;
    }

    Frame2D SelectionFrame(Scene& scene, const std::vector<Entity>& selection, Plane plane)
    {
        if (selection.empty())
            return {};
        auto frame = ObjectFrame(scene, selection.front(), plane);
        if (selection.size() == 1)
            return frame;
        auto low = frame.Center - frame.Extent(), high = frame.Center + frame.Extent();
        for (size_t i = 1; i < selection.size(); ++i)
        {
            auto item = ObjectFrame(scene, selection[i], plane);
            low       = glm::min(low, item.Center - item.Extent());
            high      = glm::max(high, item.Center + item.Extent());
        }
        frame.Center = frame.Pivot = (low + high) * .5f;
        frame.Axes                 = {{high.x - low.x, 0}, {0, high.y - low.y}};
        return frame;
    }

    std::vector<Entity> PlanarObjects(Scene& scene, const std::unordered_set<UUID>& hidden)
    {
        auto                pending = scene.GetRootEntities();
        std::vector<Entity> objects;
        for (size_t i = 0; i < pending.size(); ++i)
        {
            Entity e = pending[i];
            for (UUID child : e.GetComponent<RelationshipComponent>().Children)
                if (auto item = scene.GetEntityByUUID(child))
                    pending.push_back(item);
            if (hidden.count(e.GetUUID()) || !scene.IsEntityActive(e))
                continue;
            if ((e.HasComponent<SpriteRendererComponent>() || e.HasComponent<TextComponent>() ||
                 e.HasComponent<UIWorldComponent>() || e.HasComponent<TilemapComponent>()) &&
                HasFrame(scene, e))
                objects.push_back(e);
        }
        return objects;
    }

    void SnapIndex::Build(Scene&                          scene,
                          const std::vector<Entity>&      selection,
                          Plane                           plane,
                          const std::unordered_set<UUID>& hidden)
    {
        for (auto& lines : Lines)
            lines.clear();
        auto excluded = hidden;
        auto pending  = selection;
        while (!pending.empty())
        {
            auto e = pending.back();
            pending.pop_back();
            excluded.insert(e.GetUUID());
            for (auto child : scene.GetChildren(e))
                pending.push_back(child);
        }
        for (Entity e : PlanarObjects(scene, excluded))
        {
            auto frame = ObjectFrame(scene, e, plane);
            auto half  = frame.Extent();
            for (int i = 0; i < 2; ++i)
                for (float value : {frame.Center[i] - half[i], frame.Pivot[i], frame.Center[i] + half[i]})
                    if (std::isfinite(value))
                        Lines[i].push_back(value);
        }
        for (auto& lines : Lines)
            std::sort(lines.begin(), lines.end());
    }

    glm::vec2 SnapIndex::Move(const Frame2D& frame, glm::vec2 delta, float step, float tolerance, glm::bvec2 axes)
    {
        const auto half = frame.Extent();
        for (int i = 0; i < 2; ++i)
        {
            Guide[i].reset();
            if (!axes[i])
            {
                delta[i] = 0;
                continue;
            }
            float best = tolerance;
            float offset =
                step > 0 ? std::round((frame.Pivot[i] + delta[i]) / step) * step - frame.Pivot[i] - delta[i] : 0;
            const auto& lines = Lines[i];
            if (best > 0 && !lines.empty())
                for (float value : {frame.Pivot[i], frame.Center[i] - half[i], frame.Center[i] + half[i]})
                {
                    float point    = value + delta[i];
                    auto  consider = [&](float line) {
                        if (std::abs(line - point) < best)
                        {
                            best     = std::abs(line - point);
                            Guide[i] = line;
                            offset   = line - point;
                        }
                    };
                    auto it = std::lower_bound(lines.begin(), lines.end(), point);
                    if (it != lines.end())
                        consider(*it);
                    if (it != lines.begin())
                        consider(*std::prev(it));
                }
            delta[i] += offset;
        }
        return delta;
    }

    glm::vec2 SnapIndex::Point(glm::vec2 point, float step, float tolerance)
    {
        return Move({{}, {}, glm::mat2(0)}, point, step, tolerance);
    }
} // namespace Kans::Gizmo

namespace Kans::Gizmo
{
    RectHit HitRect(const Frame2D& frame, glm::vec2 point, float radius)
    {
        // A coincident square owns its centre. The visible ring remains draggable around it.
        const float pivotDistance = glm::distance(frame.Pivot, point);
        if (pivotDistance <= radius * 1.3f)
        {
            float closest = radius;
            for (auto h : RectHandles)
                closest = (std::min)(closest, glm::distance(frame.At(h), point));
            if (closest > radius * .6f || (pivotDistance < closest && pivotDistance < radius * .6f))
                return {RectAction::Pivot};
        }
        if (!glm::determinant(frame.Axes))
            return {};
        const auto local  = glm::inverse(frame.Axes) * (point - frame.Center);
        const bool inside = glm::all(glm::lessThanEqual(glm::abs(local), glm::vec2(.5f)));
        RectHit    hit;
        float      best = radius;
        for (auto handle : RectHandles)
        {
            float d = glm::distance(frame.At(handle), point);
            if (d <= best)
            {
                best = d;
                hit  = {RectAction::Resize, handle};
            }
            else if (!inside && hit.Action == RectAction::None && handle.x && handle.y && d < radius * 3)
                hit = {RectAction::Rotate, handle};
        }
        if (inside && hit.Action == RectAction::None)
            hit.Action = RectAction::Move;
        return hit;
    }

    void RectDrag::Begin(Scene&                     scene,
                         const std::vector<Entity>& selection,
                         Plane                      plane,
                         Frame2D                    frame,
                         RectHit                    hit,
                         glm::vec2                  mouse)
    {
        m_Scene = &scene;
        m_Plane = plane;
        m_Frame = frame;
        m_Hit   = hit;
        m_Mouse = mouse;
        m_Pivot = frame.Pivot;
        if (hit.Action == RectAction::Move || hit.Action == RectAction::Rotate)
            m_Targets.Begin(scene, selection);
        else
            for (Entity e : selection)
            {
                Entity parent = scene.GetParent(e);
                auto   matrix = parent ? scene.GetWorldTransform(parent) : glm::mat4(1);
                if (glm::determinant(matrix) == 0)
                    continue;
                auto& item         = m_Items.emplace_back();
                item.ID            = e.GetUUID();
                item.Start         = e.GetComponent<TransformComponent>();
                item.World         = scene.GetWorldTransform(e);
                item.InverseParent = glm::inverse(matrix);
                if (e.HasComponent<SpriteRendererComponent>())
                    item.Sprite = e.GetComponent<SpriteRendererComponent>();
            }
    }

    std::string
    RectDrag::Update(glm::vec2 mouse, bool shift, bool alt, SnapIndex* snap, float step, float tolerance, float degrees)
    {
        char      label[96] {};
        glm::vec2 d = mouse - m_Mouse;
        if (m_Hit.Action == RectAction::Rotate)
        {
            const auto a = m_Mouse - m_Frame.Pivot, b = mouse - m_Frame.Pivot;
            float      angle = glm::degrees(std::atan2(a.x * b.y - a.y * b.x, glm::dot(a, b)));
            if (snap)
                angle = SnapValue(angle, degrees);
            Delta delta;
            delta.Op             = Operation::Rotate;
            delta.Pivot.Position = m_Plane.World(m_Frame.Pivot);
            delta.Rotation       = glm::angleAxis(glm::radians(angle), m_Plane.Normal());
            m_Targets.Apply(delta);
            std::snprintf(label, sizeof(label), "Angle  %.2f deg", angle);
        }
        else if (m_Hit.Action == RectAction::Move)
        {
            if (snap)
                d = snap->Move(m_Frame, d, step, tolerance);
            Delta delta;
            delta.Op          = Operation::Translate;
            delta.Translation = m_Plane.World(d);
            m_Targets.Apply(delta);
            m_Pivot = m_Frame.Pivot + d;
            std::snprintf(label, sizeof(label), "Move  %.3f, %.3f", d.x, d.y);
        }
        else if (m_Hit.Action == RectAction::Pivot)
        {
            m_Pivot = m_Frame.Pivot + d;
            if (snap)
                m_Pivot = snap->Point(m_Pivot, step, tolerance);
            if (m_Items.size() == 1 && m_Items[0].Sprite)
            {
                const auto& item = m_Items.front();
                auto        e    = m_Scene->GetEntityByUUID(item.ID);
                if (e && e.HasComponent<SpriteRendererComponent>() && glm::determinant(item.World) != 0)
                {
                    auto      transform = item.Start;
                    auto      sprite    = *item.Sprite;
                    glm::vec4 translation(m_Plane.World(m_Pivot - m_Frame.Pivot), 0);
                    transform.Position += glm::vec3(item.InverseParent * translation);
                    sprite.PivotOffset += glm::vec3(glm::inverse(item.World) * translation);
                    e.SetComponent(transform);
                    e.SetComponent(sprite);
                }
            }
            std::snprintf(label, sizeof(label), "Pivot  %.3f, %.3f", m_Pivot.x, m_Pivot.y);
        }
        else if (m_Hit.Action == RectAction::Resize)
        {
            const auto h      = m_Hit.Handle;
            const auto anchor = alt ? m_Frame.Center : m_Frame.At(-h);
            const auto handle = m_Frame.At(h);
            auto       point  = handle + d;
            if (snap)
                point = snap->Point(point, step, tolerance);
            auto      inverse = glm::inverse(m_Frame.Axes);
            auto      local   = inverse * (point - anchor);
            auto      span    = h * (alt ? 1.f : 2.f);
            glm::vec2 factor(1);
            for (int i = 0; i < 2; ++i)
                if (span[i] != 0)
                    factor[i] = local[i] / span[i];
            if (shift)
            {
                auto direction = handle - anchor;
                factor         = glm::vec2(glm::dot(direction, point - anchor) / glm::dot(direction, direction));
            }
            auto scalePoint = [&](glm::vec2 p) { return anchor + m_Frame.Axes * (factor * (inverse * (p - anchor))); };
            m_Pivot         = scalePoint(m_Frame.Pivot);
            for (const auto& item : m_Items)
            {
                auto e = m_Scene->GetEntityByUUID(item.ID);
                if (!e || !e.HasComponent<TransformComponent>())
                    continue;
                auto       transform = item.Start;
                const auto origin    = m_Plane.Project(item.World[3]);
                transform.Position +=
                    glm::vec3(item.InverseParent * glm::vec4(m_Plane.World(scalePoint(origin) - origin), 0));
                if (m_Items.size() > 1)
                {
                    // Map the complete basis through the selection rectangle. Inverse-parent
                    // multiplication may produce shear, which SetWorldTransform keeps exactly.
                    auto matrix = item.World;
                    for (int i = 0; i < 3; ++i)
                    {
                        const auto axis = m_Plane.Project(item.World[i]);
                        matrix[i] += glm::vec4(m_Plane.World(m_Frame.Axes * (factor * (inverse * axis)) - axis), 0);
                    }
                    matrix[3] += glm::vec4(m_Plane.World(scalePoint(origin) - origin), 0);
                    if (item.Sprite && item.Sprite->DrawMode != SpriteDrawMode::Simple &&
                        e.HasComponent<SpriteRendererComponent>())
                    {
                        auto sprite = *item.Sprite;
                        for (int i = 0; i < 2; ++i)
                        {
                            float length = glm::length(item.World[i]);
                            float ratio  = length > 0 ? glm::length(matrix[i]) / length : 1.f;
                            if (ratio > 0)
                            {
                                matrix[i] /= ratio;
                                sprite.Size[i] *= ratio;
                                sprite.PivotOffset[i] *= ratio;
                            }
                        }
                        e.SetComponent(sprite);
                    }
                    m_Scene->SetWorldTransform(e, matrix);
                    continue;
                }
                if (item.Sprite && item.Sprite->DrawMode != SpriteDrawMode::Simple &&
                    e.HasComponent<SpriteRendererComponent>())
                {
                    auto sprite = *item.Sprite;
                    sprite.Size *= glm::abs(factor);
                    sprite.PivotOffset *= glm::vec3(glm::abs(factor), 1);
                    transform.Scale *= glm::vec3(factor.x < 0 ? -1 : 1, factor.y < 0 ? -1 : 1, 1);
                    e.SetComponent(sprite);
                }
                else
                    transform.Scale *= glm::vec3(factor, 1);
                e.SetComponent(transform);
            }
            std::snprintf(label,
                          sizeof(label),
                          "Size  %.3f x %.3f",
                          glm::length(m_Frame.Axes[0] * factor.x),
                          glm::length(m_Frame.Axes[1] * factor.y));
        }
        return label;
    }

    void RectDrag::End(bool cancel)
    {
        if (cancel)
        {
            m_Targets.Restore();
            m_Pivot = m_Frame.Pivot;
            for (const auto& item : m_Items)
                if (auto e = m_Scene->GetEntityByUUID(item.ID))
                {
                    e.SetComponent(item.Start);
                    if (item.Sprite && e.HasComponent<SpriteRendererComponent>())
                        e.SetComponent(*item.Sprite);
                }
        }
        m_Items.clear();
        m_Targets.Clear();
        m_Scene = nullptr;
        m_Hit   = {};
    }
} // namespace Kans::Gizmo

namespace Kans::Gizmo
{
    static bool Group(Entity e)
    {
        return e.HasComponent<SortingGroupComponent>() || e.GetComponent<TransformComponent>().SortingGroup;
    }

    template<class F>
    static void ForEachPart(Entity e, F visit)
    {
        auto part = [&](SortPart kind, auto* type) {
            using T = std::remove_pointer_t<decltype(type)>;
            if (e.HasComponent<T>())
                visit(kind, e.GetComponent<T>());
        };
        part(SortPart::Sprite, static_cast<SpriteRendererComponent*>(nullptr));
        part(SortPart::Tile, static_cast<TilemapComponent*>(nullptr));
        part(SortPart::Mesh, static_cast<MeshComponent*>(nullptr));
        part(SortPart::Mesh, static_cast<EditableMeshComponent*>(nullptr));
        part(SortPart::Text, static_cast<TextComponent*>(nullptr));
        part(SortPart::UI, static_cast<UIWorldComponent*>(nullptr));
        part(SortPart::Particle, static_cast<ParticleSystemComponent*>(nullptr));
        part(SortPart::Line, static_cast<LineComponent*>(nullptr));
        part(SortPart::Trail, static_cast<TrailComponent*>(nullptr));
    }

    static Entity OuterGroup(Scene& scene, Entity e)
    {
        Entity result;
        for (auto parent = e; parent; parent = scene.GetParent(parent))
            if (Group(parent))
                result = parent;
        return result;
    }

    static uint32_t SortingLayerValueForGroup(Entity group)
    {
        return group.HasComponent<SortingGroupComponent>() ? group.GetComponent<SortingGroupComponent>().SortingLayer :
                                                             group.GetComponent<TransformComponent>().SortingLayer;
    }

    void IsolateLayer(Scene& scene, RenderView& view, uint32_t layer)
    {
        view.ShowOnly.emplace();
        auto excluded = CreateRef<RenderView::PartMask>();
        auto objects  = scene.GetRootEntities();
        for (size_t i = 0; i < objects.size(); ++i)
        {
            Entity e = objects[i];
            for (auto child : scene.GetChildren(e))
                objects.push_back(child);
            if (auto group = OuterGroup(scene, e))
            {
                if (SortingLayerValueForGroup(group) == layer)
                    view.ShowOnly->insert(e.GetUUID());
                continue;
            }
            const auto fallback = e.GetComponent<TransformComponent>().SortingLayer;
            uint32_t   mask     = 0;
            bool       visible  = false;
            ForEachPart(e, [&](SortPart kind, const auto& part) {
                if ((part.SortingLayer ? part.SortingLayer : fallback) == layer)
                    visible = true;
                else
                    mask |= 1u << unsigned(kind);
            });
            if (!mask || visible)
                view.ShowOnly->insert(e.GetUUID());
            if (mask && visible)
                excluded->emplace(e.GetUUID(), mask);
        }
        view.HiddenParts = excluded->empty() ? nullptr : excluded;
    }

    uint32_t OuterLayer(Scene& scene, Entity e)
    {
        auto group = OuterGroup(scene, e);
        return group ? SortingLayerValueForGroup(group) : SortingLayerValue(e);
    }

    void ChangeOrder(Scene&                          scene,
                     const std::vector<Entity>&      selection,
                     const std::unordered_set<UUID>& hidden,
                     const RenderView&               view,
                     OrderChange                     change)
    {
        const auto               sorting = scene.GetRenderWorld().CollectSorting(view);
        std::unordered_set<UUID> chosen;
        for (Entity e : selection)
            chosen.insert(e.GetUUID());
        struct Entry
        {
            Entity     Object;
            SortingKey Key;
            bool       Selected;
            void (*Write)(Entity, int) = nullptr;
        };
        std::map<std::pair<size_t, uint64_t>, std::vector<Entry>> layers;
        auto&                                                     world = scene.GetRenderWorld();
        world.Synchronize(false);
        std::vector<ViewSprite> sprites;
        world.CollectSprites(sprites, hidden, view.Assets.get(), false, nullptr, nullptr, &view);
        std::unordered_map<UUID, size_t>                                         sequence;
        std::array<std::unordered_map<UUID, glm::vec3>, size_t(SortPart::Count)> points;
        for (auto& sprite : sprites)
        {
            auto id      = sprite.LayerOwner;
            sequence[id] = sequence.size();
            auto origin  = PlaceSprite(sprite, view);
            const bool centre  = sorting.Get({id, sprite.Part}).Centre || !sorting.Active();
            points[size_t(sprite.Part)][id] =
                centre && sprite.Deformation ?
                    sprite.Deformation->ConservativeBounds().Transformed(sprite.Transform).Center() :
                    glm::vec3((centre ? sprite.Transform : origin)[3]);
        }
        const auto& camera = view.Scene.sceneCamera;
        for (auto& text : world.CollectTexts(hidden, &view))
        {
            if (view.Picture.SnapText)
                SnapToPicture(
                    text.Transform, camera.camera.GetProjectionMatrix() * camera.viewMatrix, view.Viewport, {});
            points[size_t(SortPart::Text)][text.EntityID] = text.SortingPoint(camera);
        }
        RenderView ribbons;
        ribbons.Scene.sceneCamera = camera;
        ribbons.RenderLayers      = view.RenderLayers;
        ribbons.HiddenParts       = view.HiddenParts;
        world.CollectRibbons(ribbons, hidden);
        for (const auto& ribbon : ribbons.Ribbons)
            if (!ribbon.Particle)
            {
                const auto& draw                         = ribbon.Draw;
                points[size_t(draw.Part)][draw.EntityID] = draw.BoundsCentre();
            }
        auto pending = scene.GetRootEntities();
        for (size_t i = 0; i < pending.size(); ++i)
        {
            Entity item = pending[i];
            for (auto child : scene.GetChildren(item))
                pending.push_back(child);
            auto id = item.GetUUID();
            if (!scene.IsEntityActive(item) || hidden.count(id))
                continue;
            if (Group(item))
            {
                const auto& path   = sorting.Path(sorting.Get(id).Group);
                const auto  parent = path.size() > 1 ? path[path.size() - 2].ID : 0;
                layers[{path.back().Layer, parent}].push_back({item, path.back(), chosen.count(id) != 0});
                continue;
            }
            ForEachPart(item, [&](SortPart part, const auto& component) {
                if (view.HidesPart(id, part))
                    return;
                const auto& key      = sorting.Get({id, part});
                const auto& centres  = points[size_t(part)];
                const auto  pos      = centres.count(id) ? centres.at(id) : glm::vec3(scene.GetWorldTransform(item)[3]);
                const auto  distance = sorting.Distance(pos - camera.Position);
                const auto  tie =
                    !sorting.Active() && (part == SortPart::Sprite || part == SortPart::Tile) && sequence.count(id) ?
                        uint64_t(sequence.at(id)) :
                        uint64_t(id);
                using T              = std::decay_t<decltype(component)>;
                auto write           = [](Entity e, int order) {
                    if (!order && e.GetComponent<TransformComponent>().SortingOrder)
                        MigrateTransformSorting(e);
                    if (e.GetComponent<T>().SortingOrder != order)
                        e.PatchComponent<T>([&](T& value) { value.SortingOrder = order; });
                };
                layers[{key.Layer, key.Group}].push_back(
                    {item, {key.Layer, key.Order, distance, tie}, chosen.count(id) != 0, write});
            });
        }
        for (auto& [key, entries] : layers)
        {
            if (!std::any_of(entries.begin(), entries.end(), [](const Entry& item) { return item.Selected; }))
                continue;
            std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.Key < b.Key; });
            const bool reverse = change == OrderChange::Backward || change == OrderChange::Back;
            if (reverse)
                std::reverse(entries.begin(), entries.end());
            const auto before = entries;
            if (change == OrderChange::Back || change == OrderChange::Front)
                std::stable_partition(entries.begin(), entries.end(), [](const Entry& e) { return !e.Selected; });
            else
                for (size_t i = entries.size(); i > 1; --i)
                    if (entries[i - 2].Selected && !entries[i - 1].Selected)
                        std::swap(entries[i - 2], entries[i - 1]);
            if (std::equal(entries.begin(), entries.end(), before.begin(), [](const Entry& a, const Entry& b) {
                    return a.Object == b.Object;
                }))
                continue;
            // Keep existing order slots, splitting ties in the direction of travel.
            int64_t       previous = before.front().Key.Order;
            const int64_t sign     = reverse ? -1 : 1;
            for (size_t i = 0; i < entries.size(); ++i)
            {
                int64_t order = before[i].Key.Order;
                if (i && sign * (order - previous) <= 0)
                {
                    auto left              = entries[i - 1].Key;
                    auto right             = entries[i].Key;
                    left.Order             = right.Order;
                    const bool tiedInOrder = sorting.Active() && (reverse ? right < left : left < right);
                    order                  = tiedInOrder ? previous : previous + sign;
                }
                const int64_t remaining = int64_t(entries.size() - i - 1);
                order                   = reverse ? (std::max)(order, int64_t(INT32_MIN) + remaining) :
                                                    (std::min)(order, int64_t(INT32_MAX) - remaining);
                Entity    e             = entries[i].Object;
                const int value         = int(order);
                if (entries[i].Write)
                {
                    if (entries[i].Key.Order != value)
                        entries[i].Write(e, value);
                }
                else if (e.HasComponent<SortingGroupComponent>())
                    SortingValue(e, &SortingGroupComponent::SortingOrder, &value);
                else
                    SortingValue(e, &TransformComponent::SortingOrder, &value);
                previous = order;
            }
        }
    }

    void
    Arrange(Scene& scene, const std::vector<Entity>& selection, Plane plane, int axis, float anchor, bool distribute)
    {
        if (selection.size() < 2)
            return;
        struct Item
        {
            Entity Object;
            float  Value;
        };
        std::vector<Item> items;
        auto              frame = SelectionFrame(scene, selection, plane);
        for (Entity e : selection)
        {
            if (!CanTransform(scene, e) || !HasFrame(scene, e))
                continue;
            auto f = ObjectFrame(scene, e, plane);
            items.push_back({e, f.Center[axis] + anchor * f.Extent()[axis]});
        }
        if (items.size() < 2)
            return;
        std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.Value < b.Value; });
        for (size_t i = 0; i < items.size(); ++i)
        {
            auto&       item = items[i];
            const float target =
                distribute ? glm::mix(items.front().Value, items.back().Value, float(i) / float(items.size() - 1)) :
                             frame.Center[axis] + anchor * frame.Extent()[axis];
            if (target == item.Value)
                continue;
            glm::vec2 translation(0);
            translation[axis] = target - item.Value;
            GizmoTargets targets;
            targets.Begin(scene, {item.Object});
            Delta delta;
            delta.Op          = Operation::Translate;
            delta.Translation = plane.World(translation);
            targets.Apply(delta);
        }
    }
} // namespace Kans::Gizmo
