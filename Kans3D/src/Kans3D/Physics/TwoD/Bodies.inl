// Included in PhysicsWorld2D::Impl. Shape and body user data must stay at stable addresses.
struct Body
{
    uint64_t                       ID = 0;
    b2BodyId                       Handle {};
    b2BodyType                     Type = b2_staticBody;
    glm::mat4                      Last {1}, Basis {1};
    V                              Before {}, Current {}, PendingForce {};
    std::vector<V>                 Motion;
    std::vector<uint64_t>          Members;
    b2Capsule                      Mover {};
    bool                           Interpolate = false;
    float                          StepLeft = 0, StepDirection = 0;
    float                          OldAngle = 0, AngleNow = 0, Drop = 0;
    int                            Depth    = 0;
    bool                           Animated = false;
    CharacterState2D               State;
    CharacterController2DComponent Controller;
    bool                           Character = false;
    bool                           Tilemap = false, MassPending = false;
    float                          AuthoredMass = 0;
    double                         TriggerMass  = 0;
};
struct TileBody;
struct TileSpan
{
    glm::ivec2      First, Last;
    V               Before {}, After {};
    V               Peak {}, Across {};
    const TileBody* Solid = nullptr;
};
struct Fixture
{
    uint64_t                ID;
    Body*                   Parent;
    Collider2D              Options;
    V                       Up;
    b2ShapeId               Shape {};
    uint32_t                Kind = 0;
    std::optional<TileSpan> Tiles;
    float                   TriggerMass = 0;
};
std::map<uint64_t, Body>  Bodies;
std::vector<Body*>        Order;
std::list<Fixture>        Fixtures;
std::set<uint64_t>        ChangedEntities;
static constexpr uint64_t QueryCategory = uint64_t(1) << 32;
struct Part
{
    uint64_t  ID;
    Body*     Parent;
    glm::mat4 Relative;
};
std::vector<Part> Parts;
struct Frame
{
    uint64_t                ID, Parent;
    AssetID                 Sprite, Texture;
    Ref<const SpriteAsset>  Cell;
    Ref<const TextureAsset> Image;
    V                       Size, Pivot;
    glm::vec4               UV;
    float                   Tiling;
    SpriteDrawMode          Mode;
    bool                    X, Y, Repeat;
    bool                    operator==(const Frame& f) const
    {
        return ID == f.ID && Sprite == f.Sprite && Texture == f.Texture && Cell == f.Cell && Image == f.Image &&
               Size == f.Size && UV == f.UV && Tiling == f.Tiling && Mode == f.Mode && X == f.X && Y == f.Y &&
               Repeat == f.Repeat && Pivot == f.Pivot;
    }
};
std::vector<Frame> Frames;
Frame              Picture(Entity e, uint64_t parent)
{
    const auto& sprite  = e.GetComponent<SpriteRendererComponent>();
    auto        id      = SpriteForPhysics2D(e);
    auto*       assets  = Owner.GetAssetManager();
    auto        cell    = assets && id.IsValid() ? assets->GetLoaded<SpriteAsset>(id) : nullptr;
    auto        texture = cell ? cell->Texture : sprite.Texture;
    auto        image   = assets && texture.IsValid() ? assets->GetLoaded<TextureAsset>(texture) : nullptr;
    return {e.GetUUID(),
            parent,
            id,
            texture,
            cell,
            image,
            sprite.Size,
            V(sprite.PivotOffset),
            sprite.UVRect,
            sprite.TilingFactor,
            sprite.DrawMode,
            sprite.FlipX,
            sprite.FlipY,
            sprite.Repeat};
}
std::map<uint64_t, SpriteFits2D>               LastFits;
Body*                                          Find(uint64_t id)
{
    auto it = Bodies.find(id);
    return it == Bodies.end() ? nullptr : &it->second;
}
static Fixture& Data(b2ShapeId id) { return *static_cast<Fixture*>(b2Shape_GetUserData(id)); }
template<class T>
T* Get(Entity entity)
{
    return Owner.m_Registry.try_get<T>(entity);
}
Body* AddBody(Entity entity, std::map<uint64_t, Body>& old)
{
    const uint64_t id = entity.GetUUID();
    if (auto* present = Find(id))
        return present;
    auto* rb        = Get<RigidBody2DComponent>(entity);
    auto* character = Get<CharacterController2DComponent>(entity);
    if ((rb && !rb->Enabled) || (character && !character->Enabled && !rb) || !Owner.IsEntityActive(entity))
        return nullptr;
    auto  matrix = Owner.GetWorldTransform(entity);
    V     p      = Position(matrix);
    float angle  = Rotation(matrix);
    if (!Finite(p) || !std::isfinite(angle) || !Finite(Project(matrix[Y()])))
    {
        CORE_WARN("Invalid 2D transform on {}", id);
        return nullptr;
    }
    Body& body     = Bodies[id];
    body.ID        = id;
    body.Tilemap   = entity.HasComponent<TilemapComponent>();
    body.Character = character && character->Enabled;
    if (body.Character)
        body.Controller = *character;
    body.Type    = body.Character ? b2_kinematicBody : rb ? b2BodyType(std::clamp(int(rb->Type), 0, 2)) : b2_staticBody;
    body.Last    = matrix;
    body.Basis   = glm::inverse(Plane(p, angle)) * matrix;
    auto def     = b2DefaultBodyDef();
    def.userData = &body;
    def.type     = body.Type;
    if (rb)
    {
        if (rb->Mass > 0 && std::isfinite(rb->Mass))
            body.AuthoredMass = rb->Mass;
        body.Interpolate   = body.Type == b2_dynamicBody && rb->Interpolation == PhysicsInterpolation::Interpolate;
        def.gravityScale   = rb->GravityScale;
        def.linearDamping  = rb->LinearDamping > 0 ? rb->LinearDamping : 0;
        def.angularDamping = rb->AngularDamping > 0 ? rb->AngularDamping : 0;
        def.motionLocks    = {rb->LockX, rb->LockY, rb->LockRotation};
        def.isBullet       = rb->Bullet;
        def.enableSleep    = rb->Sleep;
    }
    def.rotation = b2MakeRot(angle);
    if (auto it = old.find(id); it != old.end())
    {
        auto& prior     = it->second;
        bool  unchanged = SamePose(matrix, prior.Last);
        if (unchanged || (body.Type == b2_kinematicBody && prior.Type == body.Type && !body.Character))
        {
            // Prepare still needs to see the authored target if the collider changed in the same tick.
            if (!unchanged)
                body.Last = prior.Last;
            p            = prior.Current;
            angle        = prior.AngleNow;
            def.rotation = b2Body_GetRotation(prior.Handle);
            if (!Different(body.Basis, prior.Basis))
                body.Basis = prior.Basis;
        }
        body.Drop          = prior.Drop;
        body.Motion        = std::move(prior.Motion);
        body.PendingForce  = prior.PendingForce;
        body.StepLeft      = prior.StepLeft;
        body.StepDirection = prior.StepDirection;
        body.State         = prior.State;
        body.Animated      = prior.Animated;
    }
    def.position = B(p);
    body.Current = body.Before = p;
    body.OldAngle = body.AngleNow = angle;
    body.Handle                   = b2CreateBody(World, &def);
    if (B2_IS_NULL(body.Handle))
    {
        CORE_WARN("Invalid 2D body on {}", id);
        Bodies.erase(id);
        return nullptr;
    }
    Order.push_back(&body);
    return &body;
}
template<class T>
void Attach(Entity entity, Body& body, const T& source, glm::mat4 local, const TileSpan* tiles = nullptr)
{
    if (!source.Enabled)
        return;
    const uint64_t id    = entity.GetUUID();
    auto           shape = source;
    if constexpr (std::is_same_v<T, BoxCollider2DComponent> || std::is_same_v<T, PolygonCollider2DComponent>)
    {
        if (shape.PerFrame && entity.HasComponent<SpriteRendererComponent>())
        {
            Frames.push_back(Picture(entity, body.ID));
            if (!LastFits[id].Fit(entity, Owner.GetAssetManager(), shape))
                return;
        }
    }
    if (auto area = Get<Area2DComponent>(entity); area && area->Enabled)
        shape.Trigger = true;
    V    x = Project(local[0]), y = Project(local[tiles ? 1 : ShapeAxis2D(shape, Settings.XZ)]);
    auto transform = [&](V v) {
        v += shape.Offset;
        return Position(local) + x * v.x + y * v.y;
    };
    V up = x * shape.Direction.x + y * shape.Direction.y;
    if (!Finite(x) || !Finite(y) || !Finite(transform({})) || std::abs(Cross(x, y)) < 1e-10f)
    {
        CORE_WARN("Collapsed 2D shape on {}", id);
        return;
    }
    auto def                = b2DefaultShapeDef();
    auto layer              = std::clamp(shape.Layer, 0, 31);
    def.filter.categoryBits = 1u << layer;
    def.filter.maskBits     = uint64_t(Settings.CollisionMatrix[layer]) | QueryCategory;
    def.isSensor            = shape.Trigger;
    def.enableSensorEvents  = true;
    // A resting contact must still consult the drop request on the next step.
    if (shape.OneWay)
        b2Body_EnableContactRecycling(body.Handle, false);
    def.enablePreSolveEvents = shape.OneWay || (tiles && (tiles->Solid || tiles->Across != V {}));
    def.material.friction    = shape.Material.Friction > 0 ? shape.Material.Friction : 0;
    def.material.restitution = glm::clamp(shape.Material.Bounce, 0.f, 1.f);
    def.material.userMaterialId =
        uint64_t(shape.Material.FrictionCombine) | (uint64_t(shape.Material.BounceCombine) << 2);
    def.material.tangentSpeed = shape.BeltSpeed;
    def.updateBodyMass        = false;
    auto add                  = [&](auto create) {
        Fixtures.push_back({id, &body, shape, glm::length(up) > 0 ? glm::normalize(up) : V(0, 1)});
        auto& fixture = Fixtures.back();
        fixture.Kind  = entt::type_hash<T>::value();
        if (tiles)
        {
            fixture.Tiles = *tiles;
            if (tiles->Across != V {})
            {
                fixture.Tiles->Peak   = transform(tiles->Peak);
                fixture.Tiles->Across = x * tiles->Across.x;
            }
            if (!tiles->Solid && Cross(x, y) < 0)
                std::swap(fixture.Tiles->First, fixture.Tiles->Last);
        }
        def.userData  = &fixture;
        fixture.Shape = create();
        if (B2_IS_NULL(fixture.Shape))
        {
            Fixtures.pop_back();
            CORE_WARN("Box2D rejected collider on {}", id);
            return;
        }
        if (shape.Trigger && body.Type == b2_dynamicBody && body.Tilemap)
        {
            // Keep the automatic mass contribution, but only solids define the centre and inertia.
            fixture.TriggerMass = b2Shape_ComputeMassData(fixture.Shape).mass;
            body.TriggerMass += fixture.TriggerMass;
            b2Shape_SetDensity(fixture.Shape, 0, false);
        }
    };
    auto polygon = [&](const V* points, int count) {
        b2Vec2 vertices[B2_MAX_POLYGON_VERTICES];
        for (int i = 0; i < count; ++i)
            vertices[i] = B(points[i]);
        auto hull = b2ComputeHull(vertices, count);
        if (hull.count < 3)
        {
            CORE_WARN("Degenerate 2D polygon on {}", id);
            return;
        }
        auto poly = b2MakePolygon(&hull, 0);
        add([&] { return b2CreatePolygonShape(body.Handle, &def, &poly); });
    };
    if constexpr (std::is_same_v<T, BoxCollider2DComponent>)
    {
        V h         = shape.Size * .5f;
        V corners[] = {transform(-h), transform({h.x, -h.y}), transform(h), transform({-h.x, h.y})};
        polygon(corners, 4);
    }
    else if constexpr (std::is_same_v<T, CircleCollider2DComponent> || std::is_same_v<T, CapsuleCollider2DComponent>)
    {
        float height = 0;
        if constexpr (std::is_same_v<T, CapsuleCollider2DComponent>)
            height = shape.Height;
        RoundShape2D round(x, y, shape.Radius, height);
        float        radius = round.Radius;
        if (!(radius > 0))
        {
            CORE_WARN("Invalid 2D radius on {}", id);
            return;
        }
        V         center = transform({}), end = round.Axis * round.HalfSegment;
        b2Capsule capsule {B(center - end), B(center + end), radius};
        if (body.Character && body.ID == id)
            body.Mover = capsule;
        if (round.HalfSegment > 0)
        {
            add([&] { return b2CreateCapsuleShape(body.Handle, &def, &capsule); });
            return;
        }
        b2Circle circle {B(transform({})), radius};
        add([&] { return b2CreateCircleShape(body.Handle, &def, &circle); });
    }
    else
    {
        auto& v = shape.Points;
        for (auto& point : v)
            point = transform(point);
        if constexpr (std::is_same_v<T, EdgeCollider2DComponent>)
        {
            if (v.size() < (shape.Loop ? 3u : 2u))
            {
                CORE_WARN("Missing chain points on {}", id);
                return;
            }
            if (Cross(x, y) < 0)
                std::reverse(v.begin(), v.end());
            size_t n = v.size();
            for (size_t i = 0; i < (shape.Loop ? n : n - 1); ++i)
            {
                V p = v[i], q = v[(i + 1) % n];
                if (!shape.Loop && n == 2 && !tiles)
                {
                    b2Segment edge {B(p), B(q)};
                    add([&] { return b2CreateSegmentShape(body.Handle, &def, &edge); });
                }
                else
                {
                    V              before = i || shape.Loop ? v[(i + n - 1) % n] : 2.f * p - q;
                    V              after  = i + 2 < n || shape.Loop ? v[(i + 2) % n] : 2.f * q - p;
                    if (tiles)
                    {
                        before = transform(tiles->Before);
                        after  = transform(tiles->After);
                        if (Cross(x, y) < 0)
                            std::swap(before, after);
                    }
                    b2ChainSegment segment {B(before), {B(p), B(q)}, B(after), -1};
                    add([&] { return b2CreateChainSegmentShape(body.Handle, &def, &segment); });
                }
            }
        }
        else
        {
            if (ContourEnd2D(v, 0) < v.size())
            {
                // Between successive vertex heights each filled interval is a convex trapezoid.
                // Even-odd crossings cover islands, holes and reflected outlines identically.
                std::vector<float> rows;
                struct Edge
                {
                    V A, B;
                };
                std::vector<Edge> edges;
                for (size_t first = 0; first < v.size();)
                {
                    auto end = ContourEnd2D(v, first);
                    if (end - first < 3)
                    {
                        CORE_WARN("Incomplete fitted contour on {}", id);
                        return;
                    }
                    for (size_t i = first; i < end; ++i)
                    {
                        V a = v[i], b = v[i + 1 == end ? first : i + 1];
                        rows.push_back(a.y);
                        if (a.y == b.y)
                            continue;
                        if (a.y > b.y)
                            std::swap(a, b);
                        edges.push_back({a, b});
                    }
                    first = end + 1;
                }
                std::sort(rows.begin(), rows.end());
                rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
                std::vector<V> cuts;
                for (size_t i = 1; i < rows.size(); ++i)
                {
                    float low = rows[i - 1], high = rows[i];
                    cuts.clear();
                    for (auto& edge : edges)
                        if (edge.A.y <= low && edge.B.y >= high)
                        {
                            V     a = edge.A, b = edge.B;
                            float slope = (b.x - a.x) / (b.y - a.y);
                            cuts.emplace_back(a.x + (low - a.y) * slope, a.x + (high - a.y) * slope);
                        }
                    std::sort(cuts.begin(), cuts.end(), [](V a, V b) { return a.x + a.y < b.x + b.y; });
                    for (size_t j = 1; j < cuts.size(); j += 2)
                    {
                        V a = cuts[j - 1], b = cuts[j];
                        // The hull tolerance can erase a one-pixel strip at the default sprite scale.
                        if (a.x == a.y && b.x == b.y && b.x > a.x)
                        {
                            b2Vec2 center {(a.x + b.x) * .5f, (low + high) * .5f};
                            auto strip = b2MakeOffsetBox((b.x - a.x) * .5f, (high - low) * .5f, center, b2Rot_identity);
                            add([&] { return b2CreatePolygonShape(body.Handle, &def, &strip); });
                            continue;
                        }
                        V quad[] = {{a.x, low}, {b.x, low}, {b.y, high}, {a.y, high}};
                        polygon(quad, 4);
                    }
                }
                return;
            }
            // Clip concave outlines into convex pieces. Keep convex outlines intact when Box2D can store them.
            float area = 0;
            for (size_t i = 0; i < v.size(); ++i)
                area += Cross(v[i], v[(i + 1) % v.size()]);
            if (area < 0)
                std::reverse(v.begin(), v.end());
            auto turn = [&](size_t i) { return Cross(v[(i + 1) % v.size()] - v[i], v[(i + 2) % v.size()] - v[i]); };
            if (v.size() < 3 || area == 0)
            {
                CORE_WARN("Invalid 2D outline on {}", id);
                return;
            }
            while (v.size() > 3)
            {
                bool convex = v.size() <= B2_MAX_POLYGON_VERTICES;
                for (size_t i = 0; convex && i < v.size(); ++i)
                    convex = turn(i) > 0;
                if (convex)
                    break;
                size_t i = 0, original = v.size();
                for (; i < v.size(); ++i)
                {
                    if (turn(i) <= 0)
                        continue;
                    V    a = v[i], b = v[(i + 1) % v.size()], c = v[(i + 2) % v.size()];
                    bool ear = true;
                    for (size_t j = 3; j < v.size(); ++j)
                    {
                        V p = v[(i + j) % v.size()];
                        if (Cross(b - a, p - a) >= 0 && Cross(c - b, p - b) >= 0 && Cross(a - c, p - c) >= 0)
                        {
                            ear = false;
                            break;
                        }
                    }
                    if (ear)
                    {
                        V tri[] = {a, b, c};
                        polygon(tri, 3);
                        v.erase(v.begin() + (i + 1) % v.size());
                        break;
                    }
                }
                if (i == original)
                {
                    CORE_WARN("Overlapping 2D outline on {}", id);
                    return;
                }
            }
            polygon(v.data(), int(v.size()));
        }
    }
}

