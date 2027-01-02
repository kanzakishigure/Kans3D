#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <string.h>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <type_traits>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include "Kans3D/Animation/AnimatorComponent.h"
#include "Kans3D/Animation/DeformationComponents.h"
#include "Kans3D/Animation/PoseDriver.h"
#include "Kans3D/Animation/SpringBoneComponent.h"
#include "Kans3D/Animation/SpriteAnimation.h"
#include "Kans3D/Asset/Runtime/MeshData.h"
#include "Kans3D/Asset/Runtime/ModelData.h"
#include "Kans3D/Audio/Scene/AudioComponents.h"
#include "Kans3D/Physics/Cloth/ClothComponent.h"
#include "Kans3D/Physics/Motion/GeometryCacheComponent.h"
#include "Kans3D/Physics/Scene/PhysicsComponents.h"
#include "Kans3D/Physics/Scene/PhysicsEquality.h"
#include "Kans3D/Physics/Ragdoll/RagdollComponent.h"
#include "Kans3D/Physics/Scene/VehicleComponent.h"
#include "Kans3D/Renderer/Lighting/BeamSettings.h"
#include "Kans3D/Renderer/Lighting/FogSettings.h"
#include "Kans3D/Renderer/Lighting/LightUnits.h"
#include "Light2D.h"
#include "Kans3D/Renderer/Shading/Deformation/Deformer.h"
#include "Kans3D/Timeline/Timeline.h"
#include "Kans3D/VFX/ParticleSystemComponent.h"
#include "Kans3D/VFX/RibbonComponents.h"
#include "Kans3D/Video/VideoPlayer.h"
#include "Kans3D/Scene/Runtime/TransformConstraints.h"

#include "Kans3D/Core/UUID.h"
#include "Kans3D/Geometry/Shapes.h"
#include "Kans3D/Renderer/Lighting/ShadowSettings.h"
#include "Kans3D/Text/TextComponent.h"
#include "Kans3D/UI/UIComponents.h"
#include "ProductModelComponent.h"

#include "Kans3D/Renderer/Camera/SceneCamera.h"
#include "Kans3D/Renderer/Resource/Texture.h"

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/quaternion.hpp>
namespace Kans
{
    class ScriptableEntity;

    struct IDComponent
    {
        UUID ID                         = 0;
        IDComponent()                   = default;
        IDComponent(const IDComponent&) = default;
    };

    struct ActiveComponent
    {
        bool Active = true;
    };
    inline bool operator==(const ActiveComponent& a, const ActiveComponent& b) { return a.Active == b.Active; }

    struct TagComponent
    {
        std::string Tag;
        TagComponent()                    = default;
        TagComponent(const TagComponent&) = default;
        TagComponent(std::string tag) : Tag(tag) {}
        operator std::string&() { return Tag; }
    };

    // Parent/child links between entities (by UUID; 0 = no parent). Children are
    // in display order; the Scene keeps the order of top-level entities.
    struct RelationshipComponent
    {
        UUID              Parent = 0;
        std::vector<UUID> Children;
    };

    enum class Mobility : uint8_t
    {
        Movable,
        Static
    };

    // Transform relative to the parent entity (or the world for top-level ones).
    struct TransformComponent
    {

        glm::vec3 Position = glm::vec3(0.0f);
        // rotation here is radians
        glm::vec3 Rotation = glm::vec3(0.0f);

        glm::vec3 Scale = glm::vec3(1.0f);

        TransformComponent()                          = default;
        TransformComponent(const TransformComponent&) = default;
        TransformComponent(glm::vec3 position, glm::vec3 rotation, glm::vec3 scale) :
            Position(position), Rotation(rotation), Scale(scale)
        {}

        // Imported matrices remain exact (including shear) until a TRS field is edited.
        uint32_t                 RenderLayers   = 0; // Zero inherits, roots use Default.
        bool                     CastWhenHidden = false;
        uint32_t                 SortingLayer    = 0;
        int                      SortingOrder    = 0;
        bool                     SortingGroup    = false;
        bool                     SortByCentre    = false;
        int                      SortingOverride = 0;
        int                      MaskInteraction = 0;
        glm::vec3                SortingAxis {0, 1, 0};
        Mobility                 RenderMobility = Mobility::Movable;
        std::optional<glm::mat4> ImportedMatrix;
        glm::vec3                ImportedPosition {0}, ImportedRotation {0}, ImportedScale {1};

