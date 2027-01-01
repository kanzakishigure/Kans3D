// Included in RenderWorld.cpp, in namespace Kans.
static void
CollectTiles(Scene& scene, Entity entity, AssetManager& assets, const RenderView* view, std::vector<ViewSprite>& output)
{
    const auto& source = entity.GetComponent<TilemapComponent>();
    if (!source.Set.IsValid() || source.Cells.Chunks().empty())
        return;
    auto& variants = source.Cells.Variants;
    if (!variants)
        variants = std::make_shared<TileVariants>();
    const auto map = TilemapComponent::Resolved(scene, entity);
    auto       set = assets.Request<TileSet>(map.Set).Asset;
    if (!set || !set->Picture.IsValid())
        return;
    ViewSprite draw {};
    AssetID    picture = set->Picture;
    glm::uvec4 region {};
    if (set->Sprite)
    {
        auto sprite = assets.Request<SpriteAsset>(picture).Asset;
        if (!sprite)
            return;
        draw.Maps = sprite->Maps;
        region    = sprite->Region.Rect;
        picture   = sprite->Texture;
    }
    auto texture = assets.Request<TextureAsset>(picture).Asset;
    if (!texture)
        return;
    const auto& data = texture->Ranges() ? texture->Ranges()->Layout.Metadata : texture->Resident();
    glm::uvec2  pixels(data.Width, data.Height);
    if (variants->Source.lock() != set || variants->Grid != map.Grid || variants->Owner != map.Cells.Identity())
    {
        variants->Values.clear();
        variants->Source = set;
        variants->Grid   = map.Grid;
        variants->Owner  = map.Cells.Identity();
    }
    if (!set->Sprite)
        region = {0, 0, pixels.x, pixels.y};
    auto       world = scene.GetWorldTransform(entity);
    glm::ivec2 low(INT_MIN), high(INT_MAX);
    if (view)
    {
        // Intersect the twelve finite frustum edges with local z = 0. Rays
        // through the viewport corners alone miss planes crossing the horizon.
        const auto& camera = view->Scene.sceneCamera;
        // Only the XY axes define the map, even when its Z scale is zero.
        glm::dmat4 plane(world);
        plane[2] = glm::dvec4(glm::cross(glm::dvec3(plane[0]), glm::dvec3(plane[1])), 0);
        const auto clip = glm::dmat4(camera.camera.GetProjectionMatrix()) * glm::dmat4(camera.viewMatrix) * plane;
        if (glm::determinant(clip) != 0)
        {
            // Square cells extend half a cell from the rounded centre. Keep
            // one neighbour for boundary ties. Custom materials may displace vertices.
            const int padding = map.Grid == TileGrid::Square && !map.Material.IsValid() &&
                                        view->DebugMode != SceneViewMode::PathTraced ?
                                    1 :
                                    3;
            low  = glm::ivec2(INT_MAX);
            high = glm::ivec2(INT_MIN);
            auto include = [&](glm::dvec3 point) {
                const auto cell = glm::clamp(map.Locate(glm::vec2(point)), INT_MIN + padding, INT_MAX - padding);
                low             = glm::min(low, cell - padding);
                high            = glm::max(high, cell + padding);
            };
            const auto inverse = glm::inverse(clip);
            glm::dvec3 corners[8];
            for (int i = 0; i < 8; ++i)
            {
                const auto q = inverse * glm::dvec4(i & 1 ? 1 : -1, i & 2 ? 1 : -1, i & 4 ? 1 : -1, 1);
                const auto a = glm::dvec3(q) / q.w;
                corners[i]   = a;
                if (a.z == 0)
                    include(a);
                for (int bit : {1, 2, 4})
                {
                    if (!(i & bit))
                        continue;
                    const auto& b = corners[i ^ bit];
                    if ((a.z < 0 && b.z > 0) || (a.z > 0 && b.z < 0))
                        include(glm::mix(a, b, a.z / (a.z - b.z)));
                }
            }
            if (low.x > high.x)
                return;
        }
    }
    draw.Part       = SortPart::Tile;
    draw.Lighting   = map.Lighting;
    draw.Color      = map.Color;
    draw.Material   = map.Material;
    draw.LayerOwner = draw.EntityID = entity.GetUUID();
    draw.SortingOrder = map.SortingOrder ? map.SortingOrder : entity.GetComponent<TransformComponent>().SortingOrder;
    draw.TextureAsset               = picture;
    draw.PixelSnap                  = false;
    constexpr int side              = TileChunk::Side;
    const auto&   chunks            = map.Cells.Chunks();
    const auto    first = TileCells::Key(low), last = TileCells::Key(high);
    // Blocks are ordered by column, then row. Jump over empty columns and
    // off-screen rows, retaining the original submission order within a block.
    struct Region
    {
        const TileChunk* Block;
        glm::ivec2       Base, Begin, End;
    };
    std::vector<Region> regions;
    size_t              cells = 0;
    for (auto it = chunks.lower_bound(first); it != chunks.end() && it->first.first <= last.first;)
    {
        const auto column = it->first.first;
        if (it->first.second < first.second)
            it = chunks.lower_bound({column, first.second});
        while (it != chunks.end() && it->first.first == column && it->first.second <= last.second)
        {
            const glm::ivec2 base(column * side, it->first.second * side);
            const auto       begin = glm::max(low, base) - base;
            const auto       end   = glm::min(high, base + (side - 1)) - base + 1;
            const auto       span  = end - begin;
            cells += (std::min)(it->second->Count, unsigned(span.x * span.y));
            regions.push_back({it->second.get(), base, begin, end});
            ++it;
        }
        if (it != chunks.end() && it->first.first == column)
            it = chunks.upper_bound({column, INT_MAX});
    }
    if (output.size() + cells > output.capacity())
        output.reserve((std::max)(output.size() + cells, output.capacity() + output.capacity() / 2));
    uint32_t previousID = 0;
    draw.UVRect         = glm::vec4(0);
    for (const auto& regionCells : regions)
    {
        for (int y = regionCells.Begin.y; y < regionCells.End.y; ++y)
            for (int x = regionCells.Begin.x; x < regionCells.End.x; ++x)
            {
                auto cell = regionCells.Block->Cells[y * side + x];
                if (!cell.ID)
                    continue;
                const auto p  = regionCells.Base + glm::ivec2(x, y);
                auto       id = set->Cached(map, p, cell, *variants);
                if (id != previousID)
                {
                    draw.UVRect = set->UV(id, region, pixels, data.Filter == TextureFilter::Nearest);
                    previousID  = id;
                }
                if (draw.UVRect == glm::vec4(0))
                    continue;
                if (map.Grid == TileGrid::Hexagonal && set->Definition(cell.ID).Rule != TileRule::None)
                    cell.Flags = uint8_t(cell.Flags & 11);
                draw.FlipX = cell.Flags & 1;
                draw.FlipY = cell.Flags & 2;
                auto transform =
                    glm::scale(glm::translate(world, glm::vec3(map.Center(p), 0)), glm::vec3(map.CellSize, 1));
                for (unsigned turn = 0; turn < ((cell.Flags >> 2) & 3); ++turn)
                {
                    auto x       = transform[0];
                    transform[0] = transform[1];
                    transform[1] = -x;
                }
                draw.Transform = transform;
                output.push_back(draw);
            }
    }
}
