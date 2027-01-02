#include "kspch.h"
#include "PlaneLighting.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Asset/Runtime/TextureBlocks.h"
#include "Kans3D/Physics/TwoD/ShapeGeometry2D.h"
#include "Kans3D/Renderer/2D/SpriteDeformation.h"
#include "Kans3D/Renderer/2D/SpriteLayout.h"
#include "Kans3D/Renderer/View/RenderView.h"
#include "Kans3D/Renderer/Resource/RenderAssetCache.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Tiles/TileCollision.h"

namespace Kans
{
    struct PlaneLightingCache
    {
        struct Edge
        {
            glm::vec2 A, B;
            int       Owner;
            bool operator==(const Edge& other) const { return A == other.A && B == other.B && Owner == other.Owner; }
        };
        glm::mat4                       Projection;
        std::vector<Edge>               Edges;
        std::vector<ViewLight2D>        Lights;
        std::vector<int32_t>            Receivers;
        Ref<const std::vector<int32_t>> Data;
    };

    namespace
    {
        // Indexed by world XY, independent of projection jitter, letterboxing and camera motion.
        constexpr int Columns = 32, Rows = 18;
        using Words = std::vector<int32_t>;
        // Vulkan guarantees 128 MiB per storage range. Leave room for the largest 3D grid.
        constexpr size_t WordBudget = 30u * 1024 * 1024;
        constexpr size_t SlotBudget = (1u << 18) - 1; // Six low bits of an exact float integer are sprite flags.
        void             ReportCapacity()
        {
            static std::once_flag warned;
            if (Log::GetCoreLogger())
                std::call_once(warned, [] {
                    CORE_WARN("2D light list is full. Reduce overlapping lights, picture sizes or shadow outlines.");
                });
        }
        struct Bounds2D
        {
            glm::vec2 Low {FLT_MAX}, High {-FLT_MAX};
            void      Add(glm::vec2 p)
            {
                Low  = glm::min(Low, p);
                High = glm::max(High, p);
            }
        };
        struct Source
        {
            Bounds2D Box;
            int      Index;
            bool     Global;
        };
        int Bits(float x) { return glm::floatBitsToInt(x); }
        int Layers(Words& words, const std::vector<uint32_t>& layers)
        {
            if (layers.empty())
                return 0;
            int start = int(words.size());
            words.push_back(int(layers.size()));
            words.insert(words.end(), layers.begin(), layers.end());
            return start;
        }
        template<class T>
        Ref<const T> RequestPicture(RenderView& view, AssetID id, bool& complete)
        {
            auto& assets  = view.Assets->GetAssetManager();
            auto  request = assets.Request<T>(id);
            if (!request.IsReady())
            {
                complete &= request.State != AssetLoadState::Loading;
                assets.RecordLoadIssue(id, T::GetStaticType(), request.Error);
                return {};
            }
            return request.Asset;
        }
        template<class F>
        bool PicturePixels(RenderView& view, AssetID id, bool& complete, F use)
        {
            auto texture = RequestPicture<TextureAsset>(view, id, complete);
            if (!texture)
                return false;
            const TextureData* full;
            try
            {
                full = &texture->GetData();
            }
            catch (const std::runtime_error& error)
            {
                view.Assets->GetAssetManager().RecordLoadIssue(
                    id, AssetType::Texture, AssetError {AssetErrorCode::DamagedProduct, error.what()});
                return false;
            }
            const auto& data = *full;
            if (IsBlockCompressed(data.Format))
            {
                auto decoded = DecodeTextureBlocks(data, 1);
                if (auto* error = std::get_if<AssetError>(&decoded))
                {
                    view.Assets->GetAssetManager().RecordLoadIssue(id, AssetType::Texture, *error);
                    return false;
                }
                return use(std::get<TextureData>(decoded));
            }
            if (data.Format != TexturePixelFormat::RGBA8 || data.Mips.empty())
            {
                view.Assets->GetAssetManager().RecordLoadIssue(
                    id,
                    AssetType::Texture,
                    AssetError {AssetErrorCode::InvalidData, "2D light needs a colour picture"});
                return false;
            }
            return use(data);
        }
        unsigned Alpha(const TextureData& image, uint32_t x, uint32_t y)
        {
            if (image.Origin == TextureOrigin::TopLeft)
                y = image.Height - 1 - y;
            return unsigned(image.Mips.front().Pixels[4 * (size_t(y) * image.Width + x) + 3]);
        }

