#include "kspch.h"
#include "MeshData.h"
#include <meshoptimizer.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <set>
#include "MeshCalculation.h"

namespace Kans
{
    MeshletData BuildMeshlets(const MeshData& mesh, uint32_t vertexLimit, uint32_t triangleLimit)
    {
        if (vertexLimit < 3 || vertexLimit > 256 || !triangleLimit || triangleLimit > 512)
            throw std::invalid_argument("Invalid meshlet limits");
        MeshletData output;
        std::vector<glm::vec3> positions;
        positions.reserve(mesh.Vertices.size());
        for (const auto& vertex : mesh.Vertices)
        {
            const auto& p = vertex.Position;
            const glm::vec3 point(p[0], p[1], p[2]);
            positions.push_back(mesh.Skin.empty() ? point : glm::vec3(mesh.SkinBindTransform * glm::vec4(point, 1)));
        }
        std::vector<meshopt_Meshlet> clusters;
        for (size_t level = 0; level <= mesh.Lods.size(); ++level)
        {
            const auto* lod = level ? &mesh.Lods[level - 1] : nullptr;
            const auto& indices = lod ? lod->Indices : mesh.Indices;
            uint32_t start = 0;
            for (size_t section = 0; section < mesh.Sections.size(); ++section)
            {
                const auto count = lod ? lod->SectionCounts.at(section) : mesh.Sections[section].IndexCount;
                if (!lod)
                    start = mesh.Sections[section].FirstIndex;
                output.Ranges.push_back({uint32_t(output.Records.size()), 0});
                if (!count)
                    continue;
                const auto vertexBase = output.Vertices.size(), byteBase = output.Triangles.size();
                if (byteBase + count > UINT32_MAX || size_t(start) + count > indices.size() || count % 3)
                    throw std::invalid_argument("Invalid meshlet index range");
                output.Vertices.resize(vertexBase + count);
                output.Triangles.resize(byteBase + count);
                clusters.resize(meshopt_buildMeshletsBound(count, vertexLimit, triangleLimit));
                auto* vertices = output.Vertices.data() + vertexBase;
                auto* triangles = output.Triangles.data() + byteBase;
                const auto total = meshopt_buildMeshlets(clusters.data(), vertices, triangles, indices.data() + start,
                    count, &positions.front().x, positions.size(), sizeof(glm::vec3), vertexLimit, triangleLimit, 0.f);
                output.Ranges.back().IndexCount = uint32_t(total);
                size_t used = 0;
                for (size_t i = 0; i < total; ++i)
                {
                    const auto& c = clusters[i];
                    auto* v = vertices + c.vertex_offset;
                    auto* t = triangles + c.triangle_offset;
                    meshopt_optimizeMeshlet(v, t, c.triangle_count, c.vertex_count);
                    auto b = meshopt_computeMeshletBounds(v, t, c.triangle_count,
                        &positions.front().x, positions.size(), sizeof(glm::vec3));
                    // Degenerate faces can be ignored by the cone fit. Include their vertices too.
                    if (b.radius == 0)
                    {
                        // meshoptimizer returns a zero sphere at the origin for an all-degenerate cluster.
                        glm::vec3 points[256];
                        for (unsigned j = 0; j < c.vertex_count; ++j)
                            points[j] = positions[v[j]];
                        const auto sphere = meshopt_computeSphereBounds(&points[0].x, c.vertex_count,
                                                                       sizeof(glm::vec3), nullptr, 0);
                        std::copy_n(sphere.center, 3, b.center);
                        b.radius = sphere.radius;
                        b.cone_cutoff = 1;
                    }
                    float radius = b.radius;
                    for (unsigned j = 0; j < c.vertex_count; ++j)
                        radius = std::max(radius, glm::distance(positions[v[j]], glm::vec3(b.center[0], b.center[1], b.center[2])));
                    output.Bounds.push_back({{b.center[0], b.center[1], b.center[2], radius},
                        {b.cone_apex[0], b.cone_apex[1], b.cone_apex[2], 0},
                        {b.cone_axis[0], b.cone_axis[1], b.cone_axis[2], b.cone_cutoff}});
                    output.Records.push_back({uint32_t(vertexBase + c.vertex_offset),
                        uint32_t(byteBase + c.triangle_offset), c.vertex_count, c.triangle_count});
                    used += c.vertex_count;
                }
                output.Vertices.resize(vertexBase + used);
                start += count;
            }
        }
        return output;
    }

