#pragma once
#include "Kans3D/Core/Base/Api.h"

#include <array>
#include <mutex>
#include <optional>
#include <variant>
#include <vector>
#include "Kans3D/Asset/Asset.h"
#include "Kans3D/Asset/AssetError.h"
#include "Kans3D/Core/Math/Bounds.h"

namespace Kans
{
    struct MeshVertexData
    {
        std::array<float, 3> Position {};
        std::array<float, 3> Normal {};
        std::array<float, 2> UV {};
        std::array<float, 4> Color {1, 1, 1, 1};
        std::array<float, 4> Tangent {1, 0, 0, 1};
    };

    enum class MeshVertexFormat : uint32_t
    {
        PositionNormalUVColorTangent = 1,
        Skinned                      = 2,
    };

    struct MeshSkinVertex
    {
        std::array<uint32_t, 4> Joints {};
        std::array<float, 4>    Weights {};
    };
    // Sorted sparse deltas in source mesh space. Unlisted vertices have exactly zero delta.
    struct MorphVertexDelta
    {
        uint32_t             Vertex = 0;
        std::array<float, 3> Position {}, Normal {}, Tangent {};
    };
    struct MeshMorphTarget
    {
        std::string                   Name;
        float                         DefaultWeight = 0;
        std::vector<MorphVertexDelta> Deltas;
        // Includes zero, so untouched vertices are covered as well.
        Bounds PositionBounds;
    };
    // Inserts strongest influences in descending order, preferring lower joint indices for equal weights.
    void InsertSkinInfluence(MeshSkinVertex&, uint32_t joint, float weight);
    bool NormalizeSkinWeights(MeshSkinVertex&);

    struct MeshIndexRange
    {
        uint32_t FirstIndex = 0, IndexCount = 0;
    };

    struct MeshSection
    {
        uint32_t FirstIndex = 0, IndexCount = 0, MaterialSlot = 0;
        Bounds   LocalBounds;
    };

    inline constexpr uint32_t MeshLodLimit = 4;

    struct MeshLod
    {
        std::vector<uint32_t> Indices;
        std::vector<uint32_t> SectionCounts;
        float                 Error = 0, ScreenSize = 0;
    };

    struct MeshMaterialSlot
    {
        std::string Name, ObjectKey;
        AssetID     DefaultMaterial, AuthoredMaterial;
    };

    struct MeshletRecord
    {
        uint32_t VertexOffset, TriangleByteOffset, VertexCount, TriangleCount;
    };
    struct MeshletBounds
    {
        std::array<float, 4> Sphere, Apex, AxisCutoff;
    };
    static_assert(sizeof(MeshletRecord) == 16 && sizeof(MeshletBounds) == 48);

    struct MeshletData
    {
        std::vector<MeshIndexRange> Ranges; // LOD-major, then section, in records.
        std::vector<MeshletRecord> Records;
        std::vector<uint32_t> Vertices;
        std::vector<uint8_t> Triangles;
        std::vector<MeshletBounds> Bounds;
    };

