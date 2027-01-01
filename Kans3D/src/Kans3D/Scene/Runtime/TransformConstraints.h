#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <functional>
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include "Kans3D/Core/UUID.h"

namespace YAML
{
    class Node;
}
namespace Kans
{
    class MeshAsset;
    struct SkinningPose;
    struct SurfaceAnchorComponent
    {
        UUID Mesh = 0;
        uint32_t Section = 0, Triangle = 0;
        uint64_t Topology = 0;
        glm::vec3 Barycentric {1,0,0}, Rest {0}, Offset {0};
        float PositionWeight = 1, RotationWeight = 1, OffsetWeight = 1;
        bool Smooth = false;
        void RemapEntities(const std::function<uint64_t(uint64_t)>& remap) { Mesh = remap(Mesh); }
        bool operator==(const SurfaceAnchorComponent& b) const
        {
            return Mesh == b.Mesh && Section == b.Section && Triangle == b.Triangle && Topology == b.Topology &&
                   Barycentric == b.Barycentric && Rest == b.Rest && Offset == b.Offset && Smooth == b.Smooth &&
                   PositionWeight == b.PositionWeight && RotationWeight == b.RotationWeight && OffsetWeight == b.OffsetWeight;
        }
        bool operator!=(const SurfaceAnchorComponent& b) const { return !(*this == b); }
    };
    struct SurfaceFrame
    {
        glm::vec3 Position {}, Corners[3] {};
        glm::quat Rotation {1,0,0,0};
    };
    struct AnchorSurface
    {
        const MeshAsset& Asset;
        const SkinningPose* Pose = nullptr;
        glm::mat4 World {1};
        bool RestOnly = false;
        const struct MeshData* CacheFrame = nullptr;
        const struct MeshDeformation* Deformation = nullptr;
        const struct TextureData* BlendMap = nullptr;
        bool Bind(SurfaceAnchorComponent&, uint32_t triangle, glm::vec3 bary) const;
        KANS_API bool Closest(SurfaceAnchorComponent&, glm::vec3 point, const glm::vec3* rayDirection = nullptr) const;
        bool Evaluate(const SurfaceAnchorComponent&, SurfaceFrame&) const;
    };
    YAML::Node EncodeSurfaceAnchor(const SurfaceAnchorComponent&);
    SurfaceAnchorComponent DecodeSurfaceAnchor(const YAML::Node&);

    // Shared source model for entity transform constraints. Offset is in joint/target space.
    struct TransformConstraintSource
    {
        UUID        Entity = 0;
        float       Weight = 1;
        std::string Joint;
        glm::vec3   Offset {0};
    };
    KANS_API bool operator==(const TransformConstraintSource&, const TransformConstraintSource&);
    // Source IDs are scoped to the bound component. Duplicating a binding preserves its local IDs.
    // Legacy scenes and timeline assets load independently, so both migrate slot N to the same ID.
    inline UUID LegacyParentSourceID(size_t slot) { return UUID(0xca30000000000000ULL + slot); }
    struct ParentSource : TransformConstraintSource
    {
        glm::quat Rotation {1, 0, 0, 0};
        UUID ID {};
        bool      operator==(const ParentSource& b) const
        {
            return static_cast<const TransformConstraintSource&>(*this) ==
                       static_cast<const TransformConstraintSource&>(b) &&
                   Rotation == b.Rotation && ID == b.ID;
        }
    };
    struct MultiParentConstraintComponent
    {
        std::vector<ParentSource> Sources;
        bool                      Active = true, MaintainOffset = true;
        float                     Weight = 1;
        glm::bvec3                PositionAxes {true}, RotationAxes {true};
        size_t FindSource(UUID id) const
        {
            for (size_t i = 0; i < Sources.size(); ++i)
                if (Sources[i].ID == id)
                    return i;
            return Sources.size();
        }
        void                      RemapEntities(const std::function<uint64_t(uint64_t)>&);
        bool                      operator==(const MultiParentConstraintComponent&) const;
        bool                      operator!=(const MultiParentConstraintComponent& b) const { return !(*this == b); }
    };
    YAML::Node                     EncodeMultiParentConstraint(const MultiParentConstraintComponent&);
    MultiParentConstraintComponent DecodeMultiParentConstraint(const YAML::Node&);
    enum class ConstraintAxis : uint32_t
    {
        PositiveX,
        PositiveY,
        PositiveZ,
        NegativeX,
        NegativeY,
        NegativeZ
    };
    struct AimConstraintComponent
    {
        std::vector<TransformConstraintSource> Sources;
        bool                                   Active  = true;
        float                                  Weight  = 1;
        ConstraintAxis                         AimAxis = ConstraintAxis::NegativeZ, UpAxis = ConstraintAxis::PositiveY;
        glm::vec3                              WorldUp {0, 1, 0};
        UUID      UpObject      = 0; // If present, WorldUp is a direction in this object's space.
        bool      LimitsEnabled = false;
        glm::vec3 MinRotation {-180},
            MaxRotation {180};     // Degrees: X tilt, Y pan, Z roll (YXZ), relative to authored rotation.
        float MaxAngularSpeed = 0; // Degrees/s; zero is unlimited. Seek/zero delta samples statelessly.
        void  RemapEntities(const std::function<uint64_t(uint64_t)>&);
    };
    glm::vec3              ConstraintAxisVector(ConstraintAxis);
    KANS_API bool          operator==(const AimConstraintComponent&, const AimConstraintComponent&);
    bool                   operator!=(const AimConstraintComponent&, const AimConstraintComponent&);
    YAML::Node             EncodeAimConstraint(const AimConstraintComponent&);
    AimConstraintComponent DecodeAimConstraint(const YAML::Node&);
} // namespace Kans