bool SamePose(const glm::mat4& a, const glm::mat4& b) const
{
    return Position(a) == Position(b) && Rotation(a) == Rotation(b);
}
uint64_t MassUpdates = 0;
void     UpdateMass(Body& body)
{
    if (body.Type == b2_staticBody)
        return;

    // Moving the centre adds an angular contribution to Box2D's linear velocity.
    // Editing fixtures should leave both velocities alone.
    const auto handle   = body.Handle;
    const auto velocity = b2Body_GetLinearVelocity(handle);
    b2Body_UpdateMassFromShapes(handle);
    body.MassPending = false;
    ++MassUpdates;
    // Box2D also clears the dirty flag and computes sleeping extents for
    // kinematic bodies. Only dynamic bodies take an authored mass.
    if (body.Type == b2_kinematicBody)
        return;
    auto        data = b2Body_GetMassData(handle);
    const float mass = body.AuthoredMass > 0 ? body.AuthoredMass :
                       body.TriggerMass > 0  ? data.mass + float(body.TriggerMass) :
                                               0;
    if (mass > 0 && std::isfinite(mass))
    {
        if (data.mass > 0)
            data.rotationalInertia *= mass / data.mass;
        data.mass = mass;
        b2Body_SetMassData(handle, data);
    }
    if (b2Body_IsAwake(handle) && b2Body_GetAngularVelocity(handle) != 0)
        b2Body_SetLinearVelocity(handle, velocity);
}