        // A view only sees one revision of each resident texture.
        using Cookies = std::map<std::tuple<AssetID, uint32_t, uint32_t, uint32_t, uint32_t>, int>;
        bool Outside(const glm::mat4& vp, const Bounds2D& box)
        {
            // Only cull where projection on screen is independent of receiver height.
            if (vp[2].x != 0 || vp[2].y != 0 || vp[2].w != 0)
                return false;
            const auto centre = vp * glm::vec4((box.High + box.Low) * .5f, 0, 1);
            const auto size   = (box.High - box.Low) * .5f;
            const auto delta  = glm::abs(vp[0]) * size.x + glm::abs(vp[1]) * size.y;
            return std::abs(centre.x) - delta.x > centre.w + delta.w ||
                   std::abs(centre.y) - delta.y > centre.w + delta.w;
        }
        bool Cookie(RenderView&        view,
                    const ViewLight2D& source,
                    Words&             words,
                    int                k,
                    Bounds2D&          box,
                    bool&              complete,
                    Cookies&           cookies,
                    const glm::mat4&   vp)
        {
            if (!source.Light.Sprite.IsValid())
                return false;
            auto picture = RequestPicture<SpriteAsset>(view, source.Light.Sprite, complete);
            if (!picture)
                return false;
            const auto      transform = picture->Transform(source.Transform, false, false);
            const glm::mat2 axes {glm::vec2(transform[0]), glm::vec2(transform[1])};
            if (!glm::determinant(axes))
                return false;
            const auto      inverse = glm::transpose(glm::inverse(axes));
            const glm::vec2 centre(transform[3]);
            const auto      extent = (glm::abs(axes[0]) + glm::abs(axes[1])) * .5f;
            box.Add(centre - extent);
            box.Add(centre + extent);
            words[k + 2] = Bits(centre.x);
            words[k + 3] = Bits(centre.y);
            for (int i = 0; i < 4; ++i)
                words[k + 25 + i] = Bits(inverse[i / 2][i % 2]);
            const auto rect = picture->Region.Rect;
            if (Outside(vp, box))
                return false;
            const auto key = std::make_tuple(picture->Texture, rect.x, rect.y, rect.z, rect.w);
            words[k + 23]  = int(rect.z);
            words[k + 24]  = int(rect.w);
            if (auto found = cookies.find(key); found != cookies.end())
            {
                words[k + 15] = found->second;
                return true;
            }
            if (uint64_t(rect.z) * rect.w > 4 * (WordBudget - words.size()))
            {
                if (Log::GetCoreLogger())
                    CORE_WARN("2D light {} skipped. Its sprite exceeds the remaining light buffer.",
                              uint64_t(source.Owner));
                return false;
            }
            words[k + 15] = int(words.size());
            return PicturePixels(view, picture->Texture, complete, [&](const TextureData& image) {
                if (image.Width != picture->Picture.x || image.Height != picture->Picture.y ||
                    uint64_t(rect.x) + rect.z > image.Width || uint64_t(rect.y) + rect.w > image.Height || !rect.z ||
                    !rect.w)
                {
                    view.Assets->GetAssetManager().RecordLoadIssue(
                        picture->Texture,
                        AssetType::Texture,
                        AssetError {AssetErrorCode::InvalidData, "Sprite light cut is outside its picture"});
                    return false;
                }
                unsigned packed = 0, index = 0;
                for (uint32_t y = 0; y < rect.w; ++y)
                    for (uint32_t x = 0; x < rect.z; ++x)
                    {
                        packed |= Alpha(image, x + rect.x, y + image.Height - rect.y - rect.w) << (8 * index++);
                        if (index == 4)
                        {
                            words.push_back(int32_t(packed));
                            index = packed = 0;
                        }
                    }
                if (index)
                    words.push_back(int32_t(packed));
                cookies.emplace(key, words[k + 15]);
                return true;
            });
        }

