// Included in PhysicsWorld2D::Impl. Retain the previous blocks until the next sync.
// Copy-on-write makes a changed block visible without scanning its cells every tick.
struct TileFixtures
{
    struct Piece
    {
        TileSpan                                  Span;
        std::vector<V>                            Points;
        bool                                      OneWay;
        std::vector<std::list<Fixture>::iterator> Shapes;

        bool Matches(const TileSpan& span, const std::vector<V>& points, bool oneWay) const
        {
            return Span.First == span.First && Span.Last == span.Last && Span.Solid == span.Solid &&
                   Span.Before == span.Before && Span.After == span.After && Span.Peak == span.Peak &&
                   Span.Across == span.Across && OneWay == oneWay && Points == points;
        }
    };
    std::shared_ptr<const TileChunk> Source;
    std::multimap<TileKey, Piece>    Pieces;
};
struct TileBody
{
    TilemapComponent   Map;
    Ref<const TileSet> Set;
    glm::mat2          Inverse {1};
    V                  Origin {};
    std::vector<V>     Vertices, Normals;
    bool               Full(glm::tvec2<int64_t> p) const
    {
        if (p.x < INT_MIN || p.x > INT_MAX || p.y < INT_MIN || p.y > INT_MAX)
            return false;
        auto tile = Map.Cells.Get(glm::ivec2(p));
        return tile.ID && Set->Definition(tile.ID).Shape == TileShape::Full;
    }
    V Local(const Fixture& fixture, V point) const
    {
        return Inverse * (Vec(b2Body_GetLocalPoint(fixture.Parent->Handle, B(point))) - Origin);
    }
    std::map<TileKey, TileFixtures> Blocks;
};
std::map<uint64_t, TileBody> TileBodies;