        glm::mat4 GetTransform() const
        {
            if (ImportedMatrix && Position == ImportedPosition && Rotation == ImportedRotation &&
                Scale == ImportedScale)
                return *ImportedMatrix;
            glm::mat4 translation = glm::translate(glm::mat4(1.0f), Position);
            glm::mat4 rotation    = glm::toMat4(glm::quat(Rotation));
            glm::mat4 scale       = glm::scale(glm::mat4(1.0f), Scale);
            return translation * rotation * scale;
        }
    };

    enum class MaterialParameterQuantity : uint32_t
    {
        WorldPosition,
        WorldForward,
        WorldUp,
        WorldRight
    };
    struct MaterialParameterBinding
    {
        std::string               Parameter;
        UUID                      SourceEntity = 0;
        MaterialParameterQuantity Quantity     = MaterialParameterQuantity::WorldPosition;
    };
    struct MaterialParameterDriversComponent
    {
        std::vector<MaterialParameterBinding>                                         Bindings;
        Ref<InstanceMaterialParameters>                                               Values;
        std::map<uint32_t, std::vector<std::pair<std::string, std::array<float, 4>>>> SlotOverrides;
        std::map<uint32_t, Ref<InstanceMaterialParameters>>                           SlotValues;
        // Runtime only, ordered by first set. Copies/snapshots retain bindings alone.
        std::vector<std::pair<std::string, std::array<float, 4>>> Overrides;
        std::vector<std::pair<std::string, std::pair<float, bool>>> PoseOverrides;
        MaterialParameterDriversComponent() = default;
        MaterialParameterDriversComponent(const MaterialParameterDriversComponent& other) : Bindings(other.Bindings) {}
        MaterialParameterDriversComponent& operator=(const MaterialParameterDriversComponent& other)
        {
            if (this != &other)
            {
                Bindings = other.Bindings;
                Values.reset();
                Overrides.clear();
                PoseOverrides.clear();
                SlotOverrides.clear();
                SlotValues.clear();
            }
            return *this;
        }
        MaterialParameterDriversComponent(MaterialParameterDriversComponent&&) noexcept            = default;
        MaterialParameterDriversComponent& operator=(MaterialParameterDriversComponent&&) noexcept = default;
    };

    struct MeshComponent
    {
        AssetID                 Mesh;
        std::vector<AssetID>    Materials;
        std::optional<uint32_t> Section; // Empty renders all sections, in mesh order.
        bool                    CastShadows = true, ReceiveShadows = true;
        bool                    Visible = true; // Runtime mesh visibility.
        bool                    RenderCustomDepth = false;
        uint8_t                 CustomStencil     = 0;
        float                   CullScreenSize    = 0;
        MeshDeformation Deformation;
        int PreviewMask = -1;
        uint32_t                SortingLayer = 0;
        int                     SortingOrder = 0;
    };

    inline bool operator==(const MeshComponent& a, const MeshComponent& b)
    {
        return a.SortingLayer == b.SortingLayer && a.SortingOrder == b.SortingOrder && a.Visible == b.Visible &&
               a.Mesh == b.Mesh && a.Materials == b.Materials && a.Section == b.Section &&
               a.CastShadows == b.CastShadows && a.ReceiveShadows == b.ReceiveShadows &&
               a.RenderCustomDepth == b.RenderCustomDepth && a.CustomStencil == b.CustomStencil &&
               a.CullScreenSize == b.CullScreenSize && a.Deformation == b.Deformation;
    }

