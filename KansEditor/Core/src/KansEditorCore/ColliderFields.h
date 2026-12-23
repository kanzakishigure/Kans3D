#pragma once
#include "Kans3D/Scene/SceneFields.h"

namespace Kans::SceneFields
{
    // Paths are relative to each collider type.
    inline constexpr NumericField ColliderDensity {"Density", "Density", .001f, 1.e6f, "kg/m\xc2\xb3"};
    inline constexpr NumericField StaticFriction {"Material.Values.StaticFriction", "Static friction", 0, 100, ""};
    inline constexpr NumericField DynamicFriction {"Material.Values.DynamicFriction", "Dynamic friction", 0, 100, ""};
    inline constexpr NumericField Bounce {"Material.Values.Restitution", "Bounciness", 0, 1, ""};
    inline constexpr NumericField ColliderLimits[] = {ColliderDensity, StaticFriction, DynamicFriction, Bounce};
    inline constexpr const char* MaterialOverride = "The material asset overrides these values.";
}
