#include "kspch.h"
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Asset/Runtime/TextureBlocks.h"
#include "Kans3D/Renderer/2D/SpriteLayout.h"
#include "Kans3D/Scene/Components/ComponentRegistry.h"
#include "ShapeGeometry2D.h"
namespace Kans
{
    namespace
    {
        using V      = glm::vec2;
        using Points = std::vector<V>;
        template<class T>
        void Register(ComponentRegistry& registry, const char* name)
        {
            if (registry.Find(typeid(T)))
                return;
            auto& entry     = registry.Register<T>(name, "\xef\x97\x8b", "Physics 2D");
            auto  qualified = entt::type_name<T>::value();
            entry.SceneKey  = std::string(qualified.substr(qualified.rfind(':') + 1));
            entry.Serialize = [](Entity e) {
                YAML::Node node;
                e.GetComponent<T>().Fields([&](const char* key, const auto& value) {
                    using U = std::decay_t<decltype(value)>;
                    if constexpr (std::is_same_v<U, V>)
                        node[key] = std::array<float, 2> {value.x, value.y};
                    else if constexpr (std::is_same_v<U, Points>)
                    {
                        YAML::Node points(YAML::NodeType::Sequence);
                        for (auto p : value)
                            points.push_back(std::array<float, 2> {p.x, p.y});
                        node[key] = points;
                    }
                    else if constexpr (std::is_enum_v<U>)
                        node[key] = int(value);
                    else
                        node[key] = value;
                });
                return YAML::Dump(node);
            };
            entry.Deserialize = [](Entity e, const std::string& text) {
                const YAML::Node node = YAML::Load(text);
                T                component;
                component.Fields([&](const char* key, auto& value) {
                    using U                = std::decay_t<decltype(value)>;
                    const YAML::Node field = node[key];
                    if (!field)
                        return;
                    auto point = [](const YAML::Node item) { return V(item[0].as<float>(), item[1].as<float>()); };
                    if constexpr (std::is_same_v<U, V>)
                        value = point(field);
                    else if constexpr (std::is_same_v<U, Points>)
                    {
                        value.clear();
                        for (const YAML::Node item : field)
                            value.push_back(point(item));
                    }
                    else if constexpr (std::is_enum_v<U>)
                        value = U(field.as<int>());
                    else
                        value = field.as<U>();
                });
                if (e.HasComponent<T>())
                    e.SetComponent(component);
                else
                    e.AddComponent<T>(component);
            };
            if constexpr (std::is_same_v<T, Joint2DComponent>)
                entry.RemapEntities = [](Entity entity, const std::function<uint64_t(uint64_t)>& remap) {
                    auto id = entity.GetComponent<T>().Connected;
                    if (id)
                        entity.PatchComponent<T>([&](T& joint) { joint.Connected = remap(id); });
                };
        }
        V Lower(V a, V b) { return glm::mix(a, b, glm::lessThan(b, a)); }
        V Upper(V a, V b) { return glm::mix(a, b, glm::greaterThan(b, a)); }
        struct Pixels
        {
            Ref<const SpriteAsset>                Sprite;
            Ref<const TextureAsset>               Texture;
            std::variant<TextureData, AssetError> Decoded;
            const TextureData*                    Image    = nullptr;
            const SpriteRendererComponent*        Renderer = nullptr;
            bool                                  Pending  = false;
            template<class T>
            Ref<const T> Request(AssetManager& assets, AssetID id)
            {
                auto status = assets.Request<T>(id);
                // A runtime picture can be assigned before its pixels are published.
                Pending = status.State == AssetLoadState::Loading ||
                          (id.IsRuntime() && !status.Asset && !assets.IsRuntimeReleased(id));
                return status.Asset;
            }
            bool Load(Entity entity, AssetManager& assets, std::optional<const SpriteAsset*> displayed = {})
            {
                if (!entity.HasComponent<SpriteRendererComponent>())
                    return false;
                auto& renderer = entity.GetComponent<SpriteRendererComponent>();
                Renderer       = &renderer;
                auto id        = SpriteForPhysics2D(entity);
                if (id.IsValid())
                {
                    Sprite = Request<SpriteAsset>(assets, id);
                    if (!Sprite || !Sprite->Picture.x || !Sprite->Picture.y || !(Sprite->PixelsPerUnit > 0))
                        return false;
                }
                auto texture = Sprite ? Sprite->Texture : renderer.Texture;
                if (!texture.IsValid())
                    return false;
                Texture = Request<TextureAsset>(assets, texture);
                if (!Texture)
                    return false;
                // CPU pixels can arrive before the first sampleable mip. Only shadow fits
                // wait for the frame chosen by CollectSprites. Physics uses the CPU frame.
                if (Sprite && displayed && Sprite.get() != *displayed)
                {
                    Pending = *displayed != nullptr;
                    return false;
                }
                Image = &Texture->GetData();
                if (IsBlockCompressed(Image->Format))
                {
                    Decoded = DecodeTextureBlocks(*Image, 1);
                    Image   = std::get_if<TextureData>(&Decoded);
                }
                if (!Image || Image->Format != TexturePixelFormat::RGBA8 || Image->Mips.empty() ||
                    Image->Mips[0].Pixels.size() < size_t(Image->Width) * Image->Height * 4)
                    return false;
                return true;
            }
            // Emit each renderer patch in picture pixels, clipping the final repetition.
            template<class F>
            void Layout(F visit) const
            {
                const auto& r = *Renderer;
                V           dimensions(Image->Width, Image->Height);
                V           size = Sprite ? (r.DrawMode == SpriteDrawMode::Simple ? Sprite->Size() : r.Size) : V(1);
                V           sign(r.FlipX ? -1 : 1, r.FlipY ? -1 : 1);
                V           center = Sprite ? size * (V(.5f) - Sprite->Region.Pivot) * sign : V(0);
                center -= V(r.PivotOffset);
                auto        patch  = [&](glm::vec4 bounds, glm::vec4 uv, V repeat) {
                    V source = V(uv) * dimensions;
                    V extent = (V(uv.z, uv.w) - V(uv)) * dimensions;
                    if (!extent.x || !extent.y || !std::isfinite(repeat.x) || !std::isfinite(repeat.y) ||
                        !(repeat.x > 0 && repeat.y > 0))
                        return;
                    V span  = (V(bounds.z, bounds.w) - V(bounds)) * size / repeat;
                    V scale = span / extent;
                    for (int y = 0; y < repeat.y; ++y)
                        for (int x = 0; x < repeat.x; ++x)
                        {
                            V tile(x, y);
                            V end  = source + extent * Lower(repeat - tile, V(1));
                            V low  = Upper(V(0), Lower(source, end));
                            V high = Lower(dimensions, Upper(source, end));
                            if (low.x >= high.x || low.y >= high.y)
                                continue;
                            V    start = center + V(bounds) * size + tile * span;
                            auto map   = [&](V p) { return start + (glm::clamp(p, low, high) - source) * scale; };
                            auto solid = [&](int i, int j) {
                                if (i + 1 <= low.x || j + 1 <= low.y || i >= high.x || j >= high.y)
                                    return false;
                                unsigned row =
                                    Image->Origin == TextureOrigin::BottomLeft ? unsigned(j) : Image->Height - 1 - j;
                                return Image->Mips[0].Pixels[4 * (size_t(row) * Image->Width + i) + 3] != std::byte {};
                            };
                            visit(low, high, map, solid);
                        }
                };
                if (Sprite && r.DrawMode != SpriteDrawMode::Simple)
                {
                    bool tiled  = r.DrawMode == SpriteDrawMode::Tiled;
                    auto border = tiled ? glm::vec4(0) : Sprite->Region.Border / Sprite->PixelsPerUnit;
                    SliceSprite(
                        {size, Sprite->Size(), border, tiled || r.Repeat}, Sprite->UV(), r.FlipX, r.FlipY, patch);
                }
                else
                {
                    auto bounds = glm::vec4(-sign * .5f, sign * .5f);
                    if (Sprite)
                        patch(bounds, Sprite->UV(), V(1));
                    else
                    {
                        auto rect = r.UVRect * r.TilingFactor;
                        V    origin(rect), delta = V(rect.z, rect.w) - origin;
                        if (!delta.x || !delta.y || !std::isfinite(delta.x) || !std::isfinite(delta.y))
                            return;
                        V low  = glm::floor(Lower(origin, origin + delta));
                        V high = glm::ceil(Upper(origin, origin + delta));
                        for (double y = low.y; y < high.y; ++y)
                            for (double x = low.x; x < high.x; ++x)
                            {
                                V tile(x, y);
                                V a = glm::clamp((tile - origin) / delta, V(0), V(1));
                                V b = glm::clamp((tile + V(1) - origin) / delta, V(0), V(1));
                                patch(glm::vec4((a - .5f) * sign, (b - .5f) * sign),
                                      glm::vec4(origin + delta * a - tile, origin + delta * b - tile),
                                      V(1));
                            }
                    }
                }
            }
        };

