// Called only by the editable planar viewport, before normal selection.
void ViewportPanel::DrawTiles(Entity selected)
{
    auto& palette = CurrentPalette();
    auto& brush   = palette.Brush;
    auto  map     = TilemapComponent::Resolved(*m_Scene, selected);
    auto* assets  = m_Scene->GetAssetManager();
    auto  tiles   = assets && map.Set.IsValid() ? assets->Request<TileSet>(map.Set).Asset : nullptr;
    if (!tiles || (!palette.Dragging && ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
    {
        palette.Painting = palette.Dragging = false;
        palette.Before                      = {};
        return;
    }
    const auto& io    = ImGui::GetIO();
    auto        view  = GizmoView();
    auto        world = m_Scene->GetWorldTransform(selected);
    if (!glm::determinant(world))
        return;
    auto ray       = view.RayAt({io.MousePos.x, io.MousePos.y});
    auto inverse   = glm::inverse(world);
    auto origin    = inverse * glm::vec4(ray.Origin, 1);
    auto direction = inverse * glm::vec4(ray.Direction, 0);
    if (std::abs(direction.z) < 1e-8f)
        return;
    auto p    = map.Locate(glm::vec2(origin - direction * (origin.z / direction.z)));
    bool over = m_ImageHovered && !ImGui::IsAnyItemHovered() && m_Navigation == Navigation::None;
    if (over && !io.WantTextInput && io.KeyAlt && !palette.Dragging)
        for (int i = 0; i < 9; ++i)
            if (ImGui::IsKeyPressed(ImGuiKey(ImGuiKey_1 + i), false))
                brush.Tool = TileTool(i);
    if (brush.Tool == TileTool::Move && !brush.Selected(map.Cells) && !palette.Dragging)
        return;
    const bool stamp   = brush.Tool == TileTool::Brush || brush.Tool == TileTool::Random ||
                         brush.Tool == TileTool::Rectangle || brush.Tool == TileTool::Line ||
                         brush.Tool == TileTool::Fill;
    auto       picture = stamp ? tiles->Picture : AssetID {};
    glm::uvec4 region {};
    if (tiles->Sprite && picture.IsValid())
    {
        auto sprite = assets->Request<SpriteAsset>(picture).Asset;
        picture     = sprite ? sprite->Texture : AssetID {};
        if (sprite)
            region = sprite->Region.Rect;
    }
    // The preview may be a smaller streamed mip. Check the stamp against the source sheet.
    glm::uvec2 pixels {};
    if (picture.IsValid())
        if (auto texture = assets->Request<TextureAsset>(picture).Asset)
        {
            const auto& data = texture->Ranges() ? texture->Ranges()->Layout.Metadata : texture->Resident();
            pixels           = {data.Width, data.Height};
            if (!tiles->Sprite)
                region = {0, 0, pixels.x, pixels.y};
        }
    if (stamp && !palette.Dragging)
    {
        const auto size = tiles->Dimensions({region.z, region.w});
        for (const auto& part : brush.Stamp)
            if (part.second.ID && glm::any(glm::greaterThanEqual(TileSet::Position(part.second.ID), size)))
            {
                if (over)
                    ImGui::SetTooltip(picture.IsValid() && pixels.x ? "Choose a tile from this sheet." :
                                                                      "Tile picture unavailable.");
                return;
            }
    }
    if (over && !ImGui::IsAnyItemActive() && ImGui::IsMouseClicked(0))
    {
        palette.Start = palette.Last = p;
        palette.Before               = map.Cells;
        palette.Dragging             = true;
        ImGui::SetWindowFocus();
    }
    if (palette.Dragging)
    {
        bool cancel = ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsMouseClicked(1);
        bool done   = cancel || !ImGui::IsMouseDown(0);
        bool freehand =
            brush.Tool == TileTool::Brush || brush.Tool == TileTool::Random || brush.Tool == TileTool::Erase;
        if (over || done)
        {
            if (!over)
                p = palette.Last;
            if (cancel || !freehand || p != palette.Last || ImGui::IsMouseClicked(0))
                selected.PatchComponent<TilemapComponent>([&](auto& target) {
                    if (cancel || !freehand)
                        target.Cells = palette.Before;
                    if (!cancel && (freehand || done))
                    {
                        map.Cells = target.Cells;
                        brush.Stroke(map, *tiles, freehand ? palette.Last : palette.Start, p);
                        target.Cells = map.Cells;
                    }
                });
            palette.Last = p;
        }
        if (done)
        {
            palette.Dragging = false;
            palette.Before   = {};
        }
    }
    if (!over)
        return;
    auto draw   = ImGui::GetWindowDrawList();
    auto screen = [&](glm::vec2 pos) {
        auto v = view.ToScreen(glm::vec3(world * glm::vec4(pos, 0, 1))).value_or(view.Min);
        return ImVec2(v.x, v.y);
    };
    auto color   = brush.Tool == TileTool::Erase ? IM_COL32(255, 96, 80, 255) : IM_COL32(64, 202, 255, 255);
    auto outline = [&](glm::ivec2 at) {
        auto vertices = map.Outline(at);
        for (auto v : vertices)
            draw->PathLineTo(screen(v));
        draw->PathStroke(color, ImDrawFlags_Closed, 2.f);
    };
    if (brush.Tool == TileTool::Brush)
    {
        auto cache = m_Client->GetAssetCache();
        auto image = picture.IsValid() && cache ? cache->GetTexture(picture) : nullptr;
        for (const auto& part : brush.Stamp)
        {
            auto at = p + part.first;
            if (image && part.second.ID)
            {
                auto uv    = tiles->UV(tiles->Display(map, at, part.second), region, pixels);
                auto flags = part.second.Flags;
                if (map.Grid == TileGrid::Hexagonal && tiles->Definition(part.second.ID).Rule != TileRule::None)
                    flags &= 11;
                if (flags & 1)
                    std::swap(uv.x, uv.z);
                if (flags & 2)
                    std::swap(uv.y, uv.w);
                auto     center   = map.Center(at);
                auto     half     = map.CellSize * .5f;
                ImVec2   points[] = {screen(center - half),
                                     screen(center + glm::vec2(half.x, -half.y)),
                                     screen(center + half),
                                     screen(center + glm::vec2(-half.x, half.y))};
                unsigned turn     = (flags >> 2) & 3;
                draw->AddImageQuad(ImTextureID(image->GetImGuiTextureID()),
                                   points[turn],
                                   points[(turn + 1) % 4],
                                   points[(turn + 2) % 4],
                                   points[(turn + 3) % 4],
                                   {uv.x, uv.y},
                                   {uv.z, uv.y},
                                   {uv.z, uv.w},
                                   {uv.x, uv.w},
                                   IM_COL32(255, 255, 255, 155));
            }
            outline(at);
        }
    }
    else
        outline(p);
    if (brush.Tool == TileTool::Move ||
        (palette.Dragging && (brush.Tool == TileTool::Rectangle || brush.Tool == TileTool::Select)))
    {
        auto a = brush.Tool == TileTool::Move ? brush.Anchor : palette.Start;
        auto b = brush.Tool == TileTool::Move ? brush.End : p;
        if (brush.Tool == TileTool::Move && palette.Dragging)
        {
            a += p - palette.Start;
            b += p - palette.Start;
        }
        draw->AddQuad(screen(map.Center(a)),
                      screen(map.Center({a.x, b.y})),
                      screen(map.Center(b)),
                      screen(map.Center({b.x, a.y})),
                      color,
                      2);
    }
    if (palette.Dragging && brush.Tool == TileTool::Line)
        draw->AddLine(screen(map.Center(palette.Start)), screen(map.Center(p)), color, 2);
}
