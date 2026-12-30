case uint32_t(Scripting::ComponentType::TilemapComponent): {
    using Native = TilemapComponent;
    if (!e.HasComponent<Native>())
        return false;
    auto& map = e.GetComponent<Native>();
    struct Request
    {
        int      X, Y, U, V;
        uint32_t ID, Flags;
        float    Position[3];
    };
    switch (field)
    {
        RENDER_FIELD(1, Set);
        RENDER_FIELD(2, Color);
        RENDER_FIELD(3, Material);
        RENDER_FIELD(9, Lighting);
    }
    if (field < 4 || field > 8)
        return false;
    glm::ivec2 p;
    std::memcpy(&p, data, 2 * sizeof(int));
    auto& arg = *static_cast<Request*>(data);
    if (field == 4)
    {
        auto cell = map.Cells.Get(p);
        arg.ID    = cell.ID;
        arg.Flags = cell.Flags;
    }
    else if (field == 5 && write)
    {
        e.PatchComponent<Native>(
            [&](auto& target) { target.Cells.Fill(p, {arg.U, arg.V}, {arg.ID, uint8_t(arg.Flags & 15)}); });
    }
    else if (field == 6)
    {
        auto world = scene.GetWorldTransform(e) * glm::vec4(Native::Resolved(scene,e).Center(p), 0, 1);
        for (int i = 0; i < 3; ++i)
            arg.Position[i] = world[i];
    }
    else if (field == 7)
    {
        auto world = scene.GetWorldTransform(e);
        if (!glm::determinant(world))
            return false;
        auto local = glm::inverse(world) * glm::vec4(arg.Position[0], arg.Position[1], arg.Position[2], 1);
        auto cell  = Native::Resolved(scene,e).Locate(glm::vec2(local));
        arg.X      = cell.x;
        arg.Y      = cell.y;
    }
    else if (field == 8)
    {
        struct Lookup
        {
            int         X, Y;
            const char* Name;
            const char* Text;
        };
        auto& query = *static_cast<Lookup*>(data);
        query.Text  = nullptr;
        if (auto* assets = scene.GetAssetManager(); assets && map.Set.IsValid() && query.Name)
        {
            auto tiles = assets->Request<TileSet>(map.Set).Asset;
            if (tiles)
            {
                const auto& values = tiles->Definition(map.Cells.Get(p).ID).Values;
                auto        it     = values.find(query.Name);
                if (it != values.end())
                {
                    static thread_local std::string result;
                    result     = it->second;
                    query.Text = result.c_str();
                }
            }
        }
    }
    else
        return false;
    return true;
}
