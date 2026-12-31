
void PhysicsWorld2D::SetVelocity(uint64_t id, V value)
{
    if (auto* body = m->Find(id); body && Finite(value))
    {
        body->Animated = false;
        b2Body_SetLinearVelocity(body->Handle, B(value));
    }
}
V PhysicsWorld2D::Velocity(uint64_t id) const
{
    auto* body = m->Find(id);
    return body ? Vec(b2Body_GetLinearVelocity(body->Handle)) : V {};
}
void PhysicsWorld2D::SetAngularVelocity(uint64_t id, float value)
{
    if (auto* body = m->Find(id); body && std::isfinite(value))
    {
        body->Animated = false;
        b2Body_SetAngularVelocity(body->Handle, value);
    }
}
float PhysicsWorld2D::AngularVelocity(uint64_t id) const
{
    auto* body = m->Find(id);
    return body ? b2Body_GetAngularVelocity(body->Handle) : 0;
}
void PhysicsWorld2D::Force(uint64_t id, V value, bool impulse)
{
    if (auto* body = m->Find(id); body && Finite(value))
    {
        if (impulse)
        {
            // Only automatic mass can change the immediate linear response to a cell edit.
            if (body->MassPending && !body->AuthoredMass)
                m->UpdateMass(*body);
            b2Body_ApplyLinearImpulseToCenter(body->Handle, B(value), true);
        }
        else
            body->PendingForce += value;
    }
}
void PhysicsWorld2D::DropThrough(uint64_t id, float seconds)
{
    if (auto* body = m->Find(id))
    {
        body->Drop = seconds;
        b2Body_SetAwake(body->Handle, true);
    }
}
void PhysicsWorld2D::Move(uint64_t id, V value)
{
    if (auto* body = m->Find(id); body && Finite(value))
        if (body->Character)
            body->Motion.push_back(value);
}
CharacterState2D PhysicsWorld2D::Character(uint64_t id) const
{
    auto* body = m->Find(id);
    return body ? body->State : CharacterState2D {};
}
int PhysicsWorld2D::Cast(V start, V delta, V half, float radius, Hit2D* hits, int capacity, ContactFilter2D filter)
    const
{
    return m->Query(start, delta, half, radius, hits, capacity, filter, false);
}
int PhysicsWorld2D::Overlap(V center, V half, float radius, Hit2D* hits, int capacity, ContactFilter2D filter) const
{
    return m->Query(center, {}, half, radius, hits, capacity, filter, true);
}
bool PhysicsWorld2D::ClosestPoint(uint64_t id, V point, V& result) const
{
    float best = INFINITY;
    for (auto& shape : m->Fixtures)
        if (id == shape.ID || id == shape.Parent->ID)
        {
            auto p        = Vec(b2Shape_GetClosestPoint(shape.Shape, B(point)));
            auto distance = glm::length(point - p);
            if (distance < best)
            {
                best   = distance;
                result = p;
            }
        }
    return std::isfinite(best);
}