    float ComputeMeshUvDensity(const MeshData& mesh)
    {
        double positionLengthSquared = 0, uvLengthSquared = 0;
        for (size_t i = 0; i + 2 < mesh.Indices.size(); i += 3)
            for (size_t edge = 0; edge < 3; ++edge)
            {
                const auto&      a        = mesh.Vertices[mesh.Indices[i + edge]];
                const auto&      b        = mesh.Vertices[mesh.Indices[i + (edge + 1) % 3]];
                const glm::dvec3 position = glm::dvec3(a.Position[0], a.Position[1], a.Position[2]) -
                                            glm::dvec3(b.Position[0], b.Position[1], b.Position[2]);
                const glm::dvec2 uv       = glm::dvec2(a.UV[0], a.UV[1]) - glm::dvec2(b.UV[0], b.UV[1]);
                positionLengthSquared += glm::dot(position, position);
                uvLengthSquared += glm::dot(uv, uv);
            }
        const double density = positionLengthSquared > 0 ? std::sqrt(uvLengthSquared / positionLengthSquared) : 0;
        return float((std::min)(density, double((std::numeric_limits<float>::max)())));
    }
    const MeshData& MeshAsset::GetData() const
    {
        if (!m_Geometry)
            return m_Data;
        const auto& geometry = GetGeometry();
        // Preserve the complete MeshData API for callers that need geometry and its authored slots together.
        std::call_once(m_AliasDataOnce, [&] {
            const auto sameSlot = [](const auto& a, const auto& b) {
                return a.Name == b.Name && a.ObjectKey == b.ObjectKey && a.DefaultMaterial == b.DefaultMaterial &&
                       a.AuthoredMaterial == b.AuthoredMaterial;
            };
            if (!std::equal(m_AliasSlots.begin(),
                            m_AliasSlots.end(),
                            geometry.MaterialSlots.begin(),
                            geometry.MaterialSlots.end(),
                            sameSlot))
            {
                m_AliasData                   = geometry;
                m_AliasData->MaterialSlots    = m_AliasSlots;
                m_AliasData->Material         = m_AliasSlots.front().DefaultMaterial;
                m_AliasData->AuthoredMaterial = m_AliasSlots.front().AuthoredMaterial;
            }
        });
        return m_AliasData ? *m_AliasData : geometry;
    }