        using Edge = PlaneLightingCache::Edge;
        // Coalesce adjacent boundaries. A solid 512 x 512 silhouette still has just four edges.
        void OutlinePiece(const ViewSprite&  sprite,
                          const TextureData& image,
                          int                owner,
                          std::vector<Edge>& edges,
                          glm::vec4          box,
                          glm::vec4          rect,
                          glm::vec2          repeat)
        {
            auto size   = glm::vec2(image.Width, image.Height);
            auto uv     = glm::clamp(rect, glm::vec4(0), glm::vec4(1));
            auto start  = glm::ivec2(glm::round(glm::vec2(uv) * size));
            auto extent = glm::ivec2(glm::round(glm::vec2(uv.z, uv.w) * size)) - start;
            if (extent.x <= 0 || extent.y <= 0)
                return;
            const auto pixels = glm::vec2(extent) * repeat;
            if (!(pixels.x > 0 && pixels.y > 0))
                return;
            auto span = glm::ivec2(glm::ceil(pixels));
            if (sprite.Deformation)
            {
                sprite.Deformation->Outline(
                    sprite.Transform,
                    extent,
                    [&](glm::ivec2 p) { return Alpha(image, start.x + p.x, start.y + p.y) >= 128; },
                    [&](glm::vec2 a, glm::vec2 b) { edges.push_back({a, b, owner}); });
                return;
            }
            for (int axis = 0; axis < 2; ++axis)
            {
                auto at    = [&](int x, int y) { return axis ? glm::ivec2(y, x) : glm::ivec2(x, y); };
                auto point = [&](int x, int y) {
                    auto t = glm::min(glm::vec2(at(x, y)) / pixels, glm::vec2(1));
                    auto p = glm::mix(glm::vec2(box), glm::vec2(box.z, box.w), t);
                    return glm::vec2(sprite.Transform * glm::vec4(p, 0, 1));
                };
                auto solid = [&](int x, int y) {
                    auto p = at(x, y);
                    return p.y >= 0 && p.x >= 0 && p.x < span.x && p.y < span.y &&
                           Alpha(image, start.x + p.x % extent.x, start.y + p.y % extent.y) >= 128;
                };
                for (int y = 0; y <= span[1 - axis]; ++y)
                {
                    int first = -1;
                    for (int x = 0; x <= span[axis]; ++x)
                    {
                        bool boundary = solid(x, y) != solid(x, y - 1);
                        if (boundary && first < 0)
                            first = x;
                        if (!boundary && first >= 0)
                        {
                            edges.push_back({point(first, y), point(x, y), owner});
                            first = -1;
                        }
                    }
                }
            }
        }

        std::vector<Edge> ShadowEdges(RenderView& view, bool& complete, std::unordered_map<uint64_t, int>& owners)
        {
            std::vector<Edge>                               edges;
            std::unordered_map<uint64_t, const ViewSprite*> sprites;
            for (const auto& source : view.Casters2D)
                if (source.Caster.Shape == ShadowShape2D::Outline)
                    sprites.emplace(source.Owner, nullptr);
            for (auto& sprite : view.Sprites)
                if (sprite.Part != SortPart::Tile)
                {
                    auto it = sprites.find(sprite.LayerOwner ? sprite.LayerOwner : sprite.EntityID);
                    if (it != sprites.end() && !it->second)
                        it->second = &sprite;
                }
            for (const auto& source : view.Casters2D)
            {
                const auto& caster = source.Caster;
                int         owner  = caster.SelfShadow ? 0 : int(owners.size() + 1);
                owners.emplace(source.Owner, owner);
                if (caster.Shape == ShadowShape2D::Colliders)
                {
                    for (const auto& [a, b] : source.ColliderEdges)
                        edges.push_back({a, b, owner});
                    continue;
                }
                auto                   pose   = source.Transform;
                auto                   points = &caster.Points;
                static const Polygon2D quad {{-.5f, -.5f}, {.5f, -.5f}, {.5f, .5f}, {-.5f, .5f}};
                if (caster.Shape == ShadowShape2D::Outline)
                {
                    auto it = sprites.find(source.Owner);
                    if (it == sprites.end() || !it->second)
                        continue;
                    const auto& sprite = *it->second;
                    if (sprite.TextureAsset.IsValid())
                    {
                        PicturePixels(view, sprite.TextureAsset, complete, [&](const TextureData& image) {
                            auto piece = [&](glm::vec4 box, glm::vec4 rect, glm::vec2 repeat) {
                                OutlinePiece(sprite, image, owner, edges, box, rect, repeat);
                            };
                            if (sprite.Layout)
                                SliceSprite(*sprite.Layout, sprite.UVRect, sprite.FlipX, sprite.FlipY, piece);
                            else
                            {
                                glm::vec2 corner(sprite.FlipX ? .5f : -.5f, sprite.FlipY ? .5f : -.5f);
                                piece(glm::vec4(corner, -corner), sprite.UVRect, glm::vec2(sprite.TilingFactor));
                            }
                            return true;
                        });
                        continue;
                    }
                    pose   = sprite.Transform;
                    points = &quad;
                }
                if (points->size() < 3)
                    continue;
                auto world    = [&](glm::vec2 p) { return glm::vec2(pose * glm::vec4(p, 0, 1)); };
                auto previous = world(points->back());
                for (auto point : *points)
                {
                    auto current = world(point);
                    if (previous != current)
                        edges.push_back({previous, current, owner});
                    previous = current;
                }
            }
            return edges;
        }