    // Mutually exclusive with MeshComponent. Callers must remove the previous
    // component explicitly; Entity::AddComponent asserts/rejects a conflict.
    struct EditableMeshComponent
    {
        EditableMesh             Mesh;
        std::optional<ShapeDesc> Shape;
        std::vector<AssetID>     Materials;
        bool                     CastShadows = true, ReceiveShadows = true;
        bool                     Visible = true; // Runtime mesh visibility.
        bool                     RenderCustomDepth = false;
        uint8_t                  CustomStencil     = 0;
        uint32_t                 SortingLayer      = 0;
        int                      SortingOrder      = 0;
    };
    KANS_API bool operator==(const EditableMeshComponent& a, const EditableMeshComponent& b);
    // Explicit regeneration only. PatchComponent never interprets Shape changes.
    KANS_API void RegenerateShape(EditableMeshComponent& component);
    // Material slots: one per material index the faces use, at least one, more when Materials lists more.
    KANS_API size_t MaterialSlotCount(const EditableMeshComponent& component);
    // Removes a slot unless it is the last one. Its faces move to the slot before it (the first slot's
    // to the next), and later slots move down one.
    KANS_API void RemoveMaterialSlot(EditableMeshComponent& component, uint32_t slot);

    struct BoundsComponent
    {
        Bounds World;
    };
    struct PrefabOwnedComponent
    {
        UUID        Instance = 0;
        std::string NodeKey;
        size_t      Order = 0;
    };
    // Retains a user child's attachment even while its prefab parent is unavailable.
    struct PrefabAttachmentComponent
    {
        UUID        Instance = 0;
        std::string NodeKey;
        // Outermost persisted instance first, ending just above Instance.
        std::vector<UUID> Ancestors;
    };
    enum class IrradianceOrder { L1 = 1, L2 = 2 };
    enum class VolumeShape { Global, Box, Sphere };
    struct VolumeComponent
    {
        AssetID Profile;
        VolumeShape Shape = VolumeShape::Global;
        glm::vec3 HalfExtents {1};
        float Radius = 1, BlendDistance = 0, Priority = 0, Weight = 1;
        bool Enabled = true;

        // Orthographic static depth capture, independent of the post-process profile.
        bool CaptureOcclusion = false;
        int CaptureResolution = 512;
        glm::vec3 CaptureDirection {0,-1,0};

        float EffectiveWeight(const glm::mat4& transform, glm::vec3 position) const;
        bool operator==(const VolumeComponent& b) const
        {
            return Profile == b.Profile && Shape == b.Shape && HalfExtents == b.HalfExtents &&
                   Radius == b.Radius && BlendDistance == b.BlendDistance && Priority == b.Priority &&
                   Weight == b.Weight && Enabled == b.Enabled && CaptureOcclusion == b.CaptureOcclusion &&
                   CaptureResolution == b.CaptureResolution && CaptureDirection == b.CaptureDirection;
        }
        bool operator!=(const VolumeComponent& b) const { return !(*this == b); }
    };

    enum class IrradianceVolumeMode { Baked, Realtime };
    struct IrradianceVolumeComponent
    {
        IrradianceVolumeMode Mode = IrradianceVolumeMode::Realtime;
        glm::vec3 Extents {2.f};
        float ProbeSpacing = 1, BlendDistance = .5f;
        int Importance = 0;
        float Intensity = 1, NormalBias = .2f, ViewBias = .1f; // biases in cells
        IrradianceOrder SHOrder = IrradianceOrder::L2;
        uint32_t CaptureResolution = 32;
        float ValidityThreshold = .25f;
        AssetID Baked;
        uint64_t BakeSignature = 0;
        uint64_t Signature(const glm::mat4& world) const
        {
            uint64_t hash = 14695981039346656037ull;
            auto add = [&](const auto& value) {
                auto bytes = reinterpret_cast<const unsigned char*>(&value);
                for (size_t i=0; i<sizeof(value); ++i) hash = (hash ^ bytes[i]) * 1099511628211ull;
            };
            add(world);
            add(Extents); add(ProbeSpacing); add(CaptureResolution); add(SHOrder); add(ValidityThreshold);
            return hash;
        }
        bool operator!=(const IrradianceVolumeComponent& b) const { return !(*this == b); }
        bool operator==(const IrradianceVolumeComponent& b) const
        {
            return Mode == b.Mode && Extents == b.Extents &&
                   ProbeSpacing == b.ProbeSpacing &&
                   BlendDistance == b.BlendDistance &&
                   Importance == b.Importance &&
                   Intensity == b.Intensity &&
                   NormalBias == b.NormalBias &&
                   ViewBias == b.ViewBias &&
                   SHOrder == b.SHOrder &&
                   CaptureResolution == b.CaptureResolution &&
                   ValidityThreshold == b.ValidityThreshold &&
                   Baked == b.Baked &&
                   BakeSignature == b.BakeSignature;
        }
    };

