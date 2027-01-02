#pragma once
#include <glm/glm.hpp>

namespace Kans
{
    struct SurfaceSample
    {
        glm::vec3 Position {0}, Normal {0};
        void Add(glm::vec3 position, glm::vec3 normal, float weight)
        {
            Position += position * weight;
            Normal += normal * weight;
        }
    };
}