// A polygon end at a block seam can touch the moving body's leading
// corner. Use the contact normal to distinguish it from the floor there.
static bool ExposedTileFace(const Fixture& fixture, V point, V normal)
{
    if (!fixture.Tiles || !fixture.Tiles->Solid)
        return true;
    const auto& state = *fixture.Tiles->Solid;
    const auto& map   = state.Map;
    auto        cell  = *ContactTile(fixture, point);
    auto        local = Vec(b2Body_GetLocalVector(fixture.Parent->Handle, B(normal)));
    float       best  = -INFINITY;
    size_t      face  = 0;
    for (size_t i = 0; i < state.Normals.size(); ++i)
    {
        float alignment = glm::dot(local, state.Normals[i]);
        if (alignment > best)
        {
            best = alignment;
            face = i;
        }
    }
    auto step = TileNeighbour(map.Grid == TileGrid::Hexagonal, face);
    // The midpoint of a deep contact can lie well inside a merged rectangle.
    // Test the neighbour beyond the rectangle's face, not beyond the midpoint.
    for (int axis = 0; axis < 2; ++axis)
        if (step[axis])
            cell[axis] = step[axis] > 0 ? fixture.Tiles->Last[axis] : fixture.Tiles->First[axis];
    return !state.Full(glm::tvec2<int64_t>(cell) + glm::tvec2<int64_t>(step));
}
struct TileFace
{
    glm::ivec2 A, B, Cell;
    bool       Local, OneWay, Used = false;
};
// Work in quarter cells relative to the block. Matching vertices stay exact at negative coordinates.
template<class F>
void TileShapes(const TileBody&                         state,
                TileKey                                 key,
                const TileChunk&                        chunk,
                const std::multimap<TileKey, TileSpan>& supports,
                F                                       attach)
{
    const auto&   map  = state.Map;
    const auto&   set  = *state.Set;
    constexpr int side = TileChunk::Side;
    glm::ivec2    base(key.first * side, key.second * side);
    const bool    hex              = map.Grid == TileGrid::Hexagonal;
    auto          corners          = map;
    corners.CellSize               = {4, 4};
    auto                  vertices = corners.Outline({});
    std::vector<TileFace> faces;
    auto                  at = [&](glm::ivec2 p) {
        if (unsigned(p.x) < side && unsigned(p.y) < side)
            return chunk.Cells[p.y * side + p.x];
        auto q = glm::tvec2<int64_t>(base) + glm::tvec2<int64_t>(p);
        if (q.x < INT_MIN || q.x > INT_MAX || q.y < INT_MIN || q.y > INT_MAX)
            return TileCell {};
        return map.Cells.Get(glm::ivec2(q));
    };
    auto kind  = [&](TileCell c) { return c.ID ? set.Definition(c.ID).Shape : TileShape::None; };
    auto solid = TileSolid;
    // Full cells share a volume. Merge rectangles within a block so editing a neighbour
    // never requires splitting a fixture on the other side of the map.
    auto full   = [&](glm::ivec2 p) { return kind(at(p)) == TileShape::Full; };
    auto joined = [&](glm::ivec2 p, int x, int y) {
        return full(p + glm::ivec2(x, 0)) && full(p + glm::ivec2(0, y)) && full(p + glm::ivec2(x, y));
    };
    bool rectangles[side][side] {};
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x)
        {
            glm::ivec2 p(x, y);
            if (!full(p))
                continue;
            if (!hex)
            {
                rectangles[y][x] = true;
                continue;
            }
            // A filled 2x2 axial patch can replace its two internal three-way
            // junctions by their shared midpoint. All four cells make the same
            // change. Exposed hex sides keep their original endpoints.
            bool a = joined(p, 1, -1), b = joined(p, 1, 1), c = joined(p, -1, 1), d = joined(p, -1, -1);
            if (a && b && c && d)
            {
                rectangles[y][x] = true;
                continue;
            }
            auto                       cell   = base + p;
            auto                       center = map.Center(cell);
            PolygonCollider2DComponent polygon;
            auto&                      points = polygon.Points;
            points                            = map.Outline(cell);
            if (a)
                points[0] = points[1] = center + V(.25f, -.375f) * map.CellSize;
            if (b)
                points[2] = center + V(.75f, .375f) * map.CellSize;
            if (c)
                points[3] = points[4] = center + V(-.25f, .375f) * map.CellSize;
            if (d)
                points[5] = center + V(-.75f, -.375f) * map.CellSize;
            points.erase(std::unique(points.begin(), points.end()), points.end());
            TileSpan span {cell, cell};
            span.Solid = &state;
            if (solid(kind(at(p + glm::ivec2(1, 0)))) || solid(kind(at(p - glm::ivec2(1, 0)))))
            {
                span.Peak   = center + V(0, .5f * map.CellSize.y);
                span.Across = {map.CellSize.x, 0};
            }
            attach(polygon, span);
        }
    auto fullRow = [&](int y, int x, int end) {
        return std::all_of(rectangles[y] + x, rectangles[y] + end, [](bool v) { return v; });
    };
    auto rectangle = [&](int x, int y, int end, int top) {
        for (int j = y; j < top; ++j)
            std::fill(rectangles[j] + x, rectangles[j] + end, false);
        TileSpan span {base + glm::ivec2(x, y), base + glm::ivec2(end - 1, top - 1)};
        span.Solid = &state;
        V u = map.Center({1, 0}), v = map.Center({0, 1});
        V start = map.Center(span.First) - .5f * (u + v);
        u *= float(end - x);
        v *= float(top - y);
        PolygonCollider2DComponent polygon;
        polygon.Points = {start, start + u, start + u + v, start + v};
        attach(polygon, span);
    };
    // Emit intact supports first so the existing fixture matches even when the floor grows.
    auto [firstSupport, lastSupport] = supports.equal_range(key);
    for (auto it = firstSupport; it != lastSupport; ++it)
    {
        const auto start = it->second.First - base;
        const auto end   = it->second.Last - base + glm::ivec2(1);
        int        row   = start.y;
        while (row < end.y && fullRow(row, start.x, end.x))
            ++row;
        if (row == end.y)
            rectangle(start.x, start.y, end.x, end.y);
    }
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x)
        {
            if (!rectangles[y][x])
                continue;
            int end = x + 1, top = y + 1;
            while (end < side && rectangles[y][end])
                ++end;
            while (top < side && fullRow(top, x, end))
                ++top;
            rectangle(x, y, end, top);
        }
    for (int y = -1; y <= side; ++y)
        for (int x = -1; x <= side; ++x)
        {
            glm::ivec2 p(x, y);
            auto       c     = at(p);
            auto       shape = kind(c);
            bool       one   = shape == TileShape::OneWay;
            if (!one && shape != TileShape::Outline)
                continue;
            bool local  = unsigned(x) < side && unsigned(y) < side;
            auto center = glm::ivec2(corners.Center(p));
            TileBoundary(vertices, c, one, hex, [&](glm::ivec2 delta) { return solid(kind(at(p + delta))); },
                         [&](glm::ivec2 a, glm::ivec2 b) {
                             faces.push_back({center + a, center + b, p, local, one});
                         });
        }
    if (faces.empty())
        return;
    std::multimap<TileKey, TileFace*> starts, ends;
    for (auto& face : faces)
    {
        starts.emplace(TileKey {face.A.x, face.A.y}, &face);
        ends.emplace(TileKey {face.B.x, face.B.y}, &face);
    }
    auto next = [&](TileFace& face, bool forward) -> TileFace* {
        const auto& index = forward ? starts : ends;
        auto        v     = forward ? face.B : face.A;
        auto        range = index.equal_range({v.x, v.y});
        TileFace*   found = nullptr;
        for (auto it = range.first; it != range.second; ++it)
        {
            auto other = it->second;
            if (face.OneWay != other->OneWay)
                continue;
            if (face.Cell == other->Cell)
                return other;
            if (!face.OneWay || face.B - face.A == other->B - other->A)
                found = other;
        }
        return found;
    };
    auto point = [&](glm::ivec2 p) { return map.Center(base) + V(p) * (.25f * map.CellSize); };
    for (auto& face : faces)
    {
        if (!face.Local || face.Used)
            continue;
        face.Used   = true;
        auto extend = [&](bool forward) {
            auto part = &face;
            while (auto other = next(*part, forward))
            {
                if (!other->Local || other->Used || other->B - other->A != face.B - face.A)
                    break;
                part       = other;
                part->Used = true;
            }
            return part;
        };
        auto                    first = extend(false), last = extend(true);
        auto                    before = next(*first, false), after = next(*last, true);
        EdgeCollider2DComponent edge;
        edge.Points    = {point(first->A), point(last->B)};
        edge.OneWay    = face.OneWay;
        auto tangent   = edge.Points[1] - edge.Points[0];
        edge.Direction = glm::normalize(V(tangent.y, -tangent.x));
        TileSpan span {base + first->Cell,
                       base + last->Cell,
                       point(before ? before->A : 2 * first->A - first->B),
                       point(after ? after->B : 2 * last->B - last->A)};
        if (hex && !face.OneWay && face.A.y != face.B.y && face.A.x != face.B.x)
        {
            auto p      = face.Cell;
            auto center = glm::ivec2(corners.Center(p));
            auto peak   = face.A.x == center.x ? face.A : face.B;
            if (solid(kind(at(p + glm::ivec2(1, 0)))) || solid(kind(at(p - glm::ivec2(1, 0)))))
            {
                span.Peak   = point(peak);
                span.Across = {map.CellSize.x, 0};
            }
        }
        attach(edge, span);
    }
}
void SyncTiles()
{
    for (auto handle : Owner.m_Registry.view<TilemapComponent>())
    {
        Entity entity {handle, &Owner};
        auto   id   = uint64_t(entity.GetUUID());
        auto*  body = Find(id);
        if (!body || !Owner.IsEntityActive(entity))
            continue;
        const auto         map    = TilemapComponent::Resolved(Owner, entity);
        auto [entry, created]     = TileBodies.try_emplace(id);
        auto&              state  = entry->second;
        auto*              assets = Owner.GetAssetManager();
        Ref<const TileSet> set;
        if (map.Collision && assets && map.Set.IsValid())
            set = assets->Request<TileSet>(map.Set).Asset;
        bool reset = state.Map.CellSize != map.CellSize || state.Map.Grid != map.Grid || state.Set != set;
        if (!created && !reset && state.Map.Cells == map.Cells)
            continue;
        state.Set          = set;
        state.Map.CellSize = map.CellSize;
        state.Map.Grid     = map.Grid;
        if (reset && set)
        {
            state.Origin = Position(body->Basis);
            glm::mat2 basis(Project(body->Basis[0]), Project(body->Basis[1]));
            if (glm::determinant(basis))
                state.Inverse = glm::inverse(basis);
            state.Vertices       = map.Outline({});
            const auto& vertices = state.Vertices;
            state.Normals.resize(vertices.size());
            for (size_t i = 0; i < vertices.size(); ++i)
            {
                auto edge        = vertices[(i + 1) % vertices.size()] - vertices[i];
                state.Normals[i] = glm::normalize(glm::transpose(state.Inverse) * V(edge.y, -edge.x));
            }
        }
        const auto&                      blocks = map.Cells.Chunks();
        std::set<TileKey>                dirty;
        std::multimap<TileKey, TileSpan> supports;
        auto                             mark = [&](TileKey key) {
            for (int i = -1; i <= 1; ++i)
                for (int j = -1; j <= 1; ++j)
                    dirty.emplace(key.first + i, key.second + j);
        };
        if (!reset)
        {
            for (const auto& [key, chunk] : blocks)
            {
                auto old = state.Blocks.find(key);
                if (old == state.Blocks.end() || old->second.Source != chunk)
                    mark(key);
            }
            for (const auto& [key, saved] : state.Blocks)
                if (!blocks.count(key))
                    mark(key);

            // Remember actual sleeping contacts before removing any shapes. Other
            // rectangles remain free to merge, including previous extensions.
            Contacts.resize(b2Body_GetContactCapacity(body->Handle));
            const int count = b2Body_GetContactData(body->Handle, Contacts.data(), int(Contacts.size()));
            for (int i = 0; i < count; ++i)
            {
                const auto& a     = Data(Contacts[i].shapeIdA);
                const auto& b     = Data(Contacts[i].shapeIdB);
                const auto& tiles = a.Parent == body ? a.Tiles : b.Tiles;
                const auto* other = a.Parent == body ? b.Parent : a.Parent;
                if (tiles && tiles->Solid && other->Type == b2_dynamicBody && !b2Body_IsAwake(other->Handle))
                    supports.emplace(TileCells::Key(tiles->First), *tiles);
            }
        }
        state.Map.Cells = map.Cells;
        auto remove     = [&](const auto& pieces) {
            for (const auto& [cell, piece] : pieces)
                for (auto f : piece.Shapes)
                {
                    body->TriggerMass -= f->TriggerMass;
                    b2DestroyShape(f->Shape, false);
                    Fixtures.erase(f);
                    body->MassPending = body->Type == b2_dynamicBody;
                }
        };
        for (auto it = state.Blocks.begin(); it != state.Blocks.end();)
        {
            if (!reset && blocks.count(it->first))
            {
                ++it;
                continue;
            }
            remove(it->second.Pieces);
            it = state.Blocks.erase(it);
        }
        constexpr int side = TileChunk::Side;
        for (const auto& [key, chunk] : blocks)
        {
            if (!set)
                break;
            auto [row, fresh] = state.Blocks.try_emplace(key);
            if (!fresh && !dirty.count(key))
                continue;
            auto& record  = row->second;
            record.Source = chunk;
            // Destroying even an identical fixture wakes its touching island. Match
            // the source geometry before Attach splits a polygon into convex parts.
            decltype(record.Pieces) previous;
            previous.swap(record.Pieces);
            auto attach = [&](const auto& shape, const TileSpan& span) {
                const TileKey cell {span.First.x, span.First.y};
                auto [first, last] = previous.equal_range(cell);
                for (auto it = first; it != last; ++it)
                    if (it->second.Matches(span, shape.Points, shape.OneWay))
                    {
                        record.Pieces.insert(previous.extract(it));
                        return;
                    }
                auto& piece =
                    record.Pieces.emplace(cell, TileFixtures::Piece {span, shape.Points, shape.OneWay, {}})->second;
                auto prior = Fixtures.empty() ? Fixtures.end() : std::prev(Fixtures.end());
                Attach(entity, *body, shape, body->Basis, &span);
                for (auto f = prior == Fixtures.end() ? Fixtures.begin() : std::next(prior); f != Fixtures.end(); ++f)
                {
                    piece.Shapes.push_back(f);
                    body->MassPending = body->Type == b2_dynamicBody;
                    if (!span.Solid || f->Options.Trigger)
                        continue;
                    // A new static shape cannot form a solver pair with a sleeping body.
                    Visitors.clear();
                    AppendCurrentOverlaps(f->Shape, false);
                    for (auto other : Visitors)
                    {
                        const auto& object = Data(other);
                        if (!object.Options.Trigger && object.Parent->Type == b2_dynamicBody &&
                            !b2Body_IsAwake(object.Parent->Handle))
                            b2Body_SetAwake(object.Parent->Handle, true);
                    }
                }
            };
            TileShapes(state, key, *chunk, supports, attach);
            for (int i = 0; i < side * side; ++i)
            {
                auto cell = chunk->Cells[i];
                if (!cell.ID)
                    continue;
                const auto& tile = set->Definition(cell.ID);
                if (tile.Shape == TileShape::None)
                    continue;
                glm::ivec2 p {key.first * side + i % side, key.second * side + i / side};
                if (tile.Shape != TileShape::Polygon)
                    continue;
                PolygonCollider2DComponent polygon;
                polygon.Points = TilePolygon(map, p, tile, cell);
                attach(polygon, TileSpan {p, p});
            }
            remove(previous);
        }
        // New bodies need their initial mass before joints are built. Later
        // synchronizations may only be queries between edits of the same step.
        if (created)
            UpdateMass(*body);
    }
}