    enum class ReflectionProbeMode { Baked, Realtime, Custom };
    enum class ReflectionProbeShape { Box, Sphere };
    enum class ProbeRefreshMode { OnEnable, EveryFrame, ViaScripting };

    struct ReflectionProbeComponent
    {
        ReflectionProbeMode Mode = ReflectionProbeMode::Baked;
        ReflectionProbeShape Shape = ReflectionProbeShape::Box;
        glm::vec3 Extents {5};
        float Radius = 5, BlendDistance = 1;
        bool BoxProjection = true, SeparateProjection = false;
        glm::vec3 ProjectionExtents {5}, ProjectionOffset {0}, CaptureOffset {0};
        int Importance = 0;
        float Intensity = 1;
        uint32_t Resolution = 256;
        float CaptureNearClip = 0.1f;
        ProbeRefreshMode RefreshMode = ProbeRefreshMode::OnEnable;
        bool TimeSlicing = false;
        AssetID Custom, Baked;
        uint64_t BakeSignature = 0;

        uint64_t Signature(const glm::mat4& world) const
        {
            uint64_t hash = 14695981039346656037ull;
            auto add = [&](const auto& value) {
                auto bytes = reinterpret_cast<const unsigned char*>(&value);
                for (size_t i=0; i<sizeof(value); ++i) hash = (hash ^ bytes[i]) * 1099511628211ull;
            };
            add(world);
            add(Shape);
            add(Resolution);
            add(CaptureOffset);
            add(CaptureNearClip);
            add(Extents);
            add(Radius);
            return hash;
        }

        bool operator!=(const ReflectionProbeComponent& b) const { return !(*this == b); }
        bool operator==(const ReflectionProbeComponent& b) const
        {
            return Mode == b.Mode &&
                   Shape == b.Shape &&
                   Extents == b.Extents &&
                   Radius == b.Radius &&
                   BlendDistance == b.BlendDistance &&
                   BoxProjection == b.BoxProjection &&
                   SeparateProjection == b.SeparateProjection &&
                   ProjectionExtents == b.ProjectionExtents &&
                   ProjectionOffset == b.ProjectionOffset &&
                   CaptureOffset == b.CaptureOffset &&
                   Importance == b.Importance &&
                   Intensity == b.Intensity &&
                   Resolution == b.Resolution &&
                   CaptureNearClip == b.CaptureNearClip &&
                   RefreshMode == b.RefreshMode &&
                   TimeSlicing == b.TimeSlicing &&
                   Custom == b.Custom &&
                   Baked == b.Baked &&
                   BakeSignature == b.BakeSignature;
        }
    };

    struct ScriptComponent
    {
        std::vector<ScriptEntry> Entries;
        bool IsLoaded = false;

        // Legacy single-script callers address the first slot.
        struct FirstName
        {
            std::vector<ScriptEntry>& Entries;
            void operator=(const std::string& name)
            {
                if (Entries.empty())
                    Entries.emplace_back();
                Entries.front().ClassName = name;
            }
            bool operator==(std::string_view name) const
            {
                return !Entries.empty() && Entries.front().ClassName == name;
            }
        } ClassName {Entries};

        ScriptComponent() = default;
        ScriptComponent(const std::string& name) { ClassName = name; }
        ScriptComponent(const ScriptComponent& other) : Entries(other.Entries), IsLoaded(other.IsLoaded) {}
        ScriptComponent& operator=(const ScriptComponent& other)
        {
            Entries = other.Entries;
            IsLoaded = other.IsLoaded;
            return *this;
        }
        bool operator!=(const ScriptComponent& other) const { return Entries != other.Entries; }
        void RemapEntities(const std::function<uint64_t(uint64_t)>& remap);
        bool operator==(const ScriptComponent& other) const { return Entries == other.Entries; }
    };

    struct EntitySnapshot;
    struct PrefabField
    {
        std::vector<std::string> Path;
        std::string Value; // YAML, empty for deletion.
        bool Added = false;
        bool operator==(const PrefabField& other) const
        {
            return Path == other.Path && Value == other.Value && Added == other.Added;
        }
    };

