#include "PhysicsSettings.h"
#include <cmath>
#include <stdexcept>
namespace Kans
{
    PhysicsSettings::PhysicsSettings()
    {
        CollisionMatrix.fill(UINT32_MAX);
        for (size_t i = 0; i < 32; ++i)
            LayerNames[i] = i ? "Layer " + std::to_string(i) : "Default";
    }
    void PhysicsSettings::SetLayerCollision(uint32_t a, uint32_t b, bool enabled)
    {
        if (a >= 32 || b >= 32)
            throw std::out_of_range("Physics layer must be 0..31");
        if (enabled)
        {
            CollisionMatrix[a] |= 1u << b;
            CollisionMatrix[b] |= 1u << a;
        }
        else
        {
            CollisionMatrix[a] &= ~(1u << b);
            CollisionMatrix[b] &= ~(1u << a);
        }
    }
    bool PhysicsSettings::LayersCollide(uint32_t a, uint32_t b) const
    {
        return a < 32 && b < 32 && (CollisionMatrix[a] & (1u << b)) && (CollisionMatrix[b] & (1u << a));
    }
    void PhysicsSettings::Validate()
    {
        const auto check = [](bool valid, const char* name) {
            if (!valid)
                throw std::invalid_argument(std::string("Invalid ") + name);
        };
        check(FixedTimeStep >= 1e-6 && FixedTimeStep <= 1, "FixedTimeStep");
        check(MaxSubStepsPerFrame != 0, "MaxSubStepsPerFrame");
        check(SolverPositionIterations && SolverPositionIterations <= 255, "SolverPositionIterations");
        check(SolverVelocityIterations && SolverVelocityIterations <= 255, "SolverVelocityIterations");
        check(std::isfinite(Gravity.x) && std::isfinite(Gravity.y) && std::isfinite(Gravity.z), "Gravity");
        check(std::isfinite(BounceThreshold) && BounceThreshold >= 0, "BounceThreshold");
        check(std::isfinite(SleepThreshold) && SleepThreshold >= 0, "SleepThreshold");
        check(WorkerThreads <= 64, "WorkerThreads");
        check(MaxContactsPerPair && MaxContactsPerPair <= 4096, "MaxContactsPerPair");
        const auto& material = DefaultMaterial;
        check(std::isfinite(material.StaticFriction) && material.StaticFriction >= 0, "DefaultMaterial.StaticFriction");
        check(std::isfinite(material.DynamicFriction) && material.DynamicFriction >= 0,
              "DefaultMaterial.DynamicFriction");
        check(material.Restitution >= 0 && material.Restitution <= 1, "DefaultMaterial.Restitution");
        check(uint32_t(material.FrictionCombine) <= 3, "DefaultMaterial.FrictionCombine");
        check(uint32_t(material.RestitutionCombine) <= 3, "DefaultMaterial.RestitutionCombine");
        check((uint32_t(DebugDraw) & ~31u) == 0, "DebugDraw");
        for (uint32_t a = 0; a < 32; ++a)
            for (uint32_t b = a; b < 32; ++b)
                SetLayerCollision(a, b, LayersCollide(a, b));
    }
} // namespace Kans