        // Bin directions rather than quantizing distance. The fragment intersects the actual
        // segment, so a moving light cannot snap from one shadow-map texel to another.
        void ShadowBins(Words& words, int k, const Bounds2D& box, const std::vector<Edge>& edges)
        {
            constexpr int              sectors = 64;
            std::array<Words, sectors> lists;
            glm::vec2                  centre(glm::intBitsToFloat(words[k + 2]), glm::intBitsToFloat(words[k + 3]));
            auto bin = [](glm::vec2 d) { return int(std::floor(std::atan2(d.y, d.x) * (64.f / 6.28318530718f))); };
            for (auto& edge : edges)
            {
                auto a = edge.A - centre, b = edge.B - centre;
                if (glm::any(glm::greaterThan(glm::min(edge.A, edge.B), glm::max(box.High, centre))) ||
                    glm::any(glm::lessThan(glm::max(edge.A, edge.B), glm::min(box.Low, centre))))
                    continue;
                int first = bin(a), last = bin(b);
                if (a.x * b.y < a.y * b.x)
                    std::swap(first, last);
                if (last < first)
                    last += sectors;
                int record = int(words.size());
                words.insert(words.end(), {Bits(a.x), Bits(a.y), Bits(b.x - a.x), Bits(b.y - a.y), edge.Owner});
                for (int i = first - 1; i <= last + 1; ++i)
                    lists[(i + sectors) % sectors].push_back(record);
            }
            int table     = int(words.size());
            words[k + 21] = table;
            words.resize(words.size() + lists.size());
            for (auto& list : lists)
            {
                words[table++] = int(words.size());
                words.push_back(int(list.size()));
                words.insert(words.end(), list.begin(), list.end());
            }
        }

        void Grid(Words& words, const std::vector<Source>& sources, const Bounds2D& bounds)
        {
            auto origin = bounds.Low;
            if (bounds.High.x < bounds.Low.x)
                origin = {0, 0};
            const auto scale = glm::vec2(Columns, Rows) / glm::max(bounds.High - origin, glm::vec2(.001f));
            auto       cell  = [&](glm::vec2 pt) {
                return glm::ivec2(glm::clamp((pt - origin) * scale, glm::vec2(0), glm::vec2(Columns - 1, Rows - 1)));
            };
            std::array<Words, Columns * Rows> lists;
            for (const auto& source : sources)
            {
                auto start = source.Global ? glm::ivec2(0) : cell(source.Box.Low);
                auto end   = source.Global ? glm::ivec2(Columns - 1, Rows - 1) : cell(source.Box.High);
                for (int y = start.y; y <= end.y; ++y)
                    for (int x = start.x; x <= end.x; ++x)
                        lists[y * Columns + x].push_back(source.Index);
            }
            // Warn without truncation when a cell exceeds a practical full-screen fill budget.
            static std::once_flag dense;
            if (Log::GetCoreLogger() &&
                std::any_of(lists.begin(), lists.end(), [](const Words& list) { return list.size() > 1024; }))
                std::call_once(dense, [] {
                    CORE_WARN("More than 1024 lights overlap a 2D cell. All are drawn, but this can slow the frame.");
                });
            int table = int(words.size());
            words[0]  = table;
            words[1]  = Bits(origin.x);
            words[2]  = Bits(origin.y);
            words[3]  = Bits(scale.x);
            words[4]  = Bits(scale.y);
            words.resize(words.size() + lists.size());
            for (const auto& list : lists)
            {
                words[table++] = int(words.size());
                words.push_back(int(list.size()));
                words.insert(words.end(), list.begin(), list.end());
            }
        }
    } // namespace

