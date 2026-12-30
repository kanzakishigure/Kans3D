struct Sweep
{
    Body*    Rider;
    Body*    Ignore;
    Fixture* IgnoreFixture;
    V        Delta;
    float    Fraction = 1;
    Fixture* Obstacle = nullptr;
    V        Normal {};
};
b2Capsule Mover(const Body& body) const
{
    auto capsule    = body.Mover;
    auto q          = b2MakeRot(body.AngleNow);
    capsule.center1 = b2RotateVector(q, capsule.center1);
    capsule.center2 = b2RotateVector(q, capsule.center2);
    return capsule;
}
b2QueryFilter MovementFilter(const Body& body) const
{
    int layer = std::clamp(body.Controller.Layer, 0, 31);
    return {1u << layer, Settings.CollisionMatrix[layer]};
}
Sweep SweepBody(Body& body, V position, V delta, Body* ignore = nullptr, Fixture* ignoreFixture = nullptr)
{
    auto   capsule  = Mover(body);
    b2Vec2 points[] = {capsule.center1, capsule.center2};
    auto   proxy    = b2MakeProxy(points, 2, capsule.radius);
    Sweep  result {&body, ignore, ignoreFixture, delta};
    auto   filter = MovementFilter(body);
    b2World_CastShape(
        World,
        B(position),
        &proxy,
        B(delta),
        filter,
        [](b2ShapeId shape, b2Pos point, b2Vec2 normal, float fraction, void* context) {
            auto& sweep   = *static_cast<Sweep*>(context);
            auto& fixture = Data(shape);
            V     n       = Vec(normal);
            if (fixture.Parent == sweep.Rider || fixture.Parent == sweep.Ignore || &fixture == sweep.IgnoreFixture ||
                fixture.Options.Trigger || glm::dot(n, sweep.Delta) >= 0 || !ExposedTileFace(fixture, Vec(point), n) ||
                !Allows(fixture, n, sweep.Delta, sweep.Rider->Drop, 0))
                return -1.f;
            if (fraction <= sweep.Fraction)
            {
                sweep.Obstacle = &fixture;
                sweep.Normal   = n;
                sweep.Fraction = fraction;
            }
            return sweep.Fraction;
        },
        &result);
    return result;
}
static constexpr float        Skin = .003f;
std::vector<b2CollisionPlane> Planes;
void                          Recover(Body& body, V& position, Body* support, bool supportOnly = false)
{
    auto capsule = Mover(body);
    Planes.clear();
    struct Recovery
    {
        Body*                          Rider;
        Body*                          Support;
        bool                           SupportOnly;
        std::vector<b2CollisionPlane>& Planes;
    };
    Recovery ctx {&body, support, supportOnly, Planes};
    b2World_CollideMover(
        World,
        B(position),
        &capsule,
        MovementFilter(body),
        [](b2ShapeId shape, const b2PlaneResult* hit, void* context) {
            auto& recovery = *static_cast<Recovery*>(context);
            auto& f        = Data(shape);
            auto  plane    = hit->plane;
            auto  n        = Vec(plane.normal);
            // The cast already tolerates shallow resting contact. Preserve that pose when starting a jump.
            if (recovery.SupportOnly ? (f.Parent != recovery.Support || plane.offset <= Skin) :
                                       f.Parent == recovery.Support)
                return true;
            if (!hit->hit || f.Options.Trigger || f.Parent == recovery.Rider || glm::dot(n, n) < .5f ||
                !ExposedTileFace(f, Vec(b2Body_GetWorldPoint(f.Parent->Handle, hit->point)), n) ||
                !Allows(f, n, {}, recovery.Rider->Drop, -plane.offset))
                return true;
            // Leave clearance for the following cast even after the plane solver's slop.
            plane.offset += B2_LINEAR_SLOP + Skin;
            recovery.Planes.push_back({plane, recovery.Rider->Mover.radius, 0, true});
            return true;
        },
        &ctx);
    if (!Planes.empty())
    {
        V     correction = Vec(b2SolvePlanes({}, Planes.data(), int(Planes.size())).delta);
        float length     = glm::length(correction);
        if (length > capsule.radius)
            correction *= capsule.radius / length;
        position += correction;
    }
}
void AdvanceCharacters(float dt)
{
    for (auto* body : Order)
    {
        if (!body->Character || !(body->Mover.radius > 0))
            continue;
        auto& c        = body->Controller;
        auto& state    = body->State;
        V     position = body->Current;
        auto  previous = state;
        auto* support  = previous.Grounded && body->Drop <= 0 ? Find(previous.Platform) : nullptr;
        state          = {};
        float slope    = std::cos(glm::radians(glm::clamp(c.Slope, 0.f, 89.9f)));
        bool  jumping  = false;
        auto  stand    = [&](const Sweep& hit) {
            jumping        = false;
            state.Grounded = true;
            state.Normal   = hit.Normal;
            state.Platform = hit.Obstacle->Parent->ID;
        };
        auto travel = [&](const Sweep& hit) {
            position += hit.Fraction * hit.Delta;
            if (hit.Obstacle)
                position += Skin * hit.Normal;
        };
        auto move = [&](V delta, Body* ignore, bool walking, Fixture* belt = nullptr) {
            for (int iteration = 0; iteration < 8 && glm::length(delta) > 1e-6f; ++iteration)
            {
                auto hit = SweepBody(*body, position, delta, ignore, belt);
                travel(hit);
                if (!hit.Obstacle)
                    break;
                delta *= 1 - hit.Fraction;
                V n = hit.Normal;
                if (n.y >= slope)
                    stand(hit);
                else if (n.y <= -slope)
                    state.Ceiling = true;
                else
                {
                    if (walking && (support || state.Grounded) && !jumping && c.Step > 0 && delta.x != 0)
                    {
                        // Probe beyond the rounded corner, but spend only this tick's horizontal movement.
                        float probe  = body->Mover.radius + Skin;
                        float reach  = std::abs(delta.x) > probe ? delta.x : std::copysign(probe, delta.x);
                        auto  lift   = SweepBody(*body, position, {0, c.Step + Skin});
                        V     top    = position + lift.Delta;
                        auto  across = SweepBody(*body, top, {reach, 0});
                        auto  down   = SweepBody(*body, top + across.Delta, {0, -c.Step - c.Snap - Skin});
                        if (!lift.Obstacle && !across.Obstacle && down.Obstacle && down.Normal.y >= slope)
                        {
                            V landing = top + down.Fraction * down.Delta + Skin * down.Normal;
                            if (landing.y > position.y)
                            {
                                position            = {position.x + delta.x, landing.y};
                                body->StepLeft      = std::abs(reach - delta.x);
                                body->StepDirection = glm::sign(delta.x);
                                stand(down);
                                break;
                            }
                        }
                    }
                    state.Wall = true;
                    if (c.Push > 0 && hit.Obstacle->Parent->Type == b2_dynamicBody)
                        b2Body_ApplyLinearImpulseToCenter(hit.Obstacle->Parent->Handle, B(-n * c.Push), true);
                    if (n.y > 0)
                        delta.x = 0;
                }
                if (!state.Grounded)
                    state.Normal = n;
                delta -= glm::dot(delta, n) * n;
            }
        };
        Recover(*body, position, support);
        if (support)
        {
            // The platform is already at its new pose. Carry the rider before resolving against it.
            auto local = b2InvRotateVector(b2MakeRot(support->OldAngle), B(position - support->Before));
            auto carry = Vec(b2Body_GetWorldPoint(support->Handle, local)) - position;
            move(carry, support, false);
            // A blocked lift must not push the rider through the ceiling during recovery.
            if (!state.Ceiling)
                Recover(*body, position, support, true);
        }
        if (body->Motion.empty())
            body->StepLeft = 0;
        for (V delta : body->Motion)
        {
            if (delta.y != 0)
                jumping = delta.y > 0;
            if (body->StepLeft > 0)
            {
                if (jumping || delta.x * body->StepDirection <= 0 || !support)
                    body->StepLeft = 0;
                else
                {
                    body->StepLeft -= std::abs(delta.x);
                    delta.y = 0;
                }
            }
            move(delta, nullptr, true);
        }
        body->Motion.clear();
        if (body->StepLeft > 0 && !state.Grounded && support)
        {
            state.Grounded = true;
            state.Platform = previous.Platform;
            state.Normal   = previous.Normal;
        }
        if (!jumping && body->StepLeft <= 0)
        {
            auto down = SweepBody(*body, position, {0, -(c.Snap + Skin)});
            if (down.Obstacle && down.Normal.y >= slope)
            {
                travel(down);
                stand(down);
                move({down.Obstacle->Options.BeltSpeed * dt, 0}, nullptr, false, down.Obstacle);
            }
        }
        if (body->Current != position)
            b2Body_SetTransform(body->Handle, B(position), b2MakeRot(body->AngleNow));
    }
}
struct Results
{
    Hit2D*          Output;
    int             Capacity;
    ContactFilter2D Filter;
    V               Center;
    bool            Overlap;
    int             Count = 0;
    static float    Add(b2ShapeId id, b2Pos point, b2Vec2 normal, float fraction, void* context)
    {
        auto& self    = *static_cast<Results*>(context);
        auto& fixture = Data(id);
        if ((fixture.Options.Trigger && !self.Filter.Triggers) || fixture.Parent->ID == self.Filter.Ignore ||
            fixture.ID == self.Filter.Ignore)
            return -1.f;
        // Adjacent filled polygons share internal faces. Only their exterior is a cast target.
        if (!self.Overlap && fixture.Tiles && fixture.Tiles->Solid &&
            (fraction == 0 || !ExposedTileFace(fixture, Vec(point), Vec(normal))))
            return -1.f;
        Hit2D hit {fixture.ID, fixture.Parent->ID, Vec(point), Vec(normal), fraction, fixture.Kind};
        for (int i = 0; i < self.Count; ++i)
        {
            if (self.Output[i].Entity != fixture.ID || self.Output[i].Kind != fixture.Kind)
                continue;
            if (self.Output[i].Fraction <= fraction)
                return -1.f;
            --self.Count;
            for (; i < self.Count; ++i)
                self.Output[i] = self.Output[i + 1];
            break;
        }
        int index = 0;
        while (index < self.Count &&
               std::tie(self.Output[index].Fraction, self.Output[index].Entity) < std::tie(fraction, fixture.ID))
            ++index;
        if (index < self.Capacity)
        {
            if (self.Count < self.Capacity)
                ++self.Count;
            for (int i = self.Count - 1; i > index; --i)
                self.Output[i] = self.Output[i - 1];
            self.Output[index] = hit;
        }
        return self.Count == self.Capacity ? self.Output[self.Count - 1].Fraction : 1.f;
    }
};
int Query(V center, V delta, V half, float radius, Hit2D* hits, int count, ContactFilter2D filter, bool overlap)
{
    if (!hits || count <= 0 || !Finite(center) || !Finite(half) || !Finite(delta) || !std::isfinite(radius) ||
        radius < 0 || B2_IS_NULL(World))
        return 0;
    Results results {hits, count, filter, center, overlap};
    auto    mask      = b2DefaultQueryFilter();
    mask.categoryBits = QueryCategory;
    mask.maskBits     = filter.Layers;
    b2Vec2 corners[]  = {{-half.x, -half.y}, {half.x, -half.y}, {half.x, half.y}, {-half.x, half.y}};
    auto   proxy      = b2MakeProxy(corners, half == V {} ? 1 : 4, radius);
    if (overlap)
        b2World_OverlapShape(
            World,
            B(center),
            &proxy,
            mask,
            [](b2ShapeId id, void* context) {
                auto& out = *static_cast<Results*>(context);
                Results::Add(id, b2Shape_GetClosestPoint(id, B(out.Center)), {}, 0, context);
                return true;
            },
            &results);
    else if (half == V {} && radius == 0)
        b2World_CastRay(World, B(center), B(delta), mask, Results::Add, &results);
    else
        b2World_CastShape(World, B(center), &proxy, B(delta), mask, Results::Add, &results);
    return results.Count;
}
