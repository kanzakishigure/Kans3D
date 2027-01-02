#include "kspch.h"
#include "SceneSerializer.h"
#include <algorithm>
#include <map>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include "Kans3D/Scene/Components/SortingOrder.h"
#include <cmath>
#include <set>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Animation/DeformationProduct.h"
#include "Kans3D/Physics/PhysicsSerialization.h"
#include "Kans3D/Scene/Prefab/AuthoredPrefab.h"
#include "Kans3D/Scene/Components/ComponentRegistry.h"
#include "Kans3D/Scene/Entity.h"
#include "SceneAssetReferences.h"
#include "SceneSnapshot.h"
#include "SceneComponentYaml.h"
#include "SceneLightingYaml.h"

namespace Kans
{
    using namespace SceneYaml;

    namespace SceneYaml
    {
        static YAML::Node  EncodeModel(const ProductModelComponent& component)
        {
            auto valid = ValidateProductModelComponent(component);
            if (auto error = std::get_if<AssetError>(&valid))
                throw std::runtime_error(error->Message);
            YAML::Node node;
            node["Model"]     = IdentityText(component.Model);
            node["Overrides"] = YAML::Node(YAML::NodeType::Sequence);
            for (const auto& item : component.Overrides)
            {
                YAML::Node value;
                value["Authored"]    = IdentityText(item.Authored);
                value["Replacement"] = IdentityText(item.Replacement);
                node["Overrides"].push_back(value);
            }
            return node;
        }
        ProductModelComponent DecodeModel(const YAML::Node& node)
        {
            // DrawUniforms was written by an earlier format and is ignored.
            Keys(node, {"Model", "Overrides", "DrawUniforms"});
            ProductModelComponent result;
            result.Model   = Identity(node["Model"]);
            auto overrides = node["Overrides"];
            Require(overrides.IsSequence() && overrides.size() <= 64, "Invalid Scene Material overrides");
            for (const auto& value : overrides)
            {
                Keys(value, {"Authored", "Replacement"});
                result.Overrides.push_back({Identity(value["Authored"]), Identity(value["Replacement"])});
            }
            auto valid = ValidateProductModelComponent(result);
            if (auto error = std::get_if<AssetError>(&valid))
                throw std::runtime_error(error->Message);
            return result;
        }
        static Mobility DecodeMobility(const YAML::Node& value)
        {
            if (!value)
                return Mobility::Movable;
            const auto name = Text(value);
            Require(name == "Static" || name == "Movable", "Invalid mobility");
            return name == "Static" ? Mobility::Static : Mobility::Movable;
        }
        YAML::Node EncodeTransform(const TransformComponent& transform)
        {
            YAML::Node value;
            value["Position"] = Vector(transform.Position, 3);
            value["Rotation"] = Vector(transform.Rotation, 3);
            value["Scale"]    = Vector(transform.Scale, 3);
            if (transform.RenderLayers)
                value["RenderLayers"] = transform.RenderLayers;
            if (transform.CastWhenHidden)
                value["CastWhenHidden"] = true;
            if (transform.SortingLayer != 0)
                value["SortingLayer"] = transform.SortingLayer;
            if (transform.SortingOrder != 0)
                value["SortingOrder"] = transform.SortingOrder;
            if (transform.SortingGroup != false)
                value["SortingGroup"] = transform.SortingGroup;
            if (transform.SortByCentre != false)
                value["SortByCentre"] = transform.SortByCentre;
            if (transform.SortingOverride != 0)
                value["SortingOverride"] = transform.SortingOverride;
            if (transform.MaskInteraction != 0)
                value["MaskInteraction"] = transform.MaskInteraction;
            if (transform.SortingAxis != glm::vec3(0, 1, 0))
                value["SortingAxis"] = Vector(transform.SortingAxis, 3);
            if (transform.RenderMobility == Mobility::Static)
                value["Mobility"] = "Static";
            // Preserve an imported matrix without a TRS round trip.
            if (transform.ImportedMatrix)
            {
                const auto matrix = transform.GetTransform();
                for (size_t c = 0; c < 4; ++c)
                    for (size_t r = 0; r < 4; ++r)
                        value["Matrix"].push_back(matrix[c][r]);
            }
            return value;
        }
        TransformComponent DecodeTransform(const YAML::Node& value)
        {
            Keys(value,
                 {"Position",
                  "Rotation",
                  "Scale",
                  "Matrix",
                  "Mobility",
                  "RenderLayers",
                  "CastWhenHidden",
                  "SortingLayer",
                  "SortingOrder",
                  "SortingGroup",
                  "SortByCentre",
                  "SortingOverride",
                  "MaskInteraction",
                  "SortingAxis"});
            TransformComponent result {Vec3(value["Position"]), Vec3(value["Rotation"]), Vec3(value["Scale"])};
            result.RenderMobility = DecodeMobility(value["Mobility"]);
            result.RenderLayers   = value["RenderLayers"].as<uint32_t>(0);
            result.CastWhenHidden = value["CastWhenHidden"].as<bool>(false);
            result.SortingLayer    = value["SortingLayer"].as<uint32_t>(0);
            result.SortingOrder    = value["SortingOrder"].as<int>(0);
            result.SortingGroup    = value["SortingGroup"].as<bool>(false);
            result.SortByCentre    = value["SortByCentre"].as<bool>(false);
            result.SortingOverride = value["SortingOverride"].as<int>(0);
            result.MaskInteraction = value["MaskInteraction"].as<int>(0);
            if (value["SortingAxis"])
                result.SortingAxis = Vec3(value["SortingAxis"]);
            if (const auto matrix = value["Matrix"])
            {
                Require(matrix.IsSequence() && matrix.size() == 16, "Invalid transform matrix");
                glm::mat4 decoded;
                for (size_t c = 0; c < 4; ++c)
                    for (size_t r = 0; r < 4; ++r)
                        decoded[c][r] = Number(matrix[c * 4 + r]);
                result.ImportedMatrix   = decoded;
                result.ImportedPosition = result.Position;
                result.ImportedRotation = result.Rotation;
                result.ImportedScale    = result.Scale;
            }
            return result;
        }