    template<class Segment>
    static void TileEdges(const TilemapComponent& map, const TileSet& set, Segment segment)
    {
        auto corners           = map;
        corners.CellSize       = {4, 4};
        const auto    vertices = corners.Outline({});
        // Work in quarter-cell coordinates until neighbouring faces have been joined.
        // A polygon may occupy only part of a face, so cancel overlapping intervals, not just whole edges.
        using Face = std::array<float, 4>;
        std::map<Face, std::vector<float>> faces;
        auto                               boundary = [&](glm::vec2 center, glm::vec2 a, glm::vec2 b) {
            for (size_t j = 0; j < vertices.size(); ++j)
            {
                auto u = vertices[j], v = vertices[(j + 1) % vertices.size()];
                if (u.x > v.x || (u.x == v.x && u.y > v.y))
                    std::swap(u, v);
                auto d      = v - u;
                auto onFace = [&](glm::vec2 p) {
                    return (p.x - u.x) * d.y == (p.y - u.y) * d.x && glm::dot(p - u, p - v) <= 0;
                };
                if (!onFace(a) || !onFace(b))
                    continue;
                auto& ends = faces[{center.x + u.x, center.y + u.y, center.x + v.x, center.y + v.y}];
                for (auto p : {a, b})
                    ends.push_back(glm::dot(p - u, d) / glm::dot(d, d));
                return;
            }
            segment((center + a) * .25f * map.CellSize, (center + b) * .25f * map.CellSize);
        };
        constexpr int side     = TileChunk::Side;
        for (const auto& [key, chunk] : map.Cells.Chunks())
            for (int i = 0; i < side * side; ++i)
            {
                const auto cell = chunk->Cells[i];
                if (!cell.ID)
                    continue;
                const auto& tile = set.Definition(cell.ID);
                if (tile.Shape == TileShape::None)
                    continue;
                glm::ivec2 p(key.first * side + i % side, key.second * side + i / side);
                if (tile.Shape == TileShape::Polygon)
                {
                    const auto points = TilePolygon(corners, {}, tile, cell);
                    for (size_t j = 0; j < points.size(); ++j)
                        boundary(corners.Center(p), points[j], points[(j + 1) % points.size()]);
                    continue;
                }
                auto occupied = [&](glm::ivec2 step) {
                    auto q = glm::tvec2<int64_t>(p) + glm::tvec2<int64_t>(step);
                    if (q.x < INT_MIN || q.x > INT_MAX || q.y < INT_MIN || q.y > INT_MAX)
                        return false;
                    const auto other = map.Cells.Get(glm::ivec2(q));
                    return other.ID && TileSolid(set.Definition(other.ID).Shape);
                };
                auto point = [&](glm::ivec2 v) { return map.Center(p) + glm::vec2(v) * .25f * map.CellSize; };
                TileBoundary(vertices,
                             cell,
                             tile.Shape == TileShape::OneWay,
                             map.Grid == TileGrid::Hexagonal,
                             occupied,
                             [&](glm::ivec2 a, glm::ivec2 b) {
                                 if (tile.Shape == TileShape::OneWay)
                                     segment(point(a), point(b));
                                 else
                                     boundary(corners.Center(p), glm::vec2(a), glm::vec2(b));
                             });
            }
        for (auto& [face, ends] : faces)
        {
            std::sort(ends.begin(), ends.end());
            const glm::vec2 u(face[0], face[1]), v(face[2], face[3]);
            auto            point = [&](float t) { return (u + (v - u) * t) * .25f * map.CellSize; };
            for (size_t i = 0; i < ends.size(); i += 2)
                if (ends[i] != ends[i + 1])
                    segment(point(ends[i]), point(ends[i + 1]));
        }
    }

