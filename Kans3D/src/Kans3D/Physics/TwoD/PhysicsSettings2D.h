#pragma once
#include <array>
#include <cstdint>
#include <glm/vec2.hpp>
namespace Kans
{
    struct PhysicsSettings2D
    {
        glm::vec2                Gravity {0, -9.81f};
        bool                     XZ = false;
        std::array<uint32_t, 32> CollisionMatrix;
        PhysicsSettings2D() { CollisionMatrix.fill(UINT32_MAX); }
        bool operator==(const PhysicsSettings2D& b) const
        {
            return Gravity == b.Gravity && XZ == b.XZ && CollisionMatrix == b.CollisionMatrix;
        }
        void SetLayerCollision(unsigned a, unsigned b, bool enabled)
        {
            if (a >= 32 || b >= 32)
                return;
            auto set = [&](unsigned i, unsigned j) {
                if (enabled)
                    CollisionMatrix[i] |= 1u << j;
                else
                    CollisionMatrix[i] &= ~(1u << j);
            };
            set(a, b);
            set(b, a);
        }
    };
} // namespace Kans