    struct PrefabNodeOverride
    {
        std::vector<PrefabField> Fields;
        // Immutable so history and live instances can share sparse edits safely.
        std::shared_ptr<const EntitySnapshot> Components;
        std::vector<std::string> RemovedComponents;
        std::optional<std::vector<uint64_t>> RemovedScripts;
        std::map<std::string, PrefabNodeOverride> Nested;
        std::optional<RigidBodyComponent>           RigidBody;
        std::optional<BoxColliderComponent>         BoxCollider;
        std::optional<SphereColliderComponent>      SphereCollider;
        std::optional<CapsuleColliderComponent>     CapsuleCollider;
        std::optional<MeshColliderComponent>        MeshCollider;
        std::optional<ForceFieldComponent>          ForceField;
        std::optional<RagdollComponent>             Ragdoll;
        std::optional<ParticleSystemComponent>      Particles;
        std::optional<VehicleComponent>             Vehicle;
        std::optional<ReflectionProbeComponent>     ReflectionProbe;
        std::optional<VolumeComponent>     Volume;
        std::optional<IrradianceVolumeComponent>     IrradianceVolume;
        std::optional<WindZoneComponent>            GlobalWind;
        std::optional<AudioSourceComponent>         AudioSource;
        std::optional<ScriptComponent> Scripts;
        std::optional<MusicSetPlayerComponent>      MusicSet;
        std::optional<AudioReverbZoneComponent>     AudioReverbZone;
        std::optional<CharacterControllerComponent> CharacterController;
        std::optional<GeometryCacheComponent>               GeometryCache;
        std::optional<ClothComponent>               Cloth;
        std::optional<SpringBoneComponent>          SpringBone;
        std::optional<IKComponent>                  IK;
        std::optional<PoseDriverComponent>                  PoseDrivers;
        std::optional<AimConstraintComponent>       AimConstraint;
        std::optional<MultiParentConstraintComponent>       MultiParentConstraint;
        std::optional<SurfaceAnchorComponent>       SurfaceAnchor;
        std::optional<MotionColliderComponent>      MotionCollider;
        std::optional<JointComponent>               Joint;
        std::optional<UIScreenComponent>            UIScreen;
        std::optional<UIWorldComponent>             UIWorld;
        std::optional<TransformComponent>           LocalTransform;
        std::map<uint32_t, AssetID>                 Materials;
        bool                                        Removed = false;
        std::optional<bool>                         RenderCustomDepth;
        std::optional<uint8_t>                      CustomStencil;
        std::optional<float>                        CullScreenSize;
        std::optional<MeshDeformation> Deformation;
        bool                                        Empty() const
        {
            return Fields.empty() && !Components && RemovedComponents.empty() && Nested.empty() &&
                   !LocalTransform && Materials.empty() && !Removed && !RenderCustomDepth && !CustomStencil &&
                   !Deformation && !CullScreenSize && !UIScreen && !UIWorld && !RigidBody && !BoxCollider && !SphereCollider &&
                   !CapsuleCollider && !MeshCollider && !ForceField && !Ragdoll && !Particles && !Vehicle &&
                   !ReflectionProbe && !Volume && !IrradianceVolume && !GlobalWind && !AudioSource && !MusicSet && !Scripts &&
                   !AudioReverbZone && !CharacterController && !PoseDrivers && !IK && !SurfaceAnchor &&
                   !MultiParentConstraint &&
                   !AimConstraint && !Joint && !GeometryCache && !Cloth && !SpringBone && !MotionCollider;
        }
    };
    struct PrefabNodeState
    {
        std::shared_ptr<const struct PrefabRows> Rows;
        TransformComponent BaseTransform, AppliedTransform;
        MeshComponent      BaseMesh, AppliedMesh;
        ScriptComponent    BaseScripts;
        std::shared_ptr<const EntitySnapshot> BaseComponents;
    };
    class AuthoredPrefabAsset;
    struct PrefabInstanceComponent
    {
        AssetID                                   Prefab;
        Mobility                                  SceneryMobility        = Mobility::Movable;
        Mobility                                  AppliedSceneryMobility = Mobility::Movable; // Runtime only.
        std::map<std::string, PrefabNodeOverride> Overrides;
        std::optional<ProductModelComponent>      LegacyPending;
        // Runtime state; serializers omit it, snapshots use it to rebuild atomically.
        bool                                      Authored = false;
        bool                                      Missing = false;
        Ref<const AuthoredPrefabAsset>            Definition;
        Ref<const PrefabAsset>                    Source;
        AssetID                                   GeneratedAnimatorSkeleton;
        std::map<std::string, PrefabNodeState>    Nodes;
        std::map<AssetID, Ref<const MeshAsset>>   MeshSources;
        Ref<const PrefabAsset>                    ExpandedSource;
        std::map<std::string, PrefabNodeOverride> AppliedOverrides;
        bool                                      Expanded  = false;
        bool                                      GeneratedInstance = false;
        // Engine-issued, unique per scene, not a render priority.
        uint64_t                                  SubmissionOrder = 0;

