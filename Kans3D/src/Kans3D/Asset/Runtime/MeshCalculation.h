#pragma once
#include <cstddef>
#include <vector>
#include <glm/glm.hpp>

namespace Kans
{
    struct MeshData;
    // Scratch belongs to the producer. Published revisions never point into these arrays.
    struct MeshCalculation
    {
        std::vector<size_t>     Order, Membership;
        std::vector<glm::dvec3> Sums;
        std::vector<glm::vec3>  Tangents, Bitangents;
    };
    void GenerateSmoothNormals(MeshData&, MeshCalculation&);
    void GenerateMeshTangents(MeshData&, MeshCalculation&);
} // namespace Kans