        // A YAML tag keeps the original scalar format readable by older projects.
        void
        WritePluginComponent(YAML::Node row, const std::string& name, const std::string& owner, const std::string& text)
        {
            YAML::Node value(text);
            if (!owner.empty())
                value.SetTag("kans:" + owner);
            // Keep the scalar format unless two different owners use the same component name.
            auto slot = row["PluginComponents"][name];
            if (!slot)
                slot = value;
            else
            {
                if (slot.IsScalar())
                {
                    auto previous = YAML::Clone(slot);
                    slot = YAML::Node(YAML::NodeType::Sequence);
                    slot.push_back(previous);
                }
                slot.push_back(value);
            }
        }

        // Use the ordinary entity codec so component fields and validation stay identical.
        static YAML::Node EncodePartComponents(const EntitySnapshot& edits, Ref<Scene>& scratch)
        {
            if (!scratch)
                scratch = CreateRef<Scene>();
            auto part = scratch->CreateEntity("Part");
            VisitPrefabComponents([&](const char*, auto member) {
                const auto& slot = edits.*member;
                using T = typename std::decay_t<decltype(slot)>::value_type;
                if (slot)
                    part.AddComponent<T>(*slot);
            });
            if (edits.MissingPlugins)
                part.AddComponent<MissingPluginComponents>(*edits.MissingPlugins);
            auto row = SceneSerializer::SerializeRow(part);
            // DestroyEntity stops playback, which a copied Timeline player can share with the source.
            if (part.HasComponent<TimelinePlayerComponent>())
                part.GetComponent<TimelinePlayerComponent>().Player.reset();
            scratch->DestroyEntity(part);
            row.remove("Entity");
            row.remove("TagComponent");
            row.remove("TransformComponent");
            const auto& entries = ComponentRegistry::Runtime().Entries();
            for (const auto& [name, text] : edits.PluginComponents)
            {
                auto it = std::find_if(
                    entries.begin(), entries.end(), [&name = name](const auto& entry) { return entry.Name == name; });
                if (it != entries.end() && !it->SceneKey.empty())
                    row[it->SceneKey] = YAML::Load(text);
                else
                    WritePluginComponent(row, name, it == entries.end() ? "" : it->PluginModule, text);
            }
            return row;
        }