        using Corner = std::pair<int, int>;
        using Edges  = std::multimap<Corner, Corner>;
        Points Simplify(Points outline, float accuracy)
        {
            Points result;
            outline.push_back(outline.front());
            std::vector<std::pair<size_t, size_t>> work {{0, outline.size() - 1}};
            while (!work.empty())
            {
                auto [a, b] = work.back();
                work.pop_back();
                V      line   = outline[b] - outline[a];
                float  length = glm::dot(line, line), error = 0;
                size_t split = a;
                for (size_t i = a + 1; i < b; ++i)
                {
                    V     offset   = outline[i] - outline[a];
                    float t        = length > 0 ? glm::clamp(glm::dot(offset, line) / length, 0.f, 1.f) : 0;
                    float distance = glm::length(offset - line * t);
                    if (distance > error)
                    {
                        error = distance;
                        split = i;
                    }
                }
                if (split != a && (error > accuracy || (a == 0 && b == outline.size() - 1)))
                {
                    work.emplace_back(split, b);
                    work.emplace_back(a, split);
                }
                else
                    result.push_back(outline[a]);
            }
            if (result.size() < 3 && accuracy > 0)
            {
                outline.pop_back();
                return Simplify(std::move(outline), 0);
            }
            return result;
        }
    } // namespace
    AssetID SpriteForPhysics2D(Entity entity)
    {
        const auto& sprite = entity.GetComponent<SpriteRendererComponent>();
        if (!sprite.SpriteMask && entity.HasComponent<SpriteAnimatorComponent>())
            return entity.GetComponent<SpriteAnimatorComponent>().Current(sprite.Sprite);
        return sprite.Sprite;
    }
    void RegisterPhysics2D(ComponentRegistry& registry)
    {
        Register<RigidBody2DComponent>(registry, "Rigid Body 2D");
        Register<BoxCollider2DComponent>(registry, "Box Collider 2D");
        Register<CircleCollider2DComponent>(registry, "Circle Collider 2D");
        Register<CapsuleCollider2DComponent>(registry, "Capsule Collider 2D");
        Register<PolygonCollider2DComponent>(registry, "Polygon Collider 2D");
        Register<EdgeCollider2DComponent>(registry, "Edge / Chain Collider 2D");
        Register<Area2DComponent>(registry, "Area 2D");
        Register<Joint2DComponent>(registry, "Joint 2D");
        Register<CharacterController2DComponent>(registry, "Character Controller 2D");
    }
    static bool FitPixels(const Pixels& pixels, BoxCollider2DComponent& shape)
    {
        V low(INFINITY), high(-INFINITY);
        pixels.Layout([&](V first, V end, auto map, auto solid) {
            for (int y = int(first.y); y < end.y; ++y)
                for (int x = int(first.x); x < end.x; ++x)
                    if (solid(x, y))
                    {
                        V a = map(V(x, y)), b = map(V(x + 1, y + 1));
                        low  = Lower(low, Lower(a, b));
                        high = Upper(high, Upper(a, b));
                    }
        });
        if (low.x >= high.x || low.y >= high.y)
            return false;
        shape.Size        = high - low;
        shape.Offset      = (low + high) * .5f;
        shape.PictureAxes = true;
        return true;
    }
    static bool FitPixels(Entity entity, const Pixels& pixels, PolygonCollider2DComponent& shape)
    {
        std::vector<Points> contours;
        bool                valid = true;
        pixels.Layout([&](V first, V end, auto map, auto solid) {
            Edges edges;
            for (int y = int(first.y); y < end.y; ++y)
                for (int x = int(first.x); x < end.x; ++x)
                    if (solid(x, y))
                    {
                        Corner a {x, y}, b {x + 1, y}, c {x + 1, y + 1}, d {x, y + 1};
                        if (!solid(x, y - 1))
                            edges.emplace(a, b);
                        if (!solid(x + 1, y))
                            edges.emplace(b, c);
                        if (!solid(x, y + 1))
                            edges.emplace(c, d);
                        if (!solid(x - 1, y))
                            edges.emplace(d, a);
                    }
            while (!edges.empty())
            {
                auto   start = edges.begin()->first, p = start;
                Points loop;
                do
                {
                    auto edge = edges.find(p);
                    if (edge == edges.end())
                    {
                        CORE_WARN("Open sprite pixel boundary on {}", uint64_t(entity.GetUUID()));
                        valid = false;
                        return;
                    }
                    loop.emplace_back(p.first, p.second);
                    p = edge->second;
                    edges.erase(edge);
                } while (p != start);
                auto& outline = contours.emplace_back(Simplify(std::move(loop), shape.Accuracy));
                for (auto& point : outline)
                    point = map(point);
            }
        });
        if (!valid || contours.empty())
            return false;
        shape.Offset      = {};
        shape.PictureAxes = true;
        shape.Points.clear();
        // Closing each loop explicitly keeps multi-contour shapes in the existing editable point list.
        for (auto& loop : contours)
        {
            shape.Points.insert(shape.Points.end(), loop.begin(), loop.end());
            if (contours.size() > 1)
                shape.Points.push_back(loop.front());
        }
        return true;
    }
    bool FitSprite2D(Entity entity, AssetManager& assets, BoxCollider2DComponent& shape)
    {
        Pixels pixels;
        return pixels.Load(entity, assets) && FitPixels(pixels, shape);
    }
    bool FitSprite2D(Entity entity, AssetManager& assets, PolygonCollider2DComponent& shape)
    {
        Pixels pixels;
        return pixels.Load(entity, assets) && FitPixels(entity, pixels, shape);
    }
    bool SpriteFits2D::Fit(Entity                            entity,
                           AssetManager*                     assets,
                           BoxCollider2DComponent&           shape,
                           std::optional<const SpriteAsset*> displayed)
    {
        const V pivot(entity.GetComponent<SpriteRendererComponent>().PivotOffset);
        Pixels  pixels;
        if (assets && pixels.Load(entity, *assets, displayed) && FitPixels(pixels, shape))
        {
            BoxCenter = shape.Offset + pivot;
            BoxSize   = shape.Size;
            return true;
        }
        // Only a pending picture keeps the old fit. A ready empty picture retires it.
        if (!pixels.Pending)
            BoxSize = {};
        if (BoxSize == V(0))
            return false;
        shape.Size   = BoxSize;
        shape.Offset = BoxCenter - pivot;
        return true;
    }
    bool SpriteFits2D::Fit(Entity                            entity,
                           AssetManager*                     assets,
                           PolygonCollider2DComponent&       shape,
                           std::optional<const SpriteAsset*> displayed)
    {
        const V pivot(entity.GetComponent<SpriteRendererComponent>().PivotOffset);
        Pixels  pixels;
        if (assets && pixels.Load(entity, *assets, displayed) && FitPixels(entity, pixels, shape))
        {
            Polygon      = shape.Points;
            PolygonPivot = pivot;
            return true;
        }
        if (!pixels.Pending)
            Polygon.clear();
        if (Polygon.empty())
            return false;
        shape.Points = Polygon;
        shape.Offset = PolygonPivot - pivot;
        return true;
    }
} // namespace Kans