    // Capture world XY segments with the rest of the view. No running physics world is needed.
    void CollectColliderEdges(Scene&                         scene,
                              const RenderView&              view,
                              ViewCaster2D&                  caster,
                              Entity                         entity,
                              AssetManager*                  assets,
                              const SpriteAsset*             displayed,
                              std::shared_ptr<SpriteFits2D>& fits)
    {
        const glm::vec2 origin(caster.Transform[3]), x(caster.Transform[0]), y(caster.Transform[1]);
        auto            segment = [&](glm::vec2 a, glm::vec2 b) {
            if (a != b && std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(b.x) && std::isfinite(b.y))
                caster.ColliderEdges.emplace_back(a, b);
        };
        if (assets && entity.HasComponent<TilemapComponent>() && !view.HidesPart(caster.Owner, SortPart::Tile))
        {
            const auto map = TilemapComponent::Resolved(scene, entity);
            if (map.Collision && map.Set.IsValid())
            {
                auto status = assets->Request<TileSet>(map.Set);
                if (status.IsReady())
                    TileEdges(map, *status.Asset, [&](glm::vec2 a, glm::vec2 b) {
                        segment(origin + x * a.x + y * a.y, origin + x * b.x + y * b.y);
                    });
                else if (status.Error)
                    assets->RecordLoadIssue(map.Set, TileSet::GetStaticType(), status.Error);
            }
        }
        ForColliders2D([&](auto* type) {
            using T = std::remove_pointer_t<decltype(type)>;
            if (!entity.HasComponent<T>())
                return;
            const auto& source = entity.GetComponent<T>();
            if (!source.Enabled)
                return;
            auto draw = [&](const T& shape) {
                const auto center = origin + x * shape.Offset.x + y * shape.Offset.y;
                auto       point  = [&](glm::vec2 v) { return center + x * v.x + y * v.y; };
                if constexpr (std::is_same_v<T, BoxCollider2DComponent>)
                {
                    auto h = shape.Size * .5f;
                    if (!(h.x > 0 && h.y > 0))
                        return;
                    auto a = point(-h), b = point({h.x, -h.y}), c = point(h), d = point({-h.x, h.y});
                    segment(a, b);
                    segment(b, c);
                    segment(c, d);
                    segment(d, a);
                }
                else if constexpr (std::is_same_v<T, CircleCollider2DComponent> ||
                                   std::is_same_v<T, CapsuleCollider2DComponent>)
                {
                    float height = 0;
                    if constexpr (std::is_same_v<T, CapsuleCollider2DComponent>)
                        height = shape.Height;
                    RoundShape2D round(x, y, shape.Radius, height);
                    if (round.Radius > 0)
                        round.Outline([&](glm::vec2 a, glm::vec2 b) { segment(center + a, center + b); });
                }
                else
                {
                    bool loop = true;
                    if constexpr (std::is_same_v<T, EdgeCollider2DComponent>)
                        loop = shape.Loop;
                    const auto& points = shape.Points;
                    for (size_t first = 0; first < points.size();)
                    {
                        size_t end = points.size();
                        if constexpr (std::is_same_v<T, PolygonCollider2DComponent>)
                            end = ContourEnd2D(points, first);
                        if (end - first >= (loop ? 3u : 2u))
                        {
                            for (size_t i = first + 1; i < end; ++i)
                                segment(point(points[i - 1]), point(points[i]));
                            if (loop)
                                segment(point(points[end - 1]), point(points[first]));
                        }
                        first = end + 1;
                    }
                }
            };
            if constexpr (std::is_same_v<T, BoxCollider2DComponent> || std::is_same_v<T, PolygonCollider2DComponent>)
            {
                if (source.PerFrame && entity.HasComponent<SpriteRendererComponent>())
                {
                    auto fitted = source;
                    if (!fits)
                        fits = CreateRef<SpriteFits2D>();
                    if (fits->Fit(entity, assets, fitted, displayed))
                        draw(fitted);
                    return;
                }
            }
            draw(source);
        });
    }

