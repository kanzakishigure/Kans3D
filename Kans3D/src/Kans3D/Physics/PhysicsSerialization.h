#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <yaml-cpp/yaml.h>
#include "Kans3D/Animation/SpringBoneComponent.h"
#include "Cloth/ClothComponent.h"
#include "Scene/PhysicsComponents.h"
#include "Ragdoll/RagdollComponent.h"
#include "Scene/VehicleComponent.h"
namespace Kans::PhysicsYaml
{
    KANS_API YAML::Node Encode(const VehicleComponent&);
    KANS_API void       Decode(const YAML::Node&, VehicleComponent&);
    KANS_API YAML::Node Encode(const RagdollComponent&);
    KANS_API void       Decode(const YAML::Node&, RagdollComponent&);
    KANS_API YAML::Node Encode(const ClothComponent&);
    KANS_API void       Decode(const YAML::Node&, ClothComponent&);
    KANS_API YAML::Node Encode(const SpringBoneComponent&);
    KANS_API void       Decode(const YAML::Node&, SpringBoneComponent&);
    KANS_API YAML::Node Encode(const MotionColliderComponent&);
    KANS_API void       Decode(const YAML::Node&, MotionColliderComponent&);
    KANS_API YAML::Node Encode(const CharacterControllerComponent&);
    KANS_API void       Decode(const YAML::Node&, CharacterControllerComponent&);
    void       ValidateJoint(const JointComponent&);
    KANS_API YAML::Node Encode(const JointComponent&);
    KANS_API void       Decode(const YAML::Node&, JointComponent&);
    KANS_API YAML::Node Encode(const RigidBodyComponent&);
    KANS_API void       Decode(const YAML::Node&, RigidBodyComponent&);
    KANS_API YAML::Node Encode(const BoxColliderComponent&);
    KANS_API void       Decode(const YAML::Node&, BoxColliderComponent&);
    KANS_API YAML::Node Encode(const SphereColliderComponent&);
    KANS_API void       Decode(const YAML::Node&, SphereColliderComponent&);
    KANS_API YAML::Node Encode(const CapsuleColliderComponent&);
    KANS_API void       Decode(const YAML::Node&, CapsuleColliderComponent&);
    KANS_API YAML::Node Encode(const MeshColliderComponent&);
    KANS_API void       Decode(const YAML::Node&, MeshColliderComponent&);
    KANS_API YAML::Node Encode(const ForceFieldComponent&);
    KANS_API void       Decode(const YAML::Node&, ForceFieldComponent&);
    KANS_API YAML::Node Encode(const WindZoneComponent&);
    KANS_API void       Decode(const YAML::Node&, WindZoneComponent&);
    KANS_API YAML::Node Encode(const PhysicsSettings&);
    KANS_API void       Decode(const YAML::Node&, PhysicsSettings&);
} // namespace Kans::PhysicsYaml
