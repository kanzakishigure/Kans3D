template<class T>
int Field2D(Entity entity, int mode, Scripting::Value& value)
{
    if (!entity.HasComponent<T>())
        return 0;
    bool write  = (mode & 1024) != 0;
    int  index  = mode & 1023;
    bool found  = false;
    auto fields = [&](T& component) {
        component.Fields([&](const char*, auto& field) {
            if (index-- != 0)
                return;
            using U = std::decay_t<decltype(field)>;
            if constexpr (std::is_same_v<U, glm::vec2>)
            {
                if (write)
                    field = {value.X, value.Y};
                else
                {
                    value.X = field.x;
                    value.Y = field.y;
                }
            }
            else if constexpr (std::is_same_v<U, float>)
            {
                if (write)
                    field = value.X;
                else
                    value.X = field;
            }
            else if constexpr (std::is_same_v<U, std::vector<glm::vec2>>)
            {
                if (!write)
                    value.Integer = int64_t(field.size());
                else if (value.Integer == -1)
                    field.clear();
                else if (value.Integer >= 0 && size_t(value.Integer) <= field.size())
                {
                    if (size_t(value.Integer) == field.size())
                        field.emplace_back(value.X, value.Y);
                    else
                        field[size_t(value.Integer)] = {value.X, value.Y};
                }
                else
                    return;
            }
            else
            {
                if (write)
                    field = U(value.Integer);
                else
                    value.Integer = int64_t(field);
            }
            found = true;
        });
    };
    if (write)
        entity.PatchComponent<T>(fields);
    else
        fields(entity.GetComponent<T>());
    return found ? 1 : -1;
}
int Command2D(Scene& scene, uint64_t id, int op, int mode, Scripting::Value& value)
{
    Entity entity = scene.GetEntityByUUID(id);
    if (!entity)
        return 0;
    if (op >= 2053)
    {
        switch (Scripting::ComponentType(op - 2000))
        {
            case Scripting::ComponentType::RigidBody2DComponent:
                return Field2D<RigidBody2DComponent>(entity, mode, value);
            case Scripting::ComponentType::BoxCollider2DComponent:
                return Field2D<BoxCollider2DComponent>(entity, mode, value);
            case Scripting::ComponentType::CircleCollider2DComponent:
                return Field2D<CircleCollider2DComponent>(entity, mode, value);
            case Scripting::ComponentType::CapsuleCollider2DComponent:
                return Field2D<CapsuleCollider2DComponent>(entity, mode, value);
            case Scripting::ComponentType::PolygonCollider2DComponent:
                return Field2D<PolygonCollider2DComponent>(entity, mode, value);
            case Scripting::ComponentType::EdgeCollider2DComponent:
                return Field2D<EdgeCollider2DComponent>(entity, mode, value);
            case Scripting::ComponentType::Area2DComponent:
                return Field2D<Area2DComponent>(entity, mode, value);
            case Scripting::ComponentType::Joint2DComponent:
                return Field2D<Joint2DComponent>(entity, mode, value);
            case Scripting::ComponentType::CharacterController2DComponent:
                return Field2D<CharacterController2DComponent>(entity, mode, value);

            default:
                return -1;
        }
    }
    // Linear and angular velocities depend on body topology, not pending tile edits.
    const bool velocity = op == 2000 || op == 2001;
    auto*      world    = PhysicsWorld2D::For(scene, !velocity);
    if (!world)
        return 0;
    glm::vec2 v(value.X, value.Y);
    switch (op)
    {
        case 2000:
            if (mode)
                world->SetVelocity(id, v);
            else
                v = world->Velocity(id);
            break;
        case 2001:
            if (mode)
                world->SetAngularVelocity(id, value.X);
            else
                value.X = world->AngularVelocity(id);
            return 1;
        case 2002:
            world->Force(id, v, mode != 0);
            break;
        case 2003:
            world->Move(id, v);
            break;
        case 2004:
            world->DropThrough(id, value.X);
            break;
        case 2005: {
            auto state    = world->Character(id);
            v             = state.Normal;
            value.Z       = float(int(state.Grounded) | int(state.Wall) << 1 | int(state.Ceiling) << 2);
            value.Integer = int64_t(state.Platform);
            break;
        }
        case 2006:
            value.Integer = world->ClosestPoint(id, v, v);
            break;
        default:
            return -1;
    }
    value.X = v.x;
    value.Y = v.y;
    return 1;
}