    void PreparePlaneLighting(RenderView& view, bool& complete, std::shared_ptr<PlaneLightingCache>& cache)
    {
        auto                              data  = CreateRef<Words>(5);
        auto&                             words = *data;
        std::unordered_map<uint64_t, int> owners;
        std::vector<Edge>                 edges;
        if (!view.Casters2D.empty() && std::any_of(view.Lights2D.begin(), view.Lights2D.end(), [](const auto& s) {
                return s.Light.ShadowStrength > 0;
            }))
            edges = ShadowEdges(view, complete, owners);
        std::map<std::tuple<int, int, int>, uint32_t> receivers;
        auto                                          receive = [&](SortingSubject subject, int flags) -> uint32_t {
            const int layer  = int(view.Sorting.Get(subject).Layer);
            auto      caster = owners.find(subject.ID);
            const int owner  = caster == owners.end() ? 0 : caster->second;
            auto [it, fresh] = receivers.try_emplace({flags, layer, owner}, uint32_t(receivers.size() + 1));
            if (it->second > SlotBudget)
            {
                ReportCapacity();
                return 0;
            }
            if (fresh)
                words.insert(words.end(), {flags, layer, owner, 0});
            return it->second;
        };
        for (auto& text : view.Texts)
            if (text.Style.Lighting != SpriteLighting::Material)
                text.PlaneSlot = receive({text.EntityID, SortPart::Text}, 0);
        for (auto& [id, particle] : view.ParticleReceivers)
            particle.Slot = receive({id, SortPart::Particle}, 0);
        for (auto& sprite : view.Sprites)
        {
            if (sprite.Lighting == SpriteLighting::Material || sprite.Facing.ShadowOnly)
                continue;
            if (sprite.LayerOwner)
                sprite.EntityID = sprite.LayerOwner;
            else if (sprite.SortingOrder && sprite.EntityID)
                view.Sorting.Objects.try_emplace(sprite.EntityID, view.Sorting.Default).first->second.Order =
                    sprite.SortingOrder;
            if (sprite.Material.IsValid() && !GetSpriteMaterialAsset(sprite.Material))
            {
                const auto* bindings = view.Assets->GetMaterialBindings(sprite.Material);
                if (bindings && !IsStandardShader(bindings->Shader))
                    continue;
            }
            // Bit 3 tells KansSurfaceFrame to derive the normal map axes from the posed triangle.
            int flags = sprite.Deformation && sprite.Maps[0].IsValid() ? 8 : 0;
            for (int i = 0; i < 3; ++i)
                if (sprite.Maps[i].IsValid())
                    flags |= 1 << i;
            // Standard's white emissive fallback represents a material tint. It must
            // never become the sprite's independent radiance during streaming.
            if ((flags & 4) && (!RequestPicture<TextureAsset>(view, sprite.Maps[2], complete) ||
                                !view.Assets->GetTexture(sprite.Maps[2])))
                flags &= ~4;
            sprite.PlaneSlot = receive({sprite.EntityID, sprite.Part}, flags);
        }
        // Glow is itself an additive sprite. Clearing its light slot would draw a white quad.
        auto drawsGlow = [&](const ViewLight2D& source) {
            return !view.UnlitSprites && source.Light.Glow > 0 && source.Light.Shape != LightShape2D::Global;
        };
        size_t glowCount = std::count_if(view.Lights2D.begin(), view.Lights2D.end(), drawsGlow);
        if (!glowCount && receivers.empty())
        {
            cache.reset();
            return;
        }
        size_t slot = receivers.size();
        words.resize(words.size() + 4 * (std::min)(glowCount, SlotBudget - (std::min)(slot, SlotBudget)));
        Bounds2D            bounds;
        std::vector<Source> sources;
        Cookies             cookies;
        const auto&         eye = view.Scene.sceneCamera;
        const auto          vp  = eye.camera.GetProjectionMatrix() * eye.viewMatrix;
        // Compare the actual shadow segments after animation, alpha sampling and
        // collider edits. Receiver slots have already been assigned in draw order.
        // Cookies read live textures and glow adds sorted geometry, so rebuild those.
        bool reuse = !edges.empty() && !glowCount &&
                     std::none_of(view.Lights2D.begin(), view.Lights2D.end(), [](const auto& source) {
                         return source.Light.Shape == LightShape2D::Sprite;
                     });
        if (reuse && cache && cache->Projection == vp && cache->Receivers == words && cache->Edges == edges &&
            std::equal(cache->Lights.begin(),
                       cache->Lights.end(),
                       view.Lights2D.begin(),
                       view.Lights2D.end(),
                       [](const auto& a, const auto& b) {
                           return a.Owner == b.Owner && a.Transform == b.Transform && a.Light == b.Light;
                       }))
        {
            view.PlaneData = cache->Data;
            return;
        }
        cache.reset();
        const auto receiverWords = words.size();
        for (const auto& source : view.Lights2D)
        {
            const auto&     light = source.Light;
            const auto&     pose  = source.Transform;
            const auto      shape = light.Shape;
            const glm::vec2 centre(pose[3]), axis(pose[0]);
            const auto      radius = light.Radius * glm::length(axis);
            if ((shape == LightShape2D::Point && (!(radius > 0) || !(light.Angle > 0))) ||
                (shape == LightShape2D::Polygon && light.Points.size() < 3) || unsigned(shape) > 3)
                continue;
            const size_t reserve = (Columns * Rows) * (sources.size() + 3);
            if (words.size() + reserve + 29 + light.Points.size() * 2 + light.Layers.size() +
                    light.ShadowLayers.size() + 2 >
                WordBudget)
            {
                if (Log::GetCoreLogger())
                    CORE_WARN("2D light {} skipped. No room for its shape and layer lists.", uint64_t(source.Owner));
                reuse = false;
                continue;
            }
            const int  k         = int(words.size());
            const auto colour    = light.Color * light.Strength;
            const auto direction = glm::length(axis) > 0 ? glm::normalize(axis) : glm::vec2(1, 0);
            auto       cosine = [](float angle) { return std::cos(glm::radians(std::clamp(angle, 0.f, 360.f) * .5f)); };
            words.insert(words.end(),
                         {int(shape),
                          int(light.Multiply),
                          Bits(centre.x),
                          Bits(centre.y),
                          Bits(colour.r),
                          Bits(colour.g),
                          Bits(colour.b),
                          Bits(light.Height),
                          Bits(radius),
                          Bits(light.InnerRadius * glm::length(axis)),
                          Bits(direction.x),
                          Bits(direction.y),
                          Bits(cosine(light.Angle)),
                          Bits(cosine(light.InnerAngle)),
                          Bits(light.Falloff)});
            words.resize(k + 29);
            Bounds2D box;
            if (shape == LightShape2D::Polygon)
            {
                words[k + 15] = int(words.size());
                words[k + 16] = int(light.Points.size());
                for (auto point : light.Points)
                {
                    glm::vec2 p(pose * glm::vec4(point, 0, 1));
                    words.insert(words.end(), {Bits(p.x), Bits(p.y)});
                    box.Add(p);
                }
                box.Low -= light.Falloff;
                box.High += light.Falloff;
            }
            else if (shape == LightShape2D::Sprite)
            {
                if (!Cookie(view, source, words, k, box, complete, cookies, vp))
                {
                    words.resize(k);
                    continue;
                }
            }
            else if (shape == LightShape2D::Point)
            {
                box.Add(centre - radius);
                box.Add(centre + radius);
            }
            if (shape != LightShape2D::Global && Outside(vp, box))
            {
                words.resize(k);
                continue;
            }
            words[k + 17] = Layers(words, light.Layers);
            words[k + 18] = Layers(words, light.ShadowLayers);
            if (!edges.empty() && light.ShadowStrength > 0 && shape != LightShape2D::Global)
            {
                words[k + 19] = Bits(std::clamp(light.ShadowStrength, 0.f, 1.f));
                words[k + 20] = Bits(light.Softness);
                ShadowBins(words, k, box, edges);
            }
            if (words.size() + reserve > WordBudget)
            {
                if (shape == LightShape2D::Sprite && words[k + 15] >= k)
                    for (auto it = cookies.begin(); it != cookies.end(); ++it)
                        if (it->second == words[k + 15])
                        {
                            cookies.erase(it);
                            break;
                        }
                words.resize(k);
                reuse = false;
                if (Log::GetCoreLogger())
                    CORE_WARN("2D light {} skipped. Its picture or shadow edges exceed the light buffer.",
                              uint64_t(source.Owner));
                continue;
            }
            if (drawsGlow(source) && slot >= SlotBudget)
                ReportCapacity();
            if (drawsGlow(source) && slot < SlotBudget)
            {
                view.HasPlaneGlow       = true;
                words[k + 22]           = Bits(light.Glow);
                words[5 + slot * 4 + 1] = int(light.GlowLayer);
                words[5 + slot * 4 + 3] = k;
                ViewSprite air;
                air.Color = glm::vec4(1);
                air.Transform =
                    glm::scale(glm::translate(glm::mat4(1), glm::vec3((box.Low + box.High) * .5f, pose[3].z)),
                               glm::vec3(box.High - box.Low, 1));
                air.PlaneSlot   = uint32_t(++slot);
                air.Lighting    = SpriteLighting::Plane;
                air.Glow        = true;
                air.PixelSnap   = false;
                air.CastShadows = false;
                // Glow is a separate sorting subject, including when the lamp has its own visible sprite.
                uint64_t key = ~uint64_t(source.Owner);
                while (!key || view.Sorting.Objects.contains(key) || view.Sorting.Components.contains(key))
                    --key;
                air.EntityID = key;
                auto& order  = view.Sorting.Objects[key];
                order.Layer  = light.GlowLayer;
                order.Order  = INT_MAX;
                view.Sprites.push_back(air);
            }
            if (shape != LightShape2D::Global)
            {
                bounds.Add(box.Low);
                bounds.Add(box.High);
            }
            sources.push_back({box, k, shape == LightShape2D::Global});
        }
        if (slot)
        {
            std::vector<int32_t> receiverData;
            if (reuse)
                receiverData.assign(words.begin(), words.begin() + receiverWords);
            Grid(words, sources, bounds);
            if (reuse)
            {
                auto next        = std::make_shared<PlaneLightingCache>();
                next->Projection = vp;
                next->Edges      = std::move(edges);
                next->Lights     = view.Lights2D;
                next->Receivers  = std::move(receiverData);
                next->Data       = data;
                cache            = std::move(next);
            }
            view.PlaneData = std::move(data);
        }
    }
} // namespace Kans
