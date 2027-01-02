static bool Allows(const Fixture& platform, V normal, V velocity, float drop, float separation)
{
    if (!platform.Options.OneWay)
        return true;
    if (drop > 0)
        return false;
    V up = Vec(b2RotateVector(b2Body_GetRotation(platform.Parent->Handle), B(platform.Up)));
    return glm::dot(up, normal) >= std::cos(glm::radians(glm::clamp(platform.Options.Angle, 0.f, 180.f))) &&
           glm::dot(velocity, up) <= .01f && separation >= -platform.Options.Margin;
}
static bool Continuous(b2ShapeId a, b2ShapeId b, b2Pos point, b2Vec2 normal, void*)
{
    auto& left     = Data(a);
    auto& right    = Data(b);
    V     relative = Vec(b2Body_GetWorldPointVelocity(right.Parent->Handle, point)) -
                     Vec(b2Body_GetWorldPointVelocity(left.Parent->Handle, point));
    return ExposedTileFace(left, Vec(point), Vec(normal)) && ExposedTileFace(right, Vec(point), -Vec(normal)) &&
           Allows(left, Vec(normal), relative, right.Parent->Drop, 0) &&
           Allows(right, -Vec(normal), -relative, left.Parent->Drop, 0);
}
// A flat box spanning several hex peaks rests on its face. A speculative
// contact with the next slope must not kick its leading corner up.
static void HexSupport(const Fixture& ground, const Fixture& object, b2Manifold& manifold, float sign)
{
    if (!ground.Tiles || ground.Tiles->Across == V {} ||
        object.Kind != entt::type_hash<BoxCollider2DComponent>::value())
        return;
    const auto& span = *ground.Tiles;
    auto peak = b2Body_GetLocalPoint(object.Parent->Handle, b2Body_GetWorldPoint(ground.Parent->Handle, B(span.Peak)));
    auto across =
        b2Body_GetLocalVector(object.Parent->Handle, b2Body_GetWorldVector(ground.Parent->Handle, B(span.Across)));
    auto polygon = b2Shape_GetPolygon(object.Shape);
    for (int i = 0; i < polygon.count; ++i)
    {
        V outward = Vec(polygon.normals[i]);
        if (std::abs(glm::dot(outward, Vec(across))) > .0001f * glm::length(Vec(across)))
            continue;
        auto from   = Vec(polygon.vertices[i]);
        auto edge   = Vec(polygon.vertices[(i + 1) % polygon.count]) - from;
        auto length = glm::length(edge);
        if (length < glm::length(Vec(across)))
            continue;
        auto  delta = Vec(peak) - from;
        float along = glm::dot(edge / length, delta);
        if (along < -.02f || along > length + .02f || std::abs(glm::dot(outward, delta)) > .02f)
            continue;
        V normal = -sign * Vec(b2Body_GetWorldVector(object.Parent->Handle, B(outward)));
        if (glm::dot(normal, Vec(manifold.normal)) > .5f)
            manifold.normal = B(normal);
        return;
    }
}
// When a circle starts inside the union, its nearest polygon face can be
// an internal split. Keep one solver contact against the outer surface.
static bool EmbeddedCircle(const Fixture& ground, const Fixture& object, b2Manifold& manifold, bool reversed)
{
    if (!ground.Tiles || !ground.Tiles->Solid || b2Shape_GetType(object.Shape) != b2_circleShape)
        return false;
    auto circle = b2Shape_GetCircle(object.Shape);
    auto center = b2Body_GetWorldPoint(object.Parent->Handle, circle.center);
    if (!b2Shape_TestPoint(ground.Shape, center))
        return false;
    const auto& state = *ground.Tiles->Solid;
    const auto& map   = state.Map;
    V           local = state.Local(ground, Vec(center));
    auto        cell  = map.Locate(local);
    auto        basis = glm::inverse(state.Inverse);
    float       depth = INFINITY;
    V           outward {};
    for (size_t i = 0; i < state.Normals.size(); ++i)
    {
        auto step = TileNeighbour(map.Grid == TileGrid::Hexagonal, i);
        auto p    = glm::tvec2<int64_t>(cell);
        while (true)
        {
            V     face     = map.Center(glm::ivec2(p)) + state.Vertices[i];
            float distance = glm::dot(state.Normals[i], basis * (face - local));
            if (distance >= depth)
                break;
            p += glm::tvec2<int64_t>(step);
            if (!state.Full(p))
            {
                depth   = distance;
                outward = Vec(b2Body_GetWorldVector(ground.Parent->Handle, B(state.Normals[i])));
                break;
            }
        }
    }
    auto& contact   = manifold.points[0];
    V     point     = Vec(center) + .5f * (depth - circle.radius) * outward;
    contact.anchorA = B(point - Vec(b2Body_GetWorldCenter(ground.Parent->Handle)));
    contact.anchorB = B(point - Vec(b2Body_GetWorldCenter(object.Parent->Handle)));
    if (reversed)
        std::swap(contact.anchorA, contact.anchorB);
    contact.separation = -depth - circle.radius;
    manifold.normal    = B(reversed ? -outward : outward);
    return true;
}
static void PreSolve(b2ShapeId a, b2ShapeId b, b2Manifold* manifold, void*)
{
    if (!manifold->pointCount)
        return;
    auto& left  = Data(a);
    auto& right = Data(b);
    if ((left.Tiles && left.Tiles->Solid) || (right.Tiles && right.Tiles->Solid))
    {
        int kept = 0;
        for (int i = 0; i < manifold->pointCount; ++i)
        {
            auto& contact = manifold->points[i];
            V     point   = Vec(b2Body_GetWorldCenter(left.Parent->Handle)) + Vec(contact.anchorA);
            V     normal  = Vec(manifold->normal);
            if (ExposedTileFace(left, point, normal) && ExposedTileFace(right, point, -normal))
                manifold->points[kept++] = contact;
        }
        if (!kept && (EmbeddedCircle(left, right, *manifold, false) || EmbeddedCircle(right, left, *manifold, true)))
            kept = 1;
        manifold->pointCount = kept;
        if (!kept)
            return;
    }
    HexSupport(left, right, *manifold, 1);
    HexSupport(right, left, *manifold, -1);
    auto  point    = manifold->points[0];
    auto  p        = B(Vec(b2Body_GetWorldCenter(left.Parent->Handle)) + Vec(point.anchorA));
    V     relative = Vec(b2Body_GetWorldPointVelocity(right.Parent->Handle, p)) -
                     Vec(b2Body_GetWorldPointVelocity(left.Parent->Handle, p));
    V     normal   = Vec(manifold->normal);
    if (!Allows(left, normal, relative, right.Parent->Drop, point.separation) ||
        !Allows(right, -normal, -relative, left.Parent->Drop, point.separation))
        manifold->pointCount = 0;
}
std::vector<b2ShapeId> Visitors;
// Areas need current transforms before the step. Characters move after Box2D samples sensors.
void AppendCurrentOverlaps(b2ShapeId id, bool charactersOnly)
{
    b2ShapeProxy proxy {};
    switch (b2Shape_GetType(id))
    {
        case b2_polygonShape: {
            auto p = b2Shape_GetPolygon(id);
            proxy  = b2MakeProxy(p.vertices, p.count, p.radius);
            break;
        }
        case b2_capsuleShape: {
            auto   c      = b2Shape_GetCapsule(id);
            b2Vec2 ends[] = {c.center1, c.center2};
            proxy         = b2MakeProxy(ends, 2, c.radius);
            break;
        }
        case b2_circleShape: {
            auto c = b2Shape_GetCircle(id);
            proxy  = b2MakeProxy(&c.center, 1, c.radius);
            break;
        }
        default: {
            auto edge =
                b2Shape_GetType(id) == b2_segmentShape ? b2Shape_GetSegment(id) : b2Shape_GetChainSegment(id).segment;
            b2Vec2 ends[] = {edge.point1, edge.point2};
            proxy         = b2MakeProxy(ends, 2, 0);
            break;
        }
    }
    auto* parent = Data(id).Parent;
    auto  xf     = b2Body_GetTransform(parent->Handle);
    for (int i = 0; i < proxy.count; ++i)
        proxy.points[i] = b2RotateVector(xf.q, proxy.points[i]);
    auto filter = b2Shape_GetFilter(id);
    struct Context
    {
        Body*                   Parent;
        bool                    CharactersOnly;
        std::vector<b2ShapeId>& Hits;
    } context {parent, charactersOnly, Visitors};
    b2World_OverlapShape(
        World,
        xf.p,
        &proxy,
        {filter.categoryBits, filter.maskBits},
        [](b2ShapeId other, void* user) {
            auto& ctx     = *static_cast<Context*>(user);
            auto* visitor = Data(other).Parent;
            if (visitor != ctx.Parent && (!ctx.CharactersOnly || visitor->Character))
                ctx.Hits.push_back(other);
            return true;
        },
        &context);
}
std::vector<Body*> Affected;
void               ApplyAreas()
{
    for (auto handle : Owner.m_Registry.view<Area2DComponent>())
    {
        Entity e {handle, &Owner};
        auto&  area = e.GetComponent<Area2DComponent>();
        if (!area.Enabled)
            continue;
        Affected.clear();
        for (auto& fixture : Fixtures)
        {
            if (fixture.ID != uint64_t(e.GetUUID()) || !fixture.Options.Trigger)
                continue;
            Visitors.clear();
            AppendCurrentOverlaps(fixture.Shape, false);
            for (auto visitor : Visitors)
            {
                auto* body = Data(visitor).Parent;
                if (body->Type != b2_dynamicBody || std::find(Affected.begin(), Affected.end(), body) != Affected.end())
                    continue;
                Affected.push_back(body);
                auto id           = body->Handle;
                V    offset       = Position(Owner.GetWorldTransform(e)) - Vec(b2Body_GetWorldCenter(id));
                V    acceleration = -area.Damping * Vec(b2Body_GetLinearVelocity(id));
                if (glm::length(offset) > 0)
                    acceleration += area.Attraction * glm::normalize(offset);
                if (area.OverrideGravity)
                    acceleration += area.Gravity - Settings.Gravity * b2Body_GetGravityScale(id);
                b2Body_ApplyForceToCenter(id, B(area.Force + b2Body_GetMass(id) * acceleration), true);
            }
        }
    }
}
struct Joint
{
    uint64_t  ID, Other;
    b2JointId Handle;
    float     Limit;
};
std::vector<Joint> Joints;
b2BodyId           Ground {};
void               BuildJoints()
{
    Joints.clear();
    for (auto* body : Order)
    {
        Entity e      = Owner.GetEntityByUUID(body->ID);
        auto*  option = Get<Joint2DComponent>(e);
        if (!option || !option->Enabled)
            continue;
        const auto& j     = *option;
        Body*       other = Find(j.Connected);
        if ((j.Connected && !other) || other == body || (!other && body->Type == b2_staticBody))
        {
            CORE_WARN("Invalid connected body for 2D joint on {}", body->ID);
            continue;
        }
        if (!other && B2_IS_NULL(Ground))
        {
            auto def = b2DefaultBodyDef();
            Ground   = b2CreateBody(World, &def);
        }
        float axis  = std::atan2(j.Axis.y, j.Axis.x);
        auto  setup = [&](b2JointDef& def) {
            def.bodyIdA          = other ? other->Handle : Ground;
            def.bodyIdB          = body->Handle;
            def.localFrameA      = {B(j.OtherAnchor), b2MakeRot(axis)};
            def.localFrameB      = {B(j.Anchor), b2MakeRot(axis)};
            def.collideConnected = j.Collide;
        };
        b2JointId id {};
        float     low = j.Lower, high = j.Upper;
        if (high < low)
            std::swap(low, high);
        switch (j.Type)
        {
            case JointType2D::Distance: {
                auto def = b2DefaultDistanceJointDef();
                setup(def.base);
                def.length       = j.Length;
                def.enableSpring = j.Hertz > 0;
                def.hertz        = j.Hertz;
                def.dampingRatio = j.Damping;
                id               = b2CreateDistanceJoint(World, &def);
                break;
            }
            case JointType2D::Hinge: {
                auto def = b2DefaultRevoluteJointDef();
                setup(def.base);
                def.enableLimit    = j.Limits;
                def.lowerAngle     = low;
                def.upperAngle     = high;
                def.enableMotor    = j.Motor;
                def.motorSpeed     = j.Speed;
                def.maxMotorTorque = j.MotorForce;
                id                 = b2CreateRevoluteJoint(World, &def);
                break;
            }
            case JointType2D::Slider: {
                auto def = b2DefaultPrismaticJointDef();
                setup(def.base);
                def.enableLimit      = j.Limits;
                def.lowerTranslation = low;
                def.upperTranslation = high;
                def.enableMotor      = j.Motor;
                def.motorSpeed       = j.Speed;
                def.maxMotorForce    = j.MotorForce;
                id                   = b2CreatePrismaticJoint(World, &def);
                break;
            }
            case JointType2D::Wheel: {
                auto def = b2DefaultWheelJointDef();
                setup(def.base);
                def.enableLimit      = j.Limits;
                def.lowerTranslation = low;
                def.upperTranslation = high;
                def.enableMotor      = j.Motor;
                def.motorSpeed       = j.Speed;
                def.maxMotorTorque   = j.MotorForce;
                def.enableSpring     = j.Hertz > 0;
                def.hertz            = j.Hertz;
                def.dampingRatio     = j.Damping;
                id                   = b2CreateWheelJoint(World, &def);
                break;
            }
            case JointType2D::Weld: {
                auto def = b2DefaultWeldJointDef();
                setup(def.base);
                id = b2CreateWeldJoint(World, &def);
                break;
            }
            case JointType2D::Target: {
                auto def = b2DefaultMotorJointDef();
                setup(def.base);
                def.linearHertz        = j.Hertz > 0 ? j.Hertz : 5;
                def.linearDampingRatio = j.Damping;
                def.maxSpringForce     = j.MotorForce;
                id                     = b2CreateMotorJoint(World, &def);
                break;
            }
        }
        if (B2_IS_NON_NULL(id))
            Joints.push_back({body->ID, j.Connected, id, j.BreakForce});
        else
            CORE_WARN("Invalid 2D joint on {}", body->ID);
    }
}