#include "TileFixtures.inl"
void Rebuild()
{
    Dirty = false;
    for (auto& joint : Joints)
        if (B2_IS_NON_NULL(joint.Handle))
            b2DestroyJoint(joint.Handle);
    std::map<uint64_t, std::vector<uint64_t>> members;
    auto                                      visit = [&](auto callback) {
        auto collect = [&](auto* type) {
            using T = std::remove_pointer_t<decltype(type)>;
            for (auto handle : Owner.m_Registry.view<T>())
            {
                Entity entity {handle, &Owner};
                if (!Owner.IsEntityActive(entity))
                    continue;
                auto parent = entity;
                while (parent && !parent.HasComponent<RigidBody2DComponent>() &&
                       !parent.HasComponent<CharacterController2DComponent>())
                    parent = Owner.GetParent(parent);
                callback(type, entity, parent ? parent : entity);
            }
        };
        collect(static_cast<RigidBody2DComponent*>(nullptr));
        collect(static_cast<CharacterController2DComponent*>(nullptr));
        ForColliders2D(collect);
        for (auto handle : Owner.m_Registry.view<TilemapComponent>())
        {
            Entity tile {handle, &Owner};
            if (Owner.IsEntityActive(tile))
                callback(static_cast<TilemapComponent*>(nullptr), tile, tile);
        }
    };
    visit([&](auto*, Entity entity, Entity parent) { members[parent.GetUUID()].push_back(entity.GetUUID()); });
    for (auto& pair : members)
        std::sort(pair.second.begin(), pair.second.end());
    // Map nodes and list nodes keep Box2D user data stable across unrelated edits.
    std::map<uint64_t, Body> old;
    for (auto it = Bodies.begin(); it != Bodies.end();)
    {
        const auto& body = it->second;
        auto        next = members.find(body.ID);
        if (next == members.end() || next->second != body.Members ||
            std::any_of(
                body.Members.begin(), body.Members.end(), [&](uint64_t id) { return ChangedEntities.count(id) != 0; }))
            old.insert(Bodies.extract(it++));
        else
            ++it;
    }
    ChangedEntities.clear();
    for (const auto& pair : old)
        TileBodies.erase(pair.first);
    Fixtures.remove_if([&](const Fixture& fixture) { return old.count(fixture.Parent->ID); });
    Parts.erase(
        std::remove_if(Parts.begin(), Parts.end(), [&](const Part& part) { return old.count(part.Parent->ID); }),
        Parts.end());
    Frames.erase(
        std::remove_if(Frames.begin(), Frames.end(), [&](const Frame& frame) { return old.count(frame.Parent); }),
        Frames.end());
    for (auto it = LastFits.begin(); it != LastFits.end();)
        if (!Owner.GetEntityByUUID(it->first))
            it = LastFits.erase(it);
        else
            ++it;
    Order.clear();
    visit([&](auto* type, Entity entity, Entity parent) {
        using T    = std::remove_pointer_t<decltype(type)>;
        Body* body = AddBody(parent, old);
        if (!body || !body->Members.empty())
            return;
        if constexpr (std::is_base_of_v<Collider2D, T>)
        {
            auto local = body->Basis;
            if (parent != entity)
            {
                auto relative = glm::inverse(Owner.GetWorldTransform(parent)) * Owner.GetWorldTransform(entity);
                Parts.push_back({entity.GetUUID(), body, relative});
                local *= relative;
            }
            Attach(entity, *body, entity.GetComponent<T>(), local);
        }
    });
    for (auto* body : Order)
    {
        body->Members = std::move(members.at(body->ID));
        Entity entity = Owner.GetEntityByUUID(body->ID);
        if (body->Character)
        {
            CapsuleCollider2DComponent capsule;
            capsule.Height = body->Controller.Height;
            capsule.Radius = body->Controller.Radius;
            capsule.Layer  = body->Controller.Layer;
            Attach(entity, *body, capsule, body->Basis);
        }
        // SyncTiles finishes compound bodies after the last tile shape is attached.
        if (!body->Tilemap)
            UpdateMass(*body);
        if (auto prior = old.find(body->ID); prior != old.end() && body->Type != b2_staticBody)
        {
            b2Body_SetAngularVelocity(body->Handle, b2Body_GetAngularVelocity(prior->second.Handle));
            b2Body_SetLinearVelocity(body->Handle, b2Body_GetLinearVelocity(prior->second.Handle));
        }
    }
    for (auto& pair : old)
        b2DestroyBody(pair.second.Handle);
    Order.clear();
    for (auto& pair : Bodies)
    {
        auto& body = pair.second;
        body.Depth = 0;
        for (auto e = Owner.GetParent(Owner.GetEntityByUUID(body.ID)); e; e = Owner.GetParent(e))
            ++body.Depth;
        Order.push_back(&body);
    }
    std::stable_sort(Order.begin(), Order.end(), [](Body* a, Body* b) { return a->Depth < b->Depth; });
    SyncTiles();
    BuildJoints();
}
static bool Different(const glm::mat4& a, const glm::mat4& b)
{
    for (int i = 0; i < 4; ++i)
        if (glm::any(glm::greaterThan(glm::abs(a[i] - b[i]), glm::vec4(.0001f))))
            return true;
    return false;
}
bool GeometryChanged()
{
    for (auto& frame : Frames)
    {
        auto entity = Owner.GetEntityByUUID(frame.ID);
        if (!entity || !Get<SpriteRendererComponent>(entity) || !(Picture(entity, frame.Parent) == frame))
            ChangedEntities.insert(frame.ID);
    }
    for (auto& part : Parts)
    {
        Entity entity = Owner.GetEntityByUUID(part.ID), parent = Owner.GetEntityByUUID(part.Parent->ID);
        if (!entity || !parent ||
            Different(Owner.GetWorldTransform(parent) * part.Relative, Owner.GetWorldTransform(entity)))
            ChangedEntities.insert(part.Parent->ID);
    }
    for (auto* body : Order)
    {
        auto entity = Owner.GetEntityByUUID(body->ID);
        if (!entity)
            return true;
        auto matrix = Owner.GetWorldTransform(entity);
        if (matrix != body->Last)
        {
            auto basis = glm::inverse(Plane(Position(matrix), Rotation(matrix))) * matrix;
            basis[3]   = body->Basis[3];
            if (Different(basis, body->Basis))
                ChangedEntities.insert(body->ID);
        }
    }
    return !ChangedEntities.empty();
}
void Prepare(float dt)
{
    if (GeometryChanged())
        Rebuild();
    for (auto* body : Order)
    {
        auto entity = Owner.GetEntityByUUID(body->ID);
        auto matrix = Owner.GetWorldTransform(entity);
        auto handle = body->Handle;
        if (body->MassPending)
            UpdateMass(*body);
        if (body->PendingForce != V {})
        {
            b2Body_ApplyForceToCenter(handle, B(body->PendingForce), true);
            body->PendingForce = {};
        }
        if (matrix != body->Last && SamePose(matrix, body->Last))
        {
            int depth             = Settings.XZ ? 1 : 2;
            body->Basis[3][depth] = matrix[3][depth];
            body->Last            = matrix;
        }
        if (matrix != body->Last && Finite(Position(matrix)) && std::isfinite(Rotation(matrix)))
        {
            V     p     = Position(matrix);
            float angle = Rotation(matrix);
            body->Basis = glm::inverse(Plane(p, angle)) * matrix;
            if (body->Type == b2_kinematicBody && !body->Character)
            {
                b2Body_SetTargetTransform(handle, {B(p), b2MakeRot(angle)}, dt, true);
                body->Animated = true;
            }
            else
            {
                b2Body_SetTransform(handle, B(p), b2MakeRot(angle));
                body->Current  = p;
                body->AngleNow = angle;
            }
            body->Last = matrix;
        }
        else if (body->Animated)
        {
            b2Body_SetLinearVelocity(handle, {});
            b2Body_SetAngularVelocity(handle, 0);
            body->Animated = false;
        }
        body->Before   = body->Current;
        body->OldAngle = body->AngleNow;
    }
}
void Finish(float dt)
{
    for (auto* body : Order)
    {
        auto xf        = b2Body_GetTransform(body->Handle);
        body->Current  = Vec(xf.p);
        body->AngleNow = Angle(xf.q);
        if (body->Drop > 0)
            body->Drop -= dt;
    }
}
void Write(float alpha)
{
    Owner.m_PhysicsWritingTransforms = true;
    for (auto* body : Order)
    {
        if (body->Type == b2_staticBody)
            continue;
        Entity entity = Owner.GetEntityByUUID(body->ID);
        if (!entity)
            continue;
        if (Owner.m_PhysicsSingleStep)
        {
            body->Before   = body->Current;
            body->OldAngle = body->AngleNow;
        }
        auto matrix = Owner.GetWorldTransform(entity);
        if (matrix != body->Last && !Owner.GetParent(entity))
            continue;
        float t      = body->Interpolate ? glm::clamp(alpha, 0.f, 1.f) : 1.f;
        V     p      = glm::mix(body->Before, body->Current, t);
        float angle  = body->OldAngle + Difference(body->AngleNow, body->OldAngle) * t;
        auto  target = Plane(p, angle) * body->Basis;
        if (matrix != target)
        {
            Owner.SetWorldTransform(entity, target);
            body->Last = Owner.GetWorldTransform(entity);
        }
    }
    Owner.m_PhysicsWritingTransforms = false;
}