        bool IsGeneratedAnimator(const AnimatorComponent& animator) const
        {
            if (!GeneratedAnimatorSkeleton.IsValid())
                return false;
            AnimatorComponent generated;
            generated.Skeleton = GeneratedAnimatorSkeleton;
            return animator == generated;
        }
    };

    enum class CameraClear
    {
        Sky,
        Colour,
        Depth,
        Nothing
    };
    struct CameraComponent
    {
        Kans::SceneCamera SceneCamera;
        bool              Primary               = true;
        bool              FixedAspectRatio      = false;
        uint32_t            RenderLayers          = UINT32_MAX;
        int                 Order                 = 0;
        CameraClear         Clear                 = CameraClear::Sky;
        glm::vec4           ClearColour {0};
        glm::vec4           Rectangle {0, 0, 1, 1};
        std::optional<bool> Draw; // Missing in legacy scenes: follow Primary.
        bool                PostEffects = true, FullQuality = false;
        AssetID             Output;
        CameraComponent()                       = default;
        CameraComponent(const CameraComponent&) = default;
    };

    enum class SpriteDrawMode
    {
        Simple,
        Sliced,
        Tiled
    };
    enum class SpriteBillboard
    {
        Off,
        Camera,
        Vertical
    };
    struct SpriteFacing
    {
        SpriteBillboard Billboard        = SpriteBillboard::Off;
        bool            ShadowFacesLight = false, BothSides = true, ShadowOnly = false;
        bool            FixedNormal = false;
        glm::vec3       Normal {0, 1, 0};
        bool            operator==(const SpriteFacing& other) const
        {
            return Billboard == other.Billboard && ShadowFacesLight == other.ShadowFacesLight &&
                   BothSides == other.BothSides && ShadowOnly == other.ShadowOnly && FixedNormal == other.FixedNormal &&
                   Normal == other.Normal;
        }
    };
    struct SpriteRendererComponent
    {
        SpriteFacing   Facing;
        SpriteLighting      Lighting = SpriteLighting::Material;
        std::optional<bool> PixelSnap;
        bool                RenderCustomDepth = false;
        uint8_t             CustomStencil     = 0;
        // Instance pivot adjustment in local units. Leave the shared sprite and its animation frames intact.
        glm::vec3 PivotOffset {0};
        glm::mat4 PictureTransform(const glm::mat4& world) const
        {
            return PivotOffset == glm::vec3(0) ? world : glm::translate(world, -PivotOffset);
        }
        SpriteDrawMode DrawMode = SpriteDrawMode::Simple;
        glm::vec2      Size {1};
        bool           Repeat = false;
        AssetID        Material;
        bool           CastShadows = true, ReceiveShadows = true;
        AssetID   Sprite;
        AssetID   Texture; // Invalid means white; no GPU resources in scene data.
        glm::vec4 Color {1}, UVRect {0, 0, 1, 1};
        float     TilingFactor = 1;
        bool      FlipX = false, FlipY = false;
        int       SortingOrder    = 0;
        uint32_t       SortingLayer    = 0;
        int            MaskInteraction = 0;
        bool           SortByCentre    = false;
        bool           SpriteMask = false, LimitMask = false;
        float          MaskThreshold = .5f;
        uint32_t       MaskFrom = 0, MaskTo = 0;
        SpriteRendererComponent() = default;
        SpriteRendererComponent(glm::vec4 color, AssetID texture = {}) : Texture(texture), Color(color) {}
    };
    inline bool operator==(const SpriteRendererComponent& a, const SpriteRendererComponent& b)
    {
        return a.PivotOffset == b.PivotOffset && a.RenderCustomDepth == b.RenderCustomDepth && a.CustomStencil == b.CustomStencil &&
               a.SortingLayer == b.SortingLayer && a.MaskInteraction == b.MaskInteraction &&
               a.SortByCentre == b.SortByCentre && a.SpriteMask == b.SpriteMask && a.LimitMask == b.LimitMask &&
               a.MaskThreshold == b.MaskThreshold && a.MaskFrom == b.MaskFrom && a.MaskTo == b.MaskTo &&
               a.Lighting == b.Lighting && a.PixelSnap == b.PixelSnap && a.Facing == b.Facing &&
               a.Material == b.Material && a.CastShadows == b.CastShadows && a.ReceiveShadows == b.ReceiveShadows &&
               a.Sprite == b.Sprite && a.Texture == b.Texture && a.Color == b.Color && a.UVRect == b.UVRect &&
               a.TilingFactor == b.TilingFactor && a.FlipX == b.FlipX && a.FlipY == b.FlipY &&
               a.SortingOrder == b.SortingOrder && a.DrawMode == b.DrawMode && a.Size == b.Size && a.Repeat == b.Repeat;
    }