        static bool PartComponentKey(const std::string& key)
        {
            bool known = false;
            VisitPrefabComponents([&](const char* name, auto) { known |= key == name; });
            for (const auto& entry : ComponentRegistry::Runtime().Entries())
                known |= !entry.SceneKey.empty() && entry.SceneKey == key;
            return known;
        }

        YAML::Node PartDocument(const YAML::Node& fields)
        {
            Require(fields.IsMap(), "Invalid part components");
            YAML::Node row;
            row["Entity"] = 1;
            row["TagComponent"]["Tag"] = "Part";
            row["TransformComponent"] = EncodeTransform(TransformComponent {});
            for (const auto& pair : fields)
            {
                const auto key = Text(pair.first);
                Require(PartComponentKey(key) || key == "PluginComponents", "Unknown part component");
                // Keep the scratch row independent of the full document's YAML arena.
                row[key] = YAML::Clone(pair.second);
            }
            YAML::Node document;
            document["Version"] = 1;
            document["Scene"] = "Part";
            document["Entities"].push_back(row);
            document["PostProcess"] = YAML::Node(YAML::NodeType::Map);
            return document;
        }

        using OverrideMap = std::map<std::string, PrefabNodeOverride>;

        static YAML::Node EncodeOverrides(const OverrideMap& overrides, unsigned depth, Ref<Scene>& scratch)
        {
            Require(depth <= 64 && overrides.size() <= 65536, "Too many or too deeply nested prefab overrides");
            YAML::Node list(YAML::NodeType::Sequence);
            for (const auto& [key, change] : overrides)
            {
                Require(!key.empty() && key.size() <= 4096, "Invalid prefab node key");
                if (change.Empty())
                    continue;
                YAML::Node item;
                item["Node"]    = key;
                item["Removed"] = change.Removed;
                for (const auto& field : change.Fields)
                {
                    YAML::Node edit;
                    edit["Path"] = field.Path;
                    if (field.Value.empty())
                        edit["Erase"] = true;
                    else
                        edit["Value"] = YAML::Load(field.Value);
                    if (field.Added)
                        edit["Added"] = true;
                    item["Fields"].push_back(edit);
                }
                if (change.Components)
                    item["Components"] = EncodePartComponents(*change.Components, scratch);
                if (!change.RemovedComponents.empty())
                    item["RemovedComponents"] = change.RemovedComponents;
                if (change.RemovedScripts)
                    item["RemovedScripts"] = *change.RemovedScripts;
                if (!change.Nested.empty())
                    item["Nested"] = EncodeOverrides(change.Nested, depth + 1, scratch);
                if (change.RenderCustomDepth)
                    item["RenderCustomDepth"] = *change.RenderCustomDepth;
                if (change.CustomStencil)
                    item["CustomStencil"] = uint32_t(*change.CustomStencil);
                if (change.Deformation)
                    item["Deformation"] = EncodeDeformation(*change.Deformation);
                if (change.CullScreenSize)
                    item["CullScreenSize"] = *change.CullScreenSize;
                if (change.RigidBody)
                    item["RigidBodyComponent"] = PhysicsYaml::Encode(*change.RigidBody);
                if (change.BoxCollider)
                    item["BoxColliderComponent"] = PhysicsYaml::Encode(*change.BoxCollider);
                if (change.SphereCollider)
                    item["SphereColliderComponent"] = PhysicsYaml::Encode(*change.SphereCollider);
                if (change.CapsuleCollider)
                    item["CapsuleColliderComponent"] = PhysicsYaml::Encode(*change.CapsuleCollider);
                if (change.MeshCollider)
                    item["MeshColliderComponent"] = PhysicsYaml::Encode(*change.MeshCollider);
                if (change.CharacterController)
                    item["CharacterControllerComponent"] = PhysicsYaml::Encode(*change.CharacterController);
                if (change.Joint)
                    item["JointComponent"] = PhysicsYaml::Encode(*change.Joint);
                if (change.ReflectionProbe)
                    item["ReflectionProbeComponent"] = EncodeProbe(*change.ReflectionProbe);
                if (change.Volume)
                    item["VolumeComponent"] = EncodeRegion(*change.Volume);
                if (change.IrradianceVolume)
                    item["IrradianceVolumeComponent"] = EncodeVolume(*change.IrradianceVolume);
                if (change.GlobalWind)
                    item["WindZoneComponent"] = PhysicsYaml::Encode(*change.GlobalWind);
                if (change.Scripts)
                    item["ScriptComponent"] = EncodeScripts(*change.Scripts);
                if (change.MusicSet)
                    item["MusicSetPlayerComponent"] = EncodeMusicSet(*change.MusicSet);
                if (change.AudioSource)
                    item["AudioSourceComponent"] = EncodeAudioSource(*change.AudioSource);
                if (change.AudioReverbZone)
                    item["AudioReverbZoneComponent"] = EncodeAudioReverbZone(*change.AudioReverbZone);
                if (change.ForceField)
                    item["ForceFieldComponent"] = PhysicsYaml::Encode(*change.ForceField);
                if (change.Ragdoll)
                    item["RagdollComponent"] = PhysicsYaml::Encode(*change.Ragdoll);
                if (change.Particles)
                    item["ParticleSystemComponent"] = EncodeParticleSystem(*change.Particles);
                if (change.Vehicle)
                    item["VehicleComponent"] = PhysicsYaml::Encode(*change.Vehicle);
                if (change.MotionCollider)
                    item["MotionColliderComponent"] = PhysicsYaml::Encode(*change.MotionCollider);
                if (change.AimConstraint)
                    item["AimConstraintComponent"] = EncodeAimConstraint(*change.AimConstraint);
                if (change.MultiParentConstraint)
                    item["MultiParentConstraintComponent"] = EncodeMultiParentConstraint(*change.MultiParentConstraint);
                if (change.SurfaceAnchor)
                    item["SurfaceAnchorComponent"] = EncodeSurfaceAnchor(*change.SurfaceAnchor);
                if (change.IK)
                    item["IKComponent"] = EncodeIKComponent(*change.IK);
                if (change.PoseDrivers)
                    item["PoseDriverComponent"] = EncodePose(*change.PoseDrivers);
                if (change.SpringBone)
                    item["SpringBoneComponent"] = PhysicsYaml::Encode(*change.SpringBone);
                if (change.GeometryCache)
                    item["GeometryCacheComponent"] = EncodeGeometry(*change.GeometryCache);
                if (change.Cloth)
                    item["ClothComponent"] = PhysicsYaml::Encode(*change.Cloth);
                if (change.UIScreen)
                    item["UIScreen"] = EncodeUIScreen(*change.UIScreen);
                if (change.UIWorld)
                    item["UIWorld"] = EncodeUIWorld(*change.UIWorld);
                if (change.LocalTransform)
                    item["Transform"] = EncodeTransform(*change.LocalTransform);
                item["Materials"] = YAML::Node(YAML::NodeType::Sequence);
                for (const auto& [slot, material] : change.Materials)
                {
                    Require(slot < 65536, "Prefab material slot limit");
                    YAML::Node binding;
                    binding["Slot"]     = slot;
                    binding["Material"] = IdentityText(material);
                    item["Materials"].push_back(binding);
                }
                list.push_back(item);
            }
            return list;
        }
        YAML::Node EncodePrefab(const PrefabInstanceComponent& prefab, Ref<Scene>& scratch)
        {
            YAML::Node value;
            if (prefab.Authored)
                value["Kind"] = "Authored";
            value["Prefab"]    = IdentityText(prefab.Prefab);
            value["DrawOrder"] = prefab.SubmissionOrder;
            if (prefab.SceneryMobility == Mobility::Static)
                value["SceneryMobility"] = "Static";
            value["Overrides"] = EncodeOverrides(prefab.Overrides, 0, scratch);
            if (prefab.LegacyPending)
                value["LegacyPending"] = EncodeModel(*prefab.LegacyPending);
            return value;
        }
        static OverrideMap DecodeOverrides(const YAML::Node& overrides, unsigned depth, const PartDecoder& decodePart)
        {
            OverrideMap result;
            Require(depth <= 64 && overrides.IsSequence() && overrides.size() <= 65536, "Invalid prefab overrides");
            for (const auto& item : overrides)
            {
                Keys(item,
                     {"Node",
                      "Removed", "Fields", "Components", "RemovedComponents", "RemovedScripts", "Nested",
                      "Transform",
                      "Materials",
                      "RenderCustomDepth",
                      "CustomStencil",
                      "Deformation",
                      "CullScreenSize",
                      "RigidBodyComponent",
                      "BoxColliderComponent",
                      "SphereColliderComponent",
                      "CapsuleColliderComponent",
                      "MeshColliderComponent",
                      "ReflectionProbeComponent",
                      "VolumeComponent",
                      "IrradianceVolumeComponent",
                      "WindZoneComponent",
                      "AudioSourceComponent",
                      "ScriptComponent",
                      "MusicSetPlayerComponent",
                      "AudioReverbZoneComponent",
                      "ForceFieldComponent",
                      "RagdollComponent",
                      "ParticleSystemComponent",
                      "VehicleComponent",
                      "MotionColliderComponent",
                      "GeometryCacheComponent",
                      "ClothComponent",
                      "AimConstraintComponent",
                      "MultiParentConstraintComponent",
                      "SurfaceAnchorComponent",
                      "SpringBoneComponent",
                      "IKComponent",
                      "PoseDriverComponent",
                      "CharacterControllerComponent",
                      "JointComponent",
                      "UIScreen",
                      "UIWorld"});
                const auto key = Text(item["Node"]);
                Require(!key.empty() && !result.count(key), "Duplicate/empty prefab override key");
                auto& change = result[key];
                if (const YAML::Node edits = item["Fields"])
                {
                    Require(edits.IsSequence() && edits.size() <= 65536, "Invalid prefab field list");
                    std::set<std::vector<std::string>> seen;
                    for (const YAML::Node edit : edits)
                    {
                        Keys(edit, {"Path", "Value", "Erase", "Added"});
                        auto path = edit["Path"].as<std::vector<std::string>>();
                        Require(!path.empty() && path.size() <= 256 && seen.insert(path).second,
                                "Repeated or invalid prefab field path");
                        const bool erase = edit["Erase"].as<bool>(false);
                        const bool added = edit["Added"].as<bool>(false);
                        Require(erase != bool(edit["Value"]) && !(erase && added), "Invalid prefab edit");
                        Require(path.front() != "Entity" && path.front() != "Parent" &&
                                    path.front() != "PrefabInstanceComponent" &&
                                    path.front() != "PrefabOwnedComponent" && path.front() != "PrefabParent",
                                "Cannot change prefab ownership");
                        change.Fields.push_back(
                            {std::move(path), erase ? std::string() : YAML::Dump(edit["Value"]), added});
                    }
                }
                if (item["Components"])
                    change.Components = decodePart(item["Components"]);
                if (item["RemovedComponents"])
                {
                    change.RemovedComponents = item["RemovedComponents"].as<std::vector<std::string>>();
                    for (const auto& name : change.RemovedComponents)
                        Require(PartComponentKey(name), "Unknown removed component");
                }
                if (item["RemovedScripts"])
                    change.RemovedScripts = item["RemovedScripts"].as<std::vector<uint64_t>>();
                if (item["Nested"])
                    change.Nested = DecodeOverrides(item["Nested"], depth + 1, decodePart);
                change.Removed = item["Removed"].as<bool>();
                if (item["RigidBodyComponent"])
                {
                    RigidBodyComponent c;
                    PhysicsYaml::Decode(item["RigidBodyComponent"], c);
                    change.RigidBody = c;
                }
                if (item["BoxColliderComponent"])
                {
                    BoxColliderComponent c;
                    PhysicsYaml::Decode(item["BoxColliderComponent"], c);
                    change.BoxCollider = c;
                }
                if (item["SphereColliderComponent"])
                {
                    SphereColliderComponent c;
                    PhysicsYaml::Decode(item["SphereColliderComponent"], c);
                    change.SphereCollider = c;
                }
                if (item["CapsuleColliderComponent"])
                {
                    CapsuleColliderComponent c;
                    PhysicsYaml::Decode(item["CapsuleColliderComponent"], c);
                    change.CapsuleCollider = c;
                }
                if (item["MeshColliderComponent"])
                {
                    MeshColliderComponent c;
                    PhysicsYaml::Decode(item["MeshColliderComponent"], c);
                    change.MeshCollider = c;
                }
                if (item["CharacterControllerComponent"])
                {
                    CharacterControllerComponent c;
                    PhysicsYaml::Decode(item["CharacterControllerComponent"], c);
                    change.CharacterController = c;
                }
                if (item["JointComponent"])
                {
                    JointComponent c;
                    PhysicsYaml::Decode(item["JointComponent"], c);
                    change.Joint = c;
                }
                if (item["ReflectionProbeComponent"])
                    change.ReflectionProbe = DecodeProbe(item["ReflectionProbeComponent"]);
                if (item["VolumeComponent"])
                    change.Volume = DecodeRegion(item["VolumeComponent"]);
                if (item["IrradianceVolumeComponent"])
                    change.IrradianceVolume = DecodeVolume(item["IrradianceVolumeComponent"]);
                if (item["WindZoneComponent"])
                {
                    WindZoneComponent c;
                    PhysicsYaml::Decode(item["WindZoneComponent"], c);
                    change.GlobalWind = c;
                }
                if (item["ScriptComponent"])
                    change.Scripts = DecodeScripts(item["ScriptComponent"]);
                if (item["MusicSetPlayerComponent"])
                    change.MusicSet = DecodeMusicSet(item["MusicSetPlayerComponent"]);
                if (item["AudioSourceComponent"])
                    change.AudioSource = DecodeAudioSource(item["AudioSourceComponent"]);
                if (item["AudioReverbZoneComponent"])
                    change.AudioReverbZone = DecodeAudioReverbZone(item["AudioReverbZoneComponent"]);
                if (item["ForceFieldComponent"])
                {
                    ForceFieldComponent c;
                    PhysicsYaml::Decode(item["ForceFieldComponent"], c);
                    change.ForceField = c;
                }
                if (item["RagdollComponent"])
                {
                    RagdollComponent c;
                    PhysicsYaml::Decode(item["RagdollComponent"], c);
                    change.Ragdoll = c;
                }
                if (item["ParticleSystemComponent"])
                    change.Particles = DecodeParticleSystem(item["ParticleSystemComponent"]);
                if (item["VehicleComponent"])
                {
                    VehicleComponent c;
                    PhysicsYaml::Decode(item["VehicleComponent"], c);
                    change.Vehicle = c;
                }
                if (item["MotionColliderComponent"])
                {
                    MotionColliderComponent c;
                    PhysicsYaml::Decode(item["MotionColliderComponent"], c);
                    change.MotionCollider = c;
                }
                if (item["AimConstraintComponent"])
                    change.AimConstraint = DecodeAimConstraint(item["AimConstraintComponent"]);
                if (item["MultiParentConstraintComponent"])
                    change.MultiParentConstraint = DecodeMultiParentConstraint(item["MultiParentConstraintComponent"]);
                if (item["SurfaceAnchorComponent"])
                    change.SurfaceAnchor = DecodeSurfaceAnchor(item["SurfaceAnchorComponent"]);
                if (item["IKComponent"])
                    change.IK = DecodeIKComponent(item["IKComponent"]);
                if (item["PoseDriverComponent"])
                    change.PoseDrivers = DecodePose(item["PoseDriverComponent"]);
                if (item["SpringBoneComponent"])
                {
                    SpringBoneComponent c;
                    PhysicsYaml::Decode(item["SpringBoneComponent"], c);
                    change.SpringBone = c;
                }
                if (item["GeometryCacheComponent"])
                {
                    GeometryCacheComponent c;
                    DecodeGeometry(item["GeometryCacheComponent"], c);
                    change.GeometryCache = c;
                }
                if (item["ClothComponent"])
                {
                    ClothComponent c;
                    PhysicsYaml::Decode(item["ClothComponent"], c);
                    change.Cloth = c;
                }
                if (item["UIScreen"])
                    change.UIScreen = DecodeUIScreen(item["UIScreen"]);
                if (item["UIWorld"])
                    change.UIWorld = DecodeUIWorld(item["UIWorld"]);
                if (item["RenderCustomDepth"])
                    change.RenderCustomDepth = item["RenderCustomDepth"].as<bool>();
                if (item["CustomStencil"])
                {
                    const auto stencil = item["CustomStencil"].as<uint32_t>();
                    Require(stencil <= 255, "Invalid prefab custom stencil");
                    change.CustomStencil = uint8_t(stencil);
                }
                if (item["Deformation"])
                    change.Deformation = DecodeDeformation(item["Deformation"]);
                if (item["CullScreenSize"])
                {
                    const float size = item["CullScreenSize"].as<float>();
                    Require(std::isfinite(size) && size >= 0.f && size <= 1.f, "Invalid mesh cull screen size");
                    change.CullScreenSize = size;
                }
                if (item["Transform"])
                    change.LocalTransform = DecodeTransform(item["Transform"]);
                Require(item["Materials"].IsSequence() && item["Materials"].size() <= 65536,
                        "Invalid prefab slot overrides");
                for (const auto& binding : item["Materials"])
                {
                    Keys(binding, {"Slot", "Material"});
                    const auto slot = SceneIndex(binding["Slot"]);
                    Require(slot < 65536 && !change.Materials.count(slot), "Invalid/duplicate prefab slot");
                    change.Materials[slot] = Identity(binding["Material"]);
                }
            }
            return result;
        }
        PrefabInstanceComponent DecodePrefab(const YAML::Node& value, const PartDecoder& decodePart)
        {
            Keys(value, {"Kind", "Prefab", "DrawOrder", "Overrides", "LegacyPending", "SceneryMobility"});
            PrefabInstanceComponent prefab;
            prefab.Prefab    = Identity(value["Prefab"]);
            prefab.SceneryMobility = DecodeMobility(value["SceneryMobility"]);
            if (value["Kind"])
            {
                const auto kind = Text(value["Kind"]);
                Require(kind == "Model" || kind == "Authored", "Unknown prefab kind");
                prefab.Authored = kind == "Authored";
            }
            prefab.SubmissionOrder = UInt(value["DrawOrder"]);
            Require(prefab.SubmissionOrder < UINT64_MAX, "Invalid prefab draw order");
            prefab.Overrides = DecodeOverrides(value["Overrides"], 0, decodePart);
            if (value["LegacyPending"])
                prefab.LegacyPending = DecodeModel(value["LegacyPending"]);
            return prefab;
        }
    } // namespace SceneYaml

