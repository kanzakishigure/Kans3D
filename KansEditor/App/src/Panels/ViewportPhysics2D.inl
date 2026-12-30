// Local values pass through the same world transform as the selected sprite.
const int  secondAxis = KansFileSystem::Physics2D().XZ ? 2 : 1;
const auto lift2D     = [&](glm::vec2 p) { return secondAxis == 2 ? glm::vec3(p.x, 0, p.y) : glm::vec3(p, 0); };
uint64_t   kind2D     = 100;
ForColliders2D([&](auto* type) {
    using T         = std::remove_pointer_t<decltype(type)>;
    const auto kind = kind2D++;
    if (!selected.HasComponent<T>())
        return;
    const auto& shape     = selected.GetComponent<T>();
    int         localY    = ShapeAxis2D(shape, secondAxis == 2);
    auto        projected = [&](int col) { return glm::vec2(world[col].x, world[col][secondAxis]); };
    auto        axis2D    = [&](int axis) { return lift2D(projected(axis ? localY : 0)); };
    auto        point2D   = [&](glm::vec2 p) { return glm::vec3(world[3]) + p.x * axis2D(0) + p.y * axis2D(1); };
    auto        drag      = [&](size_t i, glm::vec2 p, int axis, float sign, auto edit) {
        glm::vec3 along = axis2D(axis) * sign;
        float     scale = glm::length(along);
        if (!(scale > 0))
            return;
        distanceHandle(id(kind, i),
                       point2D(p + shape.Offset),
                       along / scale,
                       SelectedCollider,
                       "Drag to edit the shape",
                       shape,
                       [&](const T& start, float distance, bool cancelled) {
                           auto moved = start;
                           if (!cancelled)
                               edit(moved, distance / scale);
                           selected.SetComponent(moved);
                       });
    };
    auto line = [&](glm::vec2 p, glm::vec2 q) {
        OverlaySegment(ImGui::GetWindowDrawList(),
                       point2D(p + shape.Offset),
                       point2D(q + shape.Offset),
                       Color(SelectedCollider),
                       1.5f);
    };
    if constexpr (std::is_same_v<T, PolygonCollider2DComponent> || std::is_same_v<T, EdgeCollider2DComponent>)
    {
        bool loop = true;
        if constexpr (std::is_same_v<T, EdgeCollider2DComponent>)
            loop = shape.Loop;
        for (size_t first = 0; first < shape.Points.size();)
        {
            size_t end = shape.Points.size();
            if constexpr (std::is_same_v<T, PolygonCollider2DComponent>)
                end = ContourEnd2D(shape.Points, first);
            for (size_t i = first; i < end; ++i)
            {
                auto p = shape.Points[i];
                if (i + 1 < end || loop)
                    line(p, shape.Points[i + 1 == end ? first : i + 1]);
                for (int axis = 0; axis < 2; ++axis)
                {
                    glm::vec2 offset {};
                    offset[axis] = .06f;
                    drag(2 * i + axis, p + offset, axis, 1, [&](T& target, float delta) {
                        target.Points[i][axis] += delta;
                        if (i == first && end < target.Points.size())
                            target.Points[end] = target.Points[first];
                    });
                }
            }
            first = end + 1;
        }
    }
    else if constexpr (std::is_same_v<T, BoxCollider2DComponent>)
    {
        glm::vec2 half = shape.Size * .5f;
        for (int side = 0; side < 4; ++side)
        {
            int       axis = side % 2;
            float     sign = side < 2 ? 1.f : -1.f;
            glm::vec2 p {};
            p[axis] = sign * half[axis];
            glm::vec2 tangent {};
            tangent[1 - axis] = half[1 - axis];
            line(p - tangent, p + tangent);
            drag(side, p, axis, sign, [&](T& target, float delta) {
                float size = target.Size[axis] + delta;
                if (size > 0)
                {
                    target.Size[axis] = size;
                    target.Offset[axis] += sign * delta * .5f;
                }
            });
        }
    }
    else
    {
        float height = 0;
        if constexpr (std::is_same_v<T, CapsuleCollider2DComponent>)
            height = shape.Height;
        RoundShape2D round(projected(0), projected(localY), shape.Radius, height);
        auto         center  = point2D(shape.Offset);
        auto         point   = [&](glm::vec2 p) { return center + lift2D(p); };
        auto         segment = [&](glm::vec2 p, glm::vec2 q) {
            OverlaySegment(ImGui::GetWindowDrawList(), point(p), point(q), Color(SelectedCollider), 1.5f);
        };
        auto handle = [&](int index, glm::vec2 p, glm::vec2 axis, float scale, auto edit) {
            if (!(scale > 0))
                return;
            distanceHandle(id(kind, index),
                           point(p),
                           lift2D(axis),
                           SelectedCollider,
                           "Drag to edit the shape",
                           shape,
                           [&](const T& start, float distance, bool cancelled) {
                               auto moved = start;
                               if (!cancelled)
                                   edit(moved, distance / scale);
                               selected.SetComponent(moved);
                           });
        };
        for (int i = 0; i < 2; ++i)
        {
            float     sign   = i ? 1.f : -1.f;
            auto      side   = round.Side * sign;
            glm::vec2 offset = side * round.Radius;
            auto      end    = round.Axis * round.HalfSegment;
            if constexpr (std::is_same_v<T, CapsuleCollider2DComponent>)
            {
                if (round.HalfSegment > 0)
                    segment(offset - end, offset + end);
                handle(2 + i, sign * round.Tip(), sign * round.Axis, round.HeightScale, [](T& target, float delta) {
                    if (target.Height + 2 * delta > 0)
                        target.Height += 2 * delta;
                });
            }
            auto arc = [&](int index) {
                float r = glm::radians(index * 11.25f);
                return sign * (end + round.Radius * (round.Side * std::cos(r) + round.Axis * std::sin(r)));
            };
            for (int j = 0; j < 16; ++j)
                segment(arc(j), arc(j + 1));
            handle(i, offset, side, round.RadiusScale, [](T& target, float delta) {
                if (target.Radius + delta > 0)
                    target.Radius += delta;
            });
        }
    }
});