    struct SortingGroupComponent
    {
        uint32_t SortingLayer = 0;
        int      SortingOrder = 0;
        bool     operator==(const SortingGroupComponent& other) const
        {
            return SortingLayer == other.SortingLayer && SortingOrder == other.SortingOrder;
        }
    };

    struct SpriteMaskComponent : SpriteRendererComponent
    {
        SpriteMaskComponent() { SpriteMask = true; }
    };

    // can't be serialize
    struct NativeScriptComponent
    {
        using Factory = ScriptableEntity* (*)();

        NativeScriptComponent() = default;
        NativeScriptComponent(const NativeScriptComponent&);
        NativeScriptComponent(NativeScriptComponent&&) noexcept;
        NativeScriptComponent& operator=(const NativeScriptComponent&);
        NativeScriptComponent& operator=(NativeScriptComponent&&) noexcept;
        ~NativeScriptComponent();

        ScriptableEntity* Instance            = nullptr;
        Factory           InstantiateFunction = nullptr;

        template<typename T>
        void Bind()
        {
            Rebind([]() { return static_cast<ScriptableEntity*>(new T()); });
        }

    private:
        void Rebind(Factory factory);
        void DestroyInstance() noexcept;

        friend class Entity;
        friend class Scene;
    };

    struct DirLightComponent : ShadowedLightEmission
    {
        glm::vec3      Direction {0, -1, 0};
        ContactShadowSettings ContactShadows;
        ShadowSettings Shadows {true};
        bool           operator==(const DirLightComponent& b) const
        {
            return static_cast<const ShadowedLightEmission&>(*this) == b && Direction == b.Direction && Shadows == b.Shadows &&
                   ContactShadows == b.ContactShadows;
        }
    };
    struct PointLightComponent : ShadowedLightEmission
    {
        LightUnit      Unit    = LightUnit::Candela;
        float          Range   = 10; // Metres; zero preserves legacy unbounded attenuation.
        ContactShadowSettings ContactShadows;
        ShadowSettings Shadows = ShadowSettings::PointDefaults();
        bool           operator==(const PointLightComponent& b) const
        {
            return static_cast<const ShadowedLightEmission&>(*this) == b && Unit == b.Unit && Range == b.Range &&
                   Shadows == b.Shadows && ContactShadows == b.ContactShadows;
        }
    };
    struct SpotLightComponent : ShadowedLightEmission
    {
        BeamSettings   Beam;
        LightUnit      Unit           = LightUnit::Candela;
        float          Range          = 10;                      // Metres.
        float          InnerConeAngle = 20, OuterConeAngle = 30; // Half angles, degrees; local -Z aim.
        ContactShadowSettings ContactShadows;
        ShadowSettings Shadows = ShadowSettings::SpotDefaults();
        AssetID        Cookie;             // Optional linear RGB light multiplier, projected along local -Z.
        float          CookieRotation = 0; // Degrees around the light axis.
        glm::vec2      CookieScale {1};    // Projected pattern size, relative to the outer cone.
        bool           operator==(const SpotLightComponent& b) const
        {
            return static_cast<const ShadowedLightEmission&>(*this) == b && Unit == b.Unit && Range == b.Range &&
                   InnerConeAngle == b.InnerConeAngle && OuterConeAngle == b.OuterConeAngle && Shadows == b.Shadows &&
                   ContactShadows == b.ContactShadows && Cookie == b.Cookie && CookieRotation == b.CookieRotation &&
                   CookieScale == b.CookieScale && Beam == b.Beam;
        }
    };