    void ReadPluginComponents(Entity entity, const YAML::Node& plugins)
    {
        if (entity.HasComponent<MissingPluginComponents>())
            entity.RemoveComponent<MissingPluginComponents>();
        if (!plugins)
            return;
        Require(plugins.IsMap(), "PluginComponents must be a mapping");
        std::set<std::string> names;
        for (const auto& pair : plugins)
        {
            const auto name = pair.first.as<std::string>();
            Require(names.insert(name).second, ("Duplicate plugin component " + name).c_str());
            std::set<std::string> owners;
            const auto            read = [&](const YAML::Node& value) {
                const auto tag   = value.Tag();
                const auto owner = tag.rfind("kans:", 0) == 0 ? tag.substr(5) : std::string {};
                Require(owners.insert(owner).second, "Duplicate plugin component owner");
                const auto  text    = value.as<std::string>();
                const auto& entries = ComponentRegistry::Runtime().Entries();
                const auto  found   = std::find_if(entries.begin(), entries.end(), [&](const ComponentEntry& entry) {
                    return entry.SceneKey.empty() && entry.Name == name && entry.Deserialize &&
                           (owner.empty() || owner == entry.PluginModule);
                });
                if (found != entries.end())
                    found->Deserialize(entity, text);
                else
                {
                    if (!entity.HasComponent<MissingPluginComponents>())
                        entity.AddComponent<MissingPluginComponents>();
                    auto& values = entity.GetComponent<MissingPluginComponents>().Values;
                    // Multiple missing owners must also survive snapshots and clipboard copies.
                    const auto key = values.count(name) ? name + '\0' + owner : name;
                    values[key]    = {owner, text};
                    if (Log::GetCoreLogger())
                        CORE_WARN("Missing plugin {} for component {}. Its data was kept.",
                                  owner.empty() ? name : owner,
                                  name);
                }
            };
            if (pair.second.IsSequence())
                for (const auto& value : pair.second)
                    read(value);
            else
                read(pair.second);
        }
    }
} // namespace Kans
