#pragma once
#include "Kans3D/Scene/Serialization/SceneFields.h"
#include "Kans3D/Physics/Motion/MotionColliderComponent.h"

namespace Kans::SceneFields
{
    inline Physics::MotionColliderShape ChangeColliderType(const Physics::MotionColliderShape& shape, int type)
    {
        const auto offset = std::visit([](const auto& s) { return s.Offset; }, shape);
        switch (type)
        {
            case 0: return Physics::Sphere {0.1f, offset};
            case 1: return Physics::Capsule {0.1f, 0.2f, Physics::Axis::Y, offset};
            case 2: return Physics::Plane {{0, 1, 0}, offset};
            default: return Physics::Box {glm::vec3(0.1f), offset};
        }
    }

    // Paths are relative to each collider type.
    inline constexpr NumericField ColliderDensity {"Density", "Density", .001f, 1.e6f, "kg/m\xc2\xb3"};
    inline constexpr NumericField StaticFriction {"Material.Values.StaticFriction", "Static friction", 0, 100, ""};
    inline constexpr NumericField DynamicFriction {"Material.Values.DynamicFriction", "Dynamic friction", 0, 100, ""};
    inline constexpr NumericField Bounce {"Material.Values.Restitution", "Bounciness", 0, 1, ""};
    inline constexpr NumericField ColliderLimits[] = {ColliderDensity, StaticFriction, DynamicFriction, Bounce};
    inline constexpr const char* MaterialOverride = "The material asset overrides these values.";
}