    // Metres in the transform's oriented XY plane; emits along local -Z, like spots.
    struct AreaLightComponent : LightEmission
    {
        ShadowSettings Shadows;
        AreaLightShape Shape = AreaLightShape::Rectangle;
        AreaLightUnit  Unit  = AreaLightUnit::Nits;
        float          Width = 1, Height = 1, Radius = .5f;
        float          Range    = 10;
        bool           TwoSided = false;
        AssetID        SourceTexture; // Optional rectangle colour; runtime sampled handles live in AreaLight.
        bool           operator==(const AreaLightComponent& b) const
        {
            return static_cast<const LightEmission&>(*this) == b && Shadows == b.Shadows && Shape == b.Shape && Unit == b.Unit &&
                   Width == b.Width && Height == b.Height && Radius == b.Radius && Range == b.Range &&
                   TwoSided == b.TwoSided && SourceTexture == b.SourceTexture;
        }
    };


    // Component Type Register
    template<typename... Component>
    struct ComponentGroup
    {
        template<typename T>
        static constexpr bool Contains = (std::is_same_v<T, Component> || ...);
    };
    using AllComponents = ComponentGroup<ParticleSystemComponent,
                                         GeometryCacheComponent,
                                         ClothComponent,
                                         SpringBoneComponent,
                                         MotionColliderComponent,
                                         RigidBodyComponent,
                                         BoxColliderComponent,
                                         SphereColliderComponent,
                                         CapsuleColliderComponent,
                                         MeshColliderComponent,
                                         ForceFieldComponent,
                                         RagdollComponent,
                                         VehicleComponent,
                                         WindZoneComponent,
                                         CharacterControllerComponent,
                                         JointComponent,
                                         IDComponent,
                                         TagComponent,
                                         TransformComponent,
                                         CameraComponent,
                                         TextComponent,
                                         UIScreenComponent,
                                         UIWorldComponent,
                                         LineComponent,
                                         TrailComponent,
                                         SpriteRendererComponent,
                                         SortingGroupComponent,
                                         SpriteMaskComponent,
                                         SpriteAnimatorComponent,
                                         NativeScriptComponent,
                                         MeshComponent,
                                         EditableMeshComponent,
                                         PrefabInstanceComponent,
                                         AnimatorComponent,
                                         TimelinePlayerComponent,
                                         VideoPlayerComponent,
                                         ActiveComponent,
                                         IKComponent,
                                         PoseDriverComponent,
                                         AimConstraintComponent,
                                         MultiParentConstraintComponent,
                                         SurfaceAnchorComponent,
                                         ShapeKeysComponent,
                                         MaterialParameterDriversComponent,
                                         AudioSourceComponent,
                                         AudioListenerComponent,
                                         MusicSetPlayerComponent,
                                         AudioReverbZoneComponent,
                                         PrefabOwnedComponent,
                                         PrefabAttachmentComponent,
                                         BoundsComponent,
                                         DirLightComponent,
                                         PointLightComponent,
                                         ReflectionProbeComponent,
                                         VolumeComponent,
                                         IrradianceVolumeComponent,
                                         SpotLightComponent,
                                         Light2DComponent,
                                         ShadowCaster2DComponent,
                                         AreaLightComponent,
                                         FogVolumeComponent,
                                         ScriptComponent>;
} // namespace Kans
