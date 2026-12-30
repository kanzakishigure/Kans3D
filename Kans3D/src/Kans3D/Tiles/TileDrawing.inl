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
        const auto& camera = view->Scene.sceneCamera;
        auto        clip   = camera.camera.GetProjectionMatrix() * camera.viewMatrix * world;
        auto        column = [](glm::vec4 v) { return glm::vec3(v.x, v.y, v.w); };
        glm::mat3   plane(column(clip[0]), column(clip[1]), column(clip[3]));
        if (glm::determinant(plane) != 0)
        {
            auto inverse = glm::inverse(plane);
            low          = glm::ivec2(INT_MAX);
            high         = glm::ivec2(INT_MIN);
            for (int i = 0; i < 4; ++i)
            {
                auto q = inverse * glm::vec3(i & 1 ? 1 : -1, i & 2 ? 1 : -1, 1);
                if (!(q.z > 0))
                {
                    low  = glm::ivec2(INT_MIN);
                    high = glm::ivec2(INT_MAX);
                    break;
                }
                auto p = map.Locate(glm::vec2(q) / q.z);
                for (int axis = 0; axis < 2; ++axis)
                {
                    if (p[axis] < INT_MIN + 3 || p[axis] > INT_MAX - 3)
                        continue;
                    if (p[axis] - 3 < low[axis])
                        low[axis] = p[axis] - 3;
                    if (p[axis] + 3 > high[axis])
                        high[axis] = p[axis] + 3;
                }
            }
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
    for (const auto& [key, block] : map.Cells.Chunks())
    {
        glm::ivec2 base(key.first * side, key.second * side);
        if (base.x > high.x || base.y > high.y || base.x + (side - 1) < low.x || base.y + (side - 1) < low.y)
            continue;
        for (int i = 0; i < side * side; ++i)
        {
            auto cell = block->Cells[i];
            if (!cell.ID)
                continue;
            auto p = base + glm::ivec2(i % side, i / side);
            if (p.x < low.x || p.y < low.y || p.x > high.x || p.y > high.y)
                continue;
            auto id     = set->Cached(map, p, cell, *variants);
            draw.UVRect = set->UV(id, region, pixels, data.Filter == TextureFilter::Nearest);
            if (draw.UVRect == glm::vec4(0))
                continue;
            if (map.Grid == TileGrid::Hexagonal && set->Definition(cell.ID).Rule != TileRule::None)
                cell.Flags = uint8_t(cell.Flags & 11);
            draw.FlipX     = cell.Flags & 1;
            draw.FlipY     = cell.Flags & 2;
            auto transform = glm::scale(glm::translate(world, glm::vec3(map.Center(p), 0)), glm::vec3(map.CellSize, 1));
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