    // One geometry Product. Node instances/transforms belong to model/scene data,
    // rather than duplicating the same geometry for every source node instance.
    struct MeshData
    {
        std::vector<MeshVertexData> Vertices;
        std::vector<uint32_t>       Indices;
        // Optional welded, angle-weighted unit normals in the same space as Vertices.Normal.
        std::vector<std::array<float, 3>> SmoothNormals;
        bool                              HasSmoothNormals() const { return !SmoothNormals.empty(); }
        // Editor compatibility: first slot (or the selected legacy part view).
        // Invalid ID explicitly means no material binding.
        AssetID Material;
        // Original embedded slot, independent of the bound/remapped material.
        AssetID AuthoredMaterial;
        MeshVertexFormat              VertexFormat = MeshVertexFormat::PositionNormalUVColorTangent;
        std::vector<MeshSection>      Sections;
        std::vector<MeshMaterialSlot> MaterialSlots;
        Bounds                        LocalBounds;
        AssetID                       Skeleton;
        std::vector<MeshSkinVertex>   Skin;
        std::vector<float>            ImportedClothMaxDistance; // Optional, metres, one per render vertex.
        // Each box contains model-space bind vertices with a nonzero influence from that joint.
        std::vector<Bounds> JointBounds;
        // Source mesh -> skeleton model space. Applied once during GPU upload; base vertex bytes stay unchanged.
        glm::mat4 SkinBindTransform {1};
        std::vector<MeshMorphTarget> MorphTargets;
        std::vector<MeshLod>         Lods; // LOD1 and above, sharing the LOD0 vertices.
        MeshletData Meshlets;
        bool IsDeformed() const { return !Skin.empty() || !MorphTargets.empty(); }
        float                        UvDensity = -1.f; // UV units per mesh-space unit. Procedural data can omit it.
    };
    KANS_API MeshletData BuildMeshlets(const MeshData&, uint32_t vertexLimit = 64, uint32_t triangleLimit = 124);

    // Explicit construction helper for procedural single-material meshes. Importers
    // build their sections and bounds in source mesh space instead.
    KANS_API void                                          BuildSingleSection(MeshData& mesh);
    void                                                   GenerateSmoothNormals(MeshData& mesh);
    float                                                  ComputeMeshUvDensity(const MeshData& mesh);
    void                                                   BuildMorphBounds(MeshMorphTarget&);
    Bounds MorphedBounds(const MeshData&, const std::vector<float>& weights);
    // Import-only fallback, preserving the base mesh's authored normal offset.
    void RecomputeMorphNormals(const std::vector<MeshVertexData>&, const std::vector<uint32_t>&, MeshMorphTarget&);
    [[nodiscard]] std::variant<std::monostate, AssetError> ValidateMeshData(const MeshData& mesh);

    // CPU runtime mesh. Rendering resources are created by the renderer's asset cache.
    class MeshAsset final : public Asset
    {
    public:
        // Script-only streams are separate from the 64-byte imported vertex ABI.
        std::vector<glm::vec2> UV1;
        uint64_t               Revision     = 0;
        uint32_t               FirstChanged = 0, ChangedCount = 0;
        // Only recycle an unpublished revision without cached topology queries.
        bool      Reusable() const { return !m_Geometry && !m_Topology && m_Incident.empty(); }
        MeshData& UnpublishedGeometry() { return m_Data; }
        explicit MeshAsset(MeshData data) : m_Data(std::move(data)) {}
        MeshAsset(Ref<const MeshAsset> geometry, std::vector<MeshMaterialSlot> slots) :
            m_Geometry(std::move(geometry)), m_AliasSlots(std::move(slots))
        {}
        static AssetType GetStaticType() { return AssetType::StaticMesh; }
        AssetType        GetAssetType() const override { return GetStaticType(); }
        AssetID          GetGeometryID() const { return m_Geometry ? m_Geometry->assetID : assetID; }
        const MeshData&  GetGeometry() const { return m_Geometry ? m_Geometry->m_Data : m_Data; }
        const std::vector<MeshMaterialSlot>& GetMaterialSlots() const
        {
            return m_Geometry ? m_AliasSlots : m_Data.MaterialSlots;
        }
        KANS_API const MeshData& GetData() const;
        KANS_API uint64_t        TopologyHash() const;
        KANS_API const std::array<uint32_t, 8>& IncidentTriangles(uint32_t vertex) const;

    private:
        mutable std::once_flag m_TopologyOnce;
        mutable std::once_flag m_IncidentOnce;
        mutable std::vector<std::array<uint32_t, 8>> m_Incident;
        mutable uint64_t m_Topology = 0;
        MeshData m_Data;
        Ref<const MeshAsset>            m_Geometry;
        std::vector<MeshMaterialSlot>   m_AliasSlots;
        mutable std::once_flag          m_AliasDataOnce;
        mutable std::optional<MeshData> m_AliasData;
    };
} // namespace Kans