    void GenerateSmoothNormals(MeshData& mesh)
    {
        MeshCalculation scratch;
        GenerateSmoothNormals(mesh, scratch);
    }
    void GenerateSmoothNormals(MeshData& mesh, MeshCalculation& scratch)
    {
        // Sort only the lookup indices. Triangle accumulation stays in source order
        // and position bits still distinguish positive and negative zero.
        auto& order      = scratch.Order;
        auto& membership = scratch.Membership;
        auto& sums       = scratch.Sums;
        order.resize(mesh.Vertices.size());
        membership.resize(order.size());
        sums.clear();
        sums.reserve(order.size());
        std::iota(order.begin(), order.end(), size_t(0));
        auto compare = [&](size_t a, size_t b) {
            return std::memcmp(mesh.Vertices[a].Position.data(), mesh.Vertices[b].Position.data(), sizeof(float) * 3);
        };
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return compare(a, b) < 0; });
        for (size_t i = 0; i < order.size(); ++i)
        {
            if (!i || compare(order[i - 1], order[i]))
                sums.emplace_back(0);
            membership[order[i]] = sums.size() - 1;
        }
        for (size_t i = 0; i + 2 < mesh.Indices.size(); i += 3)
        {
            std::array<glm::dvec3, 3> p;
            for (size_t c = 0; c < 3; ++c)
            {
                const auto& v = mesh.Vertices.at(mesh.Indices[i + c]).Position;
                p[c]          = {v[0], v[1], v[2]};
            }
            const auto   cross  = glm::cross(p[1] - p[0], p[2] - p[0]);
            const double length = glm::length(cross);
            if (!(length > 0))
                continue;
            const auto normal = cross / length;
            for (size_t c = 0; c < 3; ++c)
            {
                const auto   a = p[(c + 1) % 3] - p[c], b = p[(c + 2) % 3] - p[c];
                const double angle = std::atan2(glm::length(glm::cross(a, b)), glm::dot(a, b));
                sums[membership[mesh.Indices[i + c]]] += normal * angle;
            }
        }
        mesh.SmoothNormals.resize(mesh.Vertices.size());
        for (size_t v = 0; v < mesh.Vertices.size(); ++v)
        {
            const auto sum = sums[membership[v]];
            if (glm::dot(sum, sum) <= 1e-20)
                mesh.SmoothNormals[v] = mesh.Vertices[v].Normal;
            else
            {
                const auto n          = glm::normalize(sum);
                mesh.SmoothNormals[v] = {float(n.x), float(n.y), float(n.z)};
            }
        }
    }
    void BuildMorphBounds(MeshMorphTarget& target)
    {
        target.PositionBounds = {};
        target.PositionBounds.Expand(glm::vec3(0));
        for (const auto& d : target.Deltas)
            target.PositionBounds.Expand(glm::vec3(d.Position[0], d.Position[1], d.Position[2]));
    }
    Bounds MorphedBounds(const MeshData& mesh, const std::vector<float>& weights)
    {
        Bounds result = mesh.LocalBounds;
        for (size_t t = 0; t < mesh.MorphTargets.size() && t < weights.size(); ++t)
        {
            const auto& b      = mesh.MorphTargets[t].PositionBounds;
            const auto  extent = glm::max(glm::abs(b.Min), glm::abs(b.Max)) * std::abs(weights[t]);
            result.Min -= extent;
            result.Max += extent;
        }
        return result;
    }
    void RecomputeMorphNormals(const std::vector<MeshVertexData>& vertices,
                               const std::vector<uint32_t>&       indices,
                               MeshMorphTarget&                   target)
    {
        std::vector<glm::vec3> base(vertices.size()), deformed(vertices.size()), a(vertices.size()), b(vertices.size());
        for (size_t v = 0; v < vertices.size(); ++v)
            base[v] = deformed[v] =
                glm::vec3(vertices[v].Position[0], vertices[v].Position[1], vertices[v].Position[2]);
        for (const auto& d : target.Deltas)
            deformed.at(d.Vertex) += glm::vec3(d.Position[0], d.Position[1], d.Position[2]);
        for (size_t i = 0; i + 2 < indices.size(); i += 3)
        {
            const auto x = indices[i], y = indices[i + 1], z = indices[i + 2];
            const auto n = glm::cross(base[y] - base[x], base[z] - base[x]);
            const auto m = glm::cross(deformed[y] - deformed[x], deformed[z] - deformed[x]);
            for (auto v : {x, y, z})
            {
                a[v] += n;
                b[v] += m;
            }
        }
        std::vector<MorphVertexDelta> output;
        size_t                        cursor = 0;
        for (uint32_t v = 0; v < vertices.size(); ++v)
        {
            MorphVertexDelta d;
            d.Vertex = v;
            if (cursor < target.Deltas.size() && target.Deltas[cursor].Vertex == v)
                d = target.Deltas[cursor++];
            if (glm::dot(a[v], a[v]) > 1e-20f && glm::dot(b[v], b[v]) > 1e-20f)
            {
                const auto delta = glm::normalize(b[v]) - glm::normalize(a[v]);
                d.Normal         = {delta.x, delta.y, delta.z};
            }
            if (d.Position != std::array<float, 3> {} || d.Normal != std::array<float, 3> {} ||
                d.Tangent != std::array<float, 3> {})
                output.push_back(d);
        }
        target.Deltas = std::move(output);
    }
    void InsertSkinInfluence(MeshSkinVertex& vertex, uint32_t joint, float weight)
    {
        if (!std::isfinite(weight) || weight <= 0)
            return;
        for (size_t i = 0; i < 4; ++i)
            if (weight > vertex.Weights[i] || (weight == vertex.Weights[i] && joint < vertex.Joints[i]))
            {
                for (size_t k = 3; k > i; --k)
                {
                    vertex.Joints[k]  = vertex.Joints[k - 1];
                    vertex.Weights[k] = vertex.Weights[k - 1];
                }
                vertex.Joints[i]  = joint;
                vertex.Weights[i] = weight;
                break;
            }
    }
    bool NormalizeSkinWeights(MeshSkinVertex& vertex)
    {
        double sum = 0;
        for (float w : vertex.Weights)
            sum += w;
        if (!(sum > 0) || !std::isfinite(sum))
            return false;
        for (float& w : vertex.Weights)
            w = float(w / sum);
        return true;
    }
    void BuildSingleSection(MeshData& mesh)
    {
        mesh.LocalBounds = {};
        for (const auto& vertex : mesh.Vertices)
            mesh.LocalBounds.Expand(glm::vec3(vertex.Position[0], vertex.Position[1], vertex.Position[2]));
        mesh.Sections      = {{0, static_cast<uint32_t>(mesh.Indices.size()), 0, mesh.LocalBounds}};
        mesh.MaterialSlots = {{"", "", mesh.Material, mesh.AuthoredMaterial}};
    }

    std::variant<std::monostate, AssetError> ValidateMeshData(const MeshData& mesh)
    {
        if (!mesh.ImportedClothMaxDistance.empty())
        {
            if (mesh.ImportedClothMaxDistance.size() != mesh.Vertices.size())
                return AssetError {AssetErrorCode::InvalidData, "Invalid cloth colour map size"};
            for (float v : mesh.ImportedClothMaxDistance)
                if (!std::isfinite(v) || v < 0)
                    return AssetError {AssetErrorCode::InvalidData, "Invalid cloth colour map value"};
        }

        const auto vertices = mesh.Vertices.size(), indices = mesh.Indices.size();
        if (!vertices || !indices || indices % 3 || vertices > std::numeric_limits<uint32_t>::max() ||
            indices > std::numeric_limits<uint32_t>::max())
            return AssetError {AssetErrorCode::InvalidData, "Invalid Mesh Product geometry counts"};
        if (56ull + uint64_t(vertices) * 64 + uint64_t(indices) * 4 > 512ull * 1024 * 1024)
            return AssetError {AssetErrorCode::InvalidData, "Mesh Product exceeds size limit"};
        if (mesh.Material.GetSourceID().IsValid() != (mesh.Material.GetLocalID() != 0))
            return AssetError {AssetErrorCode::InvalidData, "Partially valid mesh material identity"};
        if (mesh.AuthoredMaterial.GetSourceID().IsValid() != (mesh.AuthoredMaterial.GetLocalID() != 0))
            return AssetError {AssetErrorCode::InvalidData, "Partially valid authored mesh material identity"};
        const auto finite = [](const auto& values) {
            return std::all_of(values.begin(), values.end(), [](float value) { return std::isfinite(value); });
        };
        for (const auto& vertex : mesh.Vertices)
            if (!finite(vertex.Position) || !finite(vertex.Normal) || !finite(vertex.UV) || !finite(vertex.Color) ||
                !finite(vertex.Tangent))
                return AssetError {AssetErrorCode::InvalidData, "Non-finite Mesh Product vertex"};
        if (mesh.HasSmoothNormals())
        {
            if (mesh.SmoothNormals.size() != vertices)
                return AssetError {AssetErrorCode::InvalidData, "Invalid smooth normal stream size"};
            for (const auto& n : mesh.SmoothNormals)
            {
                const double lengthSquared = double(n[0]) * n[0] + double(n[1]) * n[1] + double(n[2]) * n[2];
                if (!finite(n) || std::abs(lengthSquared - 1) > 1e-5)
                    return AssetError {AssetErrorCode::InvalidData, "Smooth normals must be finite unit vectors"};
            }
        }
        for (const auto index : mesh.Indices)
            if (index >= vertices)
                return AssetError {AssetErrorCode::InvalidData, "Mesh Product index out of range"};
        const auto validBounds = [](const Bounds& bounds) {
            return bounds.IsValid() && std::isfinite(bounds.Min.x) && std::isfinite(bounds.Min.y) &&
                   std::isfinite(bounds.Min.z) && std::isfinite(bounds.Max.x) && std::isfinite(bounds.Max.y) &&
                   std::isfinite(bounds.Max.z);
        };
        uint64_t morphBytes = 0;
        if (!mesh.MorphTargets.empty())
        {
            std::set<std::string> morphNames;
            for (const auto& target : mesh.MorphTargets)
            {
                if (target.Name.empty() || target.Name.size() > 4096 || target.Name.find('\0') != std::string::npos ||
                    !morphNames.insert(target.Name).second || !std::isfinite(target.DefaultWeight) ||
                    !validBounds(target.PositionBounds))
                    return AssetError {AssetErrorCode::InvalidData, "Invalid morph target metadata"};
                int64_t previous = -1;
                for (const auto& d : target.Deltas)
                {
                    if (d.Vertex >= vertices || int64_t(d.Vertex) <= previous || !finite(d.Position) ||
                        !finite(d.Normal) || !finite(d.Tangent) ||
                        glm::any(glm::lessThan(glm::vec3(d.Position[0], d.Position[1], d.Position[2]),
                                               target.PositionBounds.Min)) ||
                        glm::any(glm::greaterThan(glm::vec3(d.Position[0], d.Position[1], d.Position[2]),
                                                  target.PositionBounds.Max)))
                        return AssetError {AssetErrorCode::InvalidData, "Invalid sparse morph delta"};
                    previous = d.Vertex;
                }
                morphBytes += 36 + target.Name.size() + target.Deltas.size() * 40ull;
            }
        }
        if (mesh.MorphTargets.size() > 65536 ||
            morphBytes + mesh.SmoothNormals.size() * 12ull + vertices * 64ull + indices * 4ull > 512ull * 1024 * 1024)
            return AssetError {AssetErrorCode::InvalidData, "Morph Product exceeds size limit"};
        if (mesh.VertexFormat == MeshVertexFormat::Skinned)
        {
            if (!mesh.Skeleton.IsValid() || mesh.Skin.size() != vertices || mesh.JointBounds.empty() ||
                mesh.JointBounds.size() > 65536)
                return AssetError {AssetErrorCode::InvalidData, "Invalid skin stream or skeleton"};
            for (int c = 0; c < 4; ++c)
                for (int r = 0; r < 4; ++r)
                    if (!std::isfinite(mesh.SkinBindTransform[c][r]))
                        return AssetError {AssetErrorCode::InvalidData, "Non-finite mesh bind transform"};
            if (std::abs(glm::determinant(mesh.SkinBindTransform)) < 1e-12f)
                return AssetError {AssetErrorCode::InvalidData, "Singular mesh bind transform"};
            for (const auto& box : mesh.JointBounds)
                if (box.IsValid() && !validBounds(box))
                    return AssetError {AssetErrorCode::InvalidData, "Invalid joint bounds"};
            for (const auto& skin : mesh.Skin)
            {
                double sum = 0;
                for (size_t k = 0; k < 4; ++k)
                {
                    if (skin.Joints[k] >= mesh.JointBounds.size() || !std::isfinite(skin.Weights[k]) ||
                        skin.Weights[k] < 0)
                        return AssetError {AssetErrorCode::InvalidData, "Invalid skin influence"};
                    sum += skin.Weights[k];
                }
                if (std::abs(sum - 1) > 1e-5)
                    return AssetError {AssetErrorCode::InvalidData, "Skin weights must sum to one"};
            }
        }
        else if (!mesh.Skin.empty() || mesh.Skeleton.IsValid() || !mesh.JointBounds.empty())
            return AssetError {AssetErrorCode::InvalidData, "Static mesh contains skin data"};
        if ((mesh.VertexFormat != MeshVertexFormat::PositionNormalUVColorTangent &&
             mesh.VertexFormat != MeshVertexFormat::Skinned) ||
            mesh.Sections.empty() || mesh.MaterialSlots.empty() || !validBounds(mesh.LocalBounds) ||
            mesh.Sections.size() > 1000000 || mesh.MaterialSlots.size() > 1000000)
            return AssetError {AssetErrorCode::InvalidData, "Invalid Mesh Product format, sections or bounds"};
        uint64_t size = 56ull + mesh.SmoothNormals.size() * 12ull + vertices * 64ull + indices * 4ull +
                        mesh.Sections.size() * 36ull;
        for (const auto& slot : mesh.MaterialSlots)
        {
            if (slot.Name.size() > 4096 || slot.ObjectKey.size() > 4096 || slot.Name.find('\0') != std::string::npos ||
                slot.ObjectKey.find('\0') != std::string::npos ||
                slot.DefaultMaterial.GetSourceID().IsValid() != (slot.DefaultMaterial.GetLocalID() != 0) ||
                slot.AuthoredMaterial.GetSourceID().IsValid() != (slot.AuthoredMaterial.GetLocalID() != 0))
                return AssetError {AssetErrorCode::InvalidData, "Invalid Mesh Product material slot"};
            size += 40 + slot.Name.size() + slot.ObjectKey.size();
        }
        if (size > 512ull * 1024 * 1024)
            return AssetError {AssetErrorCode::InvalidData, "Mesh Product exceeds size limit"};
        uint64_t end = 0;
        for (const auto& section : mesh.Sections)
        {
            if (!section.IndexCount || section.IndexCount % 3 || section.FirstIndex != end ||
                uint64_t(section.FirstIndex) + section.IndexCount > indices ||
                section.MaterialSlot >= mesh.MaterialSlots.size() || !validBounds(section.LocalBounds) ||
                glm::any(glm::lessThan(section.LocalBounds.Min, mesh.LocalBounds.Min)) ||
                glm::any(glm::greaterThan(section.LocalBounds.Max, mesh.LocalBounds.Max)))
                return AssetError {AssetErrorCode::InvalidData, "Invalid Mesh Product section range, slot or bounds"};
            end += section.IndexCount;
        }
        if (end != indices)
            return AssetError {AssetErrorCode::InvalidData, "Mesh Product sections do not cover indices"};
        if (mesh.Lods.size() >= MeshLodLimit || (!mesh.Lods.empty() && !mesh.MorphTargets.empty()))
            return AssetError {AssetErrorCode::InvalidData, "Invalid mesh LOD chain"};
        const MeshLod* previous = nullptr;
        for (const auto& lod : mesh.Lods)
        {
            if (!std::isfinite(lod.Error) || lod.Error < (previous ? previous->Error : 0.f) ||
                !std::isfinite(lod.ScreenSize) || lod.ScreenSize <= 0.f || lod.ScreenSize > 1.f ||
                (previous && lod.ScreenSize >= previous->ScreenSize) ||
                lod.SectionCounts.size() != mesh.Sections.size() ||
                lod.Indices.size() >= (previous ? previous->Indices.size() : indices))
                return AssetError {AssetErrorCode::InvalidData, "Invalid mesh LOD metadata"};
            size_t count = 0;
            for (size_t section = 0; section < lod.SectionCounts.size(); ++section)
            {
                const auto sectionCount = lod.SectionCounts[section];
                if (!sectionCount || sectionCount % 3 ||
                    sectionCount > (previous ? previous->SectionCounts[section] : mesh.Sections[section].IndexCount))
                    return AssetError {AssetErrorCode::InvalidData, "Invalid mesh LOD section range"};
                count += sectionCount;
            }
            if (count != lod.Indices.size() ||
                std::any_of(lod.Indices.begin(), lod.Indices.end(), [&](auto index) { return index >= vertices; }))
                return AssetError {AssetErrorCode::InvalidData, "Invalid mesh LOD indices"};
            size += 12 + (lod.SectionCounts.size() + lod.Indices.size()) * 4ull;
            previous = &lod;
        }
        if (size > 512ull * 1024 * 1024)
            return AssetError {AssetErrorCode::InvalidData, "Mesh Product exceeds size limit"};
        if (!mesh.Lods.empty())
        {
            std::vector<uint32_t>                verticesBySection(vertices);
            std::array<size_t, MeshLodLimit - 1> offsets {};
            for (size_t i = 0; i < mesh.Sections.size(); ++i)
            {
                const auto& section = mesh.Sections[i];
                for (size_t j = 0; j < section.IndexCount; ++j)
                    verticesBySection[mesh.Indices[section.FirstIndex + j]] = uint32_t(i + 1);
                for (size_t level = 0; level < mesh.Lods.size(); ++level)
                {
                    const auto& lod       = mesh.Lods[level];
                    const auto  endOffset = offsets[level] + lod.SectionCounts[i];
                    for (; offsets[level] < endOffset; ++offsets[level])
                        if (verticesBySection[lod.Indices[offsets[level]]] != i + 1)
                            return AssetError {AssetErrorCode::InvalidData, "LOD index leaves its source section"};
                }
            }
        }
        return std::monostate {};
    }
} // namespace Kans
