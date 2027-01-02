namespace
{
    struct TileSource
    {
        AssetDocument& Document;
        Ref<TileSet>   Draft;
        std::string &  Error, &Key, &Value;
        void           Load(const std::filesystem::path& path)
        {
            auto file = ReadProductFile(path, 64 * 1024 * 1024);
            if (auto failure = std::get_if<AssetError>(&file))
            {
                Error = failure->Message;
                return;
            }
            auto&       data = std::get<std::vector<std::byte>>(file);
            std::string text(reinterpret_cast<const char*>(data.data()), data.size());
            Draft = TileSet::Decode(text);
            Document.Reset(text, Draft->Encode());
            Error.clear();
        }
        void Draw(PropertiesPanel& ui, AssetID set, TileBrush& brush, TileGrid grid)
        {
            auto path = ui.AssetSource(set);
            if (path.empty())
                return;
            try
            {
                if (ImGui::Button("Reload from disk") && ui.ReloadTiles)
                    ui.ReloadTiles(path);
                if (Document.Current.empty())
                    Load(path);
                else
                    Draft = TileSet::Decode(Document.Current);
                if (Draft)
                {
                    auto& tiles = *Draft;
                    if (PropertyGrid::BeginGroup("Tile set"))
                    {
                        if (PropertyGrid::Checkbox("Use sprite", tiles.Sprite))
                            tiles.Picture = {};
                        ui.AssetPicker("Picture", tiles.Sprite ? AssetType::Sprite : AssetType::Texture, tiles.Picture);
                        auto pair = [](const char* name, glm::uvec2& v, int lower) {
                            if (PropertyGrid::Row(name))
                            {
                                ImGui::PushID(name);
                                glm::ivec2 value(v);
                                if (ImGui::InputInt2("##pixels", &value.x) && value.x >= lower && value.y >= lower)
                                    v = value;
                                ImGui::PopID();
                            }
                        };
                        pair("Tile pixels", tiles.Size, 1);
                        pair("Spacing", tiles.Gap, 0);
                        pair("Margin", tiles.Margin, 0);
                        PropertyGrid::EndGroup();
                    }
                    auto id = brush.Stamp.front().second.ID;
                    if (id && PropertyGrid::BeginGroup("Selected tile"))
                    {
                        TileDefinition t     = tiles.Definition(id);
                        bool           edit  = false;
                        int            shape = int(t.Shape),
                                       rule = grid == TileGrid::Hexagonal && t.Rule != TileRule::None ? 1 : int(t.Rule);
                        if (PropertyGrid::Row("Collision") &&
                            ImGui::Combo("##shape", &shape, "None\0Full\0Outline\0Polygon\0One way\0"))
                        {
                            t.Shape = TileShape(shape);
                            edit    = true;
                            if (t.Shape == TileShape::Polygon && t.Polygon.empty())
                                t.Polygon = {{-.5f, -.5f}, {.5f, -.5f}, {.5f, .5f}};
                        }
                        if (t.Shape == TileShape::Polygon)
                        {
                            for (size_t i = 0; i < t.Polygon.size(); ++i)
                            {
                                ImGui::PushID(int(i));
                                if (PropertyGrid::Row(("Vertex " + std::to_string(i + 1)).c_str()))
                                    edit |= ImGui::DragFloat2("##point", &t.Polygon[i].x, .01f);
                                ImGui::PopID();
                            }
                            if (PropertyGrid::Row("Vertices"))
                            {
                                if (ImGui::Button("Add"))
                                {
                                    t.Polygon.push_back({-.5f, .5f});
                                    edit = true;
                                }
                                ImGui::SameLine();
                                if (ImGui::Button("Remove") && t.Polygon.size() > 3)
                                {
                                    t.Polygon.pop_back();
                                    edit = true;
                                }
                            }
                        }
                        if (PropertyGrid::Row("Weight"))
                            edit |= ImGui::DragFloat("##weight", &t.Weight, .05f, 0, FLT_MAX);
                        if (PropertyGrid::Row("Neighbours") &&
                            ImGui::Combo("##rules",
                                         &rule,
                                         grid == TileGrid::Hexagonal ? "Off\0Six sides (64)\0" :
                                                                       "Off\0Sides (16)\0Sides and corners (47)\0"))
                        {
                            t.Rule    = TileRule(rule);
                            t.Layout  = TileLayout::Numeric;
                            t.Columns = grid != TileGrid::Hexagonal && rule == 1 ? 4 : 8;
                            edit      = true;
                        }
                        if (t.Rule != TileRule::None)
                        {
                            if (grid != TileGrid::Hexagonal && PropertyGrid::Row("Layout"))
                            {
                                int preset = t.Layout != TileLayout::Numeric;
                                if (ImGui::Combo("##layout",
                                                 &preset,
                                                 t.Rule == TileRule::Sides ? "Mask order\0Terrain 4 x 4\0" :
                                                                             "Mask order\0Blob 8 x 6\0"))
                                {
                                    t.Layout  = !preset                   ? TileLayout::Numeric :
                                                t.Rule == TileRule::Sides ? TileLayout::Terrain :
                                                                            TileLayout::Blob;
                                    t.Columns = t.Rule == TileRule::Sides ? 4 : 8;
                                    edit      = true;
                                }
                            }
                            int columns = int(t.Columns);
                            if (PropertyGrid::Row("Columns") && ImGui::InputInt("##columns", &columns) && columns > 0)
                            {
                                t.Columns = unsigned(columns);
                                edit      = true;
                            }
                        }
                        edit |= PropertyGrid::InputText("Ground", t.Ground);
                        if (PropertyGrid::Row("Frames per second"))
                            edit |= ImGui::DragFloat("##fps", &t.FPS, .1f, .01f, FLT_MAX);
                        if (PropertyGrid::Row("Animation"))
                        {
                            if (ImGui::Button("Use selection"))
                            {
                                t.Frames.clear();
                                for (auto& part : brush.Stamp)
                                    t.Frames.push_back(part.second.ID);
                                edit = true;
                            }
                            ImGui::SameLine();
                            if (ImGui::Button("Clear"))
                            {
                                t.Frames.clear();
                                edit = true;
                            }
                        }
                        for (auto& [name, value] : t.Values)
                            edit |= PropertyGrid::InputText(name.c_str(), value);
                        PropertyGrid::InputText("New name", Key);
                        PropertyGrid::InputText("Value", Value);
                        if (PropertyGrid::Row("Custom data") && ImGui::Button("Add value") && !Key.empty())
                        {
                            t.Values[Key] = Value;
                            Key.clear();
                            Value.clear();
                            edit = true;
                        }
                        PropertyGrid::EndGroup();
                        if (edit)
                            tiles.Tiles[id] = std::move(t);
                    }
                    auto text = tiles.Encode();
                    if (text != Document.Current)
                    {
                        TileSet::Decode(text);
                        Document.Commit(text);
                        Document.UserEdited = true;
                        Error.clear();
                    }
                    if (ImGui::Button(Document.Dirty() ? "Save tile set *" : "Save tile set"))
                    {
                        if (auto error = Document.Save(path, text))
                            Error = error->Message;
                        else
                        {
                            Error.clear();
                            if (auto& request = AssetChoiceImport::Get().Import)
                                request(path);
                        }
                    }
                }
            }
            catch (const std::exception& e)
            {
                Error = e.what();
            }
            if (!Error.empty())
                ImGui::TextWrapped("%s", Error.c_str());
        }
    };
    void DrawTilemap(Entity e, ComponentUI& ui)
    {
        const auto& current = e.GetComponent<TilemapComponent>();
        if (!current.InvalidSource.empty())
        {
            ImGui::TextWrapped("Cannot load tilemap. %s", current.Error.c_str());
            return;
        }
        auto  m       = current;
        auto* scene   = ui.GetScene();
        auto  parent  = scene ? scene->GetParent(e) : Entity {};
        bool  inherit = parent && parent.HasComponent<TilemapComponent>();
        if (inherit)
            m = TilemapComponent::Resolved(*scene, e);
        auto& palette = CurrentPalette();
        auto& brush   = palette.Brush;
        if (PropertyGrid::BeginGroup("Tilemap"))
        {
            bool edit = ui.AssetPicker("Tile set", AssetType::TileSet, m.Set);
            edit |= ui.AssetPicker("Material", AssetType::Material, m.Material);
            const char* modes[] = {"Material", "2D", "Both"};
            int mode = int(m.Lighting);
            if (PropertyGrid::Combo("Lighting", modes, 3, mode))
            {
                m.Lighting = SpriteLighting(mode);
                edit = true;
            }
            const glm::vec4 white(1);
            edit |= PropertyGrid::Color4("Color", m.Color, &white);
            if (inherit)
                ImGui::TextDisabled("Grid from parent");
            ImGui::BeginDisabled(inherit);
            int grid = int(m.Grid);
            if (PropertyGrid::Row("Grid") && ImGui::Combo("##grid", &grid, "Square\0Isometric\0Hexagonal\0"))
            {
                m.Grid = TileGrid(grid);
                edit   = true;
            }
            if (PropertyGrid::Row("Cell size"))
                edit |= ImGui::DragFloat2(
                    "##cell", &m.CellSize.x, .01f, .0001f, FLT_MAX, "%.3f", ImGuiSliderFlags_AlwaysClamp);
            ImGui::EndDisabled();
            edit |= PropertyGrid::Checkbox("Collision", m.Collision);
            PropertyGrid::EndGroup();
            if (edit)
            {
                auto save = m;
                if (inherit)
                {
                    save.Grid     = current.Grid;
                    save.CellSize = current.CellSize;
                }
                e.SetComponent(save);
            }
        }
        if (!m.Set.IsValid() || !ui.GetAssets())
            return;
        auto set = ui.GetAssets()->Request<TileSet>(m.Set).Asset;
        if (!set)
        {
            palette.Painting = palette.Dragging = false;
            return;
        }
        if (ImGui::CollapsingHeader("Tile palette", ImGuiTreeNodeFlags_DefaultOpen))
        {
            if (ImGui::Button(palette.Active(e) ? "Stop painting" : "Paint in 2D"))
            {
                palette.Dragging = false;
                palette.Before   = {};
                palette.Painting = !palette.Active(e);
                palette.Owner    = e.GetUUID();
                brush.Selection.reset();
            }
            int tool = int(brush.Tool);
            if (ImGui::Combo(
                    "##tool", &tool, "Brush\0Rectangle\0Line\0Fill\0Eraser\0Pick\0Select\0Move selection\0Random\0"))
                brush.Tool = TileTool(tool);
            if (brush.Tool == TileTool::Move && !brush.Selected(m.Cells))
                ImGui::TextDisabled("Select cells on this layer first.");
            ImGui::TextDisabled("Shift selects a block. Alt+1 to Alt+9 change tools.");
            for (int i = 0; i < 3; ++i)
            {
                if (i)
                    ImGui::SameLine();
                if (ImGui::Button(i == 0 ? "Flip X" : i == 1 ? "Flip Y" : "Rotate"))
                    for (auto& part : brush.Stamp)
                    {
                        auto& flags = part.second.Flags;
                        bool  axial =
                            m.Grid == TileGrid::Hexagonal && set->Definition(part.second.ID).Rule != TileRule::None;
                        flags = i == 2 ? uint8_t(axial ? ((flags + 8) & 11) : ((flags + 4) & 15)) :
                                         uint8_t(flags ^ (1 << i));
                    }
            }
            AssetID    picture = set->Picture;
            glm::uvec4 region {};
            if (set->Sprite && picture.IsValid())
            {
                auto sprite = ui.GetAssets()->Request<SpriteAsset>(picture).Asset;
                picture     = sprite ? sprite->Texture : AssetID {};
                if (sprite)
                    region = sprite->Region.Rect;
            }
            if (auto image = picture.IsValid() ? ui.TexturePreview(picture) : nullptr)
            {
                glm::uvec2 pixels(image->GetWidth(), image->GetHeight());
                if (!set->Sprite)
                    region = {0, 0, pixels.x, pixels.y};
                auto  dimensions = set->Dimensions({region.z, region.w});
                float scale      = ImGui::GetContentRegionAvail().x / float(region.z);
                auto  start      = ImGui::GetCursorScreenPos();
                auto  uv = [&](unsigned x, unsigned y) { return ImVec2(float(x) / pixels.x, 1 - float(y) / pixels.y); };
                ImGui::Image(ImTextureID(image->GetImGuiTextureID()),
                             {scale * region.z, scale * region.w},
                             uv(region.x, region.y),
                             uv(region.x + region.z, region.y + region.w));
                if (ImGui::IsItemClicked())
                {
                    auto      mouse  = ImGui::GetMousePos();
                    glm::vec2 q      = glm::vec2(mouse.x - start.x, mouse.y - start.y) / scale - glm::vec2(set->Margin);
                    auto      stride = set->Size + set->Gap;
                    auto      offset = glm::uvec2(glm::abs(q));
                    auto      cell   = offset / stride;
                    if (q.x >= 0 && q.y >= 0 && cell.x < dimensions.x && cell.y < dimensions.y &&
                        glm::all(glm::lessThan(offset % stride, set->Size)))
                    {
                        auto anchor = ImGui::GetIO().KeyShift ? TileSet::Position(brush.Stamp.front().second.ID) : cell;
                        if (anchor.x >= dimensions.x || anchor.y >= dimensions.y)
                            anchor = cell;
                        if (anchor.x > cell.x)
                            std::swap(anchor.x, cell.x);
                        if (anchor.y > cell.y)
                            std::swap(anchor.y, cell.y);
                        brush.Stamp.clear();
                        for (auto y = anchor.y; y <= cell.y; ++y)
                            for (auto x = anchor.x; x <= cell.x; ++x)
                                brush.Stamp.push_back(
                                    {{int(x - anchor.x), -int(y - anchor.y)}, {TileSet::Index(x, y), 0}});
                    }
                }
                for (auto& part : brush.Stamp)
                    if (part.second.ID)
                    {
                        auto p =
                            glm::vec2(set->Margin + TileSet::Position(part.second.ID) * (set->Size + set->Gap)) * scale;
                        ImVec2 a(start.x + p.x, start.y + p.y);
                        ImGui::GetWindowDrawList()->AddRect(a,
                                                            {a.x + scale * set->Size.x, a.y + scale * set->Size.y},
                                                            IM_COL32(255, 205, 58, 255),
                                                            0,
                                                            0,
                                                            2.f);
                    }
            }
            if (ImGui::TreeNode("Edit tile set"))
            {
                if (auto* panel = dynamic_cast<PropertiesPanel*>(&ui))
                    panel->DrawTileSource(m.Set, brush, m.Grid);
                ImGui::TreePop();
            }
        }
    }
} // namespace

void PropertiesPanel::DrawTileSource(AssetID set, TileBrush& brush, TileGrid grid)
{
    auto path = AssetSource(set);
    if (!TileDocuments || path.empty())
        return;
    if (TileFile != path)
    {
        TileFile = path;
        TileError.clear();
        TileKeyInput.clear();
        TileValue.clear();
    }
    auto*      doc = TileDocuments->WorkingCopy(path, true);
    TileSource source {*doc, {}, TileError, TileKeyInput, TileValue};
    source.Draw(*this, set, brush, grid);
}
