static std::optional<glm::ivec2> ContactTile(const Fixture& f, V point)
{
    if (!f.Tiles)
        return {};
    const auto& span = *f.Tiles;
    if (span.First == span.Last)
        return span.First;
    if (span.Solid)
        return glm::clamp(span.Solid->Map.Locate(span.Solid->Local(f, point)), span.First, span.Last);
    auto  segment = b2Shape_GetChainSegment(f.Shape).segment;
    auto  a = Vec(segment.point1), b = Vec(segment.point2);
    auto  local = Vec(b2Body_GetLocalPoint(f.Parent->Handle, B(point)));
    float t     = glm::dot(local - a, b - a) / glm::dot(b - a, b - a);
    auto  delta = span.Last - span.First;
    int   count = 1 + std::abs(delta.x) + std::abs(delta.y);
    int   index = std::clamp(int(std::floor(t * count)), 0, count - 1);
    return span.First + (delta / (count - 1)) * index;
}
std::vector<Contact2D>                     Previous, Current;
std::vector<ContactPoint2D>                OldPoints, Points;
std::vector<b2ContactData>                 Contacts;
std::vector<std::pair<Event2D, Contact2D>> Queue;
void                                       Events(const std::function<void(Event2D, const Contact2D&)>& dispatch)
{
    Queue.clear();
    for (auto& joint : Joints)
        if (joint.Limit > 0 && B2_IS_NON_NULL(joint.Handle))
        {
            float force = glm::length(Vec(b2Joint_GetConstraintForce(joint.Handle)));
            if (force > joint.Limit)
            {
                b2DestroyJoint(joint.Handle);
                joint.Handle = {};
                auto e       = Owner.GetEntityByUUID(joint.ID);
                if (e)
                    e.PatchComponent<Joint2DComponent>([](Joint2DComponent& j) { j.Enabled = false; });
                Contact2D event {joint.ID, joint.Other};
                event.Impulse = force;
                Queue.emplace_back(Event2D::Break, event);
            }
        }
    Current.clear();
    auto collect = [&](Contact2D hit) {
        if (hit.B < hit.A)
        {
            std::swap(hit.A, hit.B);
            std::swap(hit.ColliderA, hit.ColliderB);
            std::swap(hit.CellA, hit.CellB);
            hit.Normal = -hit.Normal;
        }
        Current.push_back(hit);
    };
    for (auto* body : Order)
    {
        if (body->Type == b2_staticBody)
            continue;
        int count = b2Body_GetContactCapacity(body->Handle);
        if (!count)
            continue;
        Contacts.resize(count);
        count = b2Body_GetContactData(body->Handle, Contacts.data(), count);
        for (int i = 0; i < count; ++i)
        {
            auto& data = Contacts[i];
            auto* a    = Data(data.shapeIdA).Parent;
            auto* b    = Data(data.shapeIdB).Parent;
            if (a != body && a->Type != b2_staticBody)
                continue;
            auto& manifold = data.manifold;
            if (!manifold.pointCount)
                continue;
            Contact2D hit {a->ID, b->ID, Vec(manifold.normal)};
            hit.ColliderA = Data(data.shapeIdA).ID;
            hit.ColliderB = Data(data.shapeIdB).ID;
            for (int k = 0; k < manifold.pointCount; ++k)
            {
                auto& point = manifold.points[k];
                hit.Point   = Vec(b2Body_GetWorldCenter(a->Handle)) + Vec(point.anchorA);
                hit.CellA   = ContactTile(Data(data.shapeIdA), hit.Point);
                hit.CellB   = ContactTile(Data(data.shapeIdB), hit.Point);
                hit.Impulse = point.totalNormalImpulse;
                collect(hit);
            }
        }
    }
    for (auto& fixture : Fixtures)
        if (fixture.Options.Trigger)
        {
            Visitors.clear();
            if (fixture.Parent->Character)
                AppendCurrentOverlaps(fixture.Shape, false);
            else
            {
                // The solver also reports continuous crossings whose endpoints lie outside the sensor.
                int capacity = b2Shape_GetSensorCapacity(fixture.Shape);
                if (capacity)
                {
                    Visitors.resize(capacity);
                    Visitors.resize(b2Shape_GetSensorData(fixture.Shape, Visitors.data(), capacity));
                }
                if (!Owner.m_Registry.storage<CharacterController2DComponent>().empty())
                {
                    Visitors.erase(std::remove_if(Visitors.begin(),
                                                  Visitors.end(),
                                                  [](b2ShapeId id) { return Data(id).Parent->Character; }),
                                   Visitors.end());
                    AppendCurrentOverlaps(fixture.Shape, true);
                }
            }
            for (auto id : Visitors)
            {
                auto&     visitor = Data(id);
                Contact2D hit {fixture.Parent->ID, visitor.Parent->ID};
                hit.Trigger   = true;
                hit.ColliderA = fixture.ID;
                hit.ColliderB = visitor.ID;
                if (fixture.Tiles || visitor.Tiles)
                {
                    // The map origin may be many cells away. Project the other
                    // collider's centre onto the actual tile fixture instead.
                    auto& tile   = fixture.Tiles ? fixture : visitor;
                    auto& other  = fixture.Tiles ? visitor : fixture;
                    auto  center = b2AABB_Center(b2Shape_GetBounds(other.Shape));
                    hit.Point    = Vec(b2Shape_GetClosestPoint(tile.Shape, center));
                    hit.CellA    = ContactTile(fixture, hit.Point);
                    hit.CellB    = ContactTile(visitor, hit.Point);
                }
                else
                    hit.Point = Vec(b2Shape_GetClosestPoint(fixture.Shape, b2Body_GetPosition(visitor.Parent->Handle)));
                hit.Points = 1;
                collect(hit);
            }
        }
    // Contacts aggregate by body pair. Triggers have independent lifetimes per collider pair.
    auto key = [](const Contact2D& h) {
        return std::make_tuple(h.A, h.B, h.Trigger, h.Trigger ? h.ColliderA : 0, h.Trigger ? h.ColliderB : 0);
    };
    std::sort(Current.begin(), Current.end(), [&](const Contact2D& a, const Contact2D& b) {
        if (key(a) != key(b))
            return key(a) < key(b);
        return std::tie(a.ColliderA, a.ColliderB, a.Point.x, a.Point.y) <
               std::tie(b.ColliderA, b.ColliderB, b.Point.x, b.Point.y);
    });
    Points.clear();
    Points.reserve(Current.size());
    size_t n = 0;
    for (auto hit : Current)
    {
        if (!n || key(Current[n - 1]) != key(hit))
        {
            hit.Points   = 0;
            hit.Contacts = Points.data() + Points.size();
            Current[n++] = hit;
        }
        else
        {
            if (hit.Trigger)
                continue;
            Current[n - 1].Impulse += hit.Impulse;
        }
        auto& pair = Current[n - 1];
        if (pair.Points == 1)
            pair.SecondPoint = hit.Point;
        ++pair.Points;
        Points.push_back({hit.ColliderA, hit.ColliderB, hit.Point, hit.Normal, hit.Impulse, hit.CellA, hit.CellB});
    }
    Current.resize(n);
    size_t i = 0;
    for (auto& hit : Current)
    {
        while (i < Previous.size() && key(Previous[i]) < key(hit))
            Queue.emplace_back(Event2D::Exit, Previous[i++]);
        bool stay = i < Previous.size() && key(Previous[i]) == key(hit);
        Queue.emplace_back(stay ? Event2D::Stay : Event2D::Enter, hit);
        if (stay)
            ++i;
    }
    while (i < Previous.size())
        Queue.emplace_back(Event2D::Exit, Previous[i++]);
    Previous.swap(Current);
    OldPoints.swap(Points);
    // Do not retain any Box2D arrays, EnTT views or script references across callbacks.
    for (const auto& event : Queue)
    {
        ScriptEngine::OnPhysicsEvent2D(Owner, event.first, event.second);
        if (dispatch)
            dispatch(event.first, event.second);
    }
}
void Debug()
{
    auto flags = Owner.GetPhysicsSettings().DebugDraw | Owner.GetPhysicsDebugView();
    if (!uint32_t(flags))
        return;
    auto draw        = b2DefaultDebugDraw();
    draw.context     = this;
    draw.drawShapes  = (uint32_t(flags) & uint32_t(PhysicsDebugFlags::Colliders)) != 0;
    draw.drawJoints  = (uint32_t(flags) & uint32_t(PhysicsDebugFlags::Joints)) != 0;
    draw.DrawLineFcn = [](b2Pos a, b2Pos b, b2HexColor, void* user) { static_cast<Impl*>(user)->Line(Vec(a), Vec(b)); };
    draw.DrawSolidPolygonFcn = [](b2WorldTransform xf, const b2Vec2* points, int count, float, b2HexColor, void* user) {
        auto point = [&](int i) { return Vec(xf.p) + Vec(b2RotateVector(xf.q, points[i])); };
        for (int i = 0; i < count; ++i)
            static_cast<Impl*>(user)->Line(point(i), point((i + 1) % count));
    };
    draw.DrawSolidCircleFcn = [](b2WorldTransform xf, b2Vec2 center, float radius, b2HexColor, void* user) {
        auto p = Vec(xf.p) + Vec(b2RotateVector(xf.q, center));
        static_cast<Impl*>(user)->Rounded(p, p, radius);
    };
    draw.DrawSolidCapsuleFcn = [](b2Pos a, b2Pos b, float radius, b2HexColor, void* user) {
        static_cast<Impl*>(user)->Rounded(Vec(a), Vec(b), radius);
    };
    b2World_Draw(World, &draw);
}
void Line(V a, V b)
{
    auto lift = [&](V p) { return Settings.XZ ? glm::vec3(p.x, 0, p.y) : glm::vec3(p, 0); };
    Owner.GetDebugDraw().Line(lift(a), lift(b), {.2f, 1, .6f, 1});
}
void Rounded(V a, V b, float radius)
{
    auto arc = [&](V p, int i) {
        float r = std::atan2(b.y - a.y, b.x - a.x) + glm::radians(float(15 * i - 90));
        return p + V(std::cos(r), std::sin(r)) * radius;
    };
    for (int i = 0; i < 24; ++i)
        Line(arc(i < 12 ? b : a, i), arc(i < 12 ? b : a, i + 1));
    Line(arc(a, 0), arc(b, 0));
    Line(arc(a, 12), arc(b, 12));
}
