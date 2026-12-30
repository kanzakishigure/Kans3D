#include "KansEditorCore/Scene/EntityCreation.h"
#include "ComponentEditors.h"
#include "Panels/Tiles/TilePalette.h"
#include "Panels/Scene/PropertiesPanel.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "KansEditorCore/Assets/AssetDocuments.h"
#include "KansEditorCore/Assets/AssetChoiceImport.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Animation/AnimatorComponent.h"
#include "Kans3D/Animation/DeformationComponents.h"
#include "Kans3D/Physics/Scene/PhysicsComponents.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Scene/Components/Components.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Timeline/Timeline.h"
#include "Kans3D/UI/UIComponents.h"
#include <imgui.h>
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/PropertyGrid.h"

namespace Kans
{
    namespace
    {
        // The override a prefab part carries, if any.
        const PrefabNodeOverride* PartOverride(Entity entity, Scene& scene)
        {
            if (!entity.HasComponent<PrefabOwnedComponent>())
                return nullptr;
            const auto& owned = entity.GetComponent<PrefabOwnedComponent>();
            Entity      root  = scene.GetEntityByUUID(owned.Instance);
            if (!root || !root.HasComponent<PrefabInstanceComponent>())
                return nullptr;
            const auto& overrides = root.GetComponent<PrefabInstanceComponent>().Overrides;
            const auto  found     = overrides.find(owned.NodeKey);
            return found != overrides.end() ? &found->second : nullptr;
        }

        bool IsPrefabPart(Entity entity) { return entity.HasComponent<PrefabOwnedComponent>(); }

    } // namespace

    void ComponentEditors::DefaultDirectionalLight(DirLightComponent& light) { light = DirLightComponent {}; }
    void ComponentEditors::DefaultPointLight(PointLightComponent& light) { light = PointLightComponent {}; }

#include "TileEditors.inl"
    void RegisterBuiltinComponents(ComponentRegistry& registry)
    {
        using namespace ComponentEditors;
        RegisterPhysics2DEditors(registry);
        RegisterTilemap(registry);
        auto& tiles       = *registry.Find(typeid(TilemapComponent));
        tiles.Draw        = DrawTilemap;
        tiles.CreateName  = "Tilemap";
        tiles.Create      = tiles.Add;

        // Registration order is the Properties panel's section order.
        auto& transform     = registry.Register<TransformComponent>("Transform", ICON_FA_ARROWS_MOVE, "General");
        transform.Add       = {}; // Every entity has one.
        transform.CanRemove = {};
        transform.Draw      = DrawTransform;
        transform.Overridden = [](Entity e, Scene& scene) {
            const auto* change = PartOverride(e, scene);
            return change && change->LocalTransform.has_value();
        };
        transform.Revert = [](Entity e, Scene& scene) {
            const auto& owned = e.GetComponent<PrefabOwnedComponent>();
            auto root = scene.GetEntityByUUID(owned.Instance);
            const auto& nodes = root.GetComponent<PrefabInstanceComponent>().Nodes;
            if (auto it = nodes.find(owned.NodeKey); it != nodes.end())
                scene.SetPrefabTransformOverride(root, owned.NodeKey, it->second.BaseTransform);
        };

        auto& text    = registry.Register<TextComponent>("Text", ICON_FA_FONT, "Rendering");
        text.IconRank = 6;
        text.Add      = AddEditorText;
        // Reset keeps the string and the font: it restores the style.
        text.Reset = ResetEditorText;
        text.Draw        = DrawTextComponent;
        ConfigureCreation(text);
        text.CreateOrder = 5;

        auto& camera    = registry.Register<CameraComponent>("Camera", ICON_FA_VIDEO, "Rendering");
        camera.IconRank = 1;
        camera.Draw     = DrawCamera;
        ConfigureCreation(camera);
        camera.CreateOrder = 1;
        // A camera created from the Hierarchy does not take over the primary view.

        auto& prefab      = registry.Register<PrefabInstanceComponent>("Prefab", ICON_FA_CUBES, "Rendering");
        prefab.IconRank   = 4;
        prefab.CanAdd     = [](Entity e) { return !IsPrefabPart(e); };
        prefab.CanRemove  = [](Entity e) { return !IsPrefabPart(e); };
        prefab.Reset      = ResetEditorPrefab;
        prefab.Copy       = {};
        prefab.Paste      = {};
        prefab.Draw       = DrawPrefabInstance;
        ConfigureCreation(prefab);
        prefab.CreateOrder = 0;

        auto& mesh     = registry.Register<MeshComponent>("Mesh", ICON_FA_CUBE, "Rendering");
        mesh.IconRank  = 5;
        mesh.CanRemove = [](Entity e) { return !IsPrefabPart(e); };
        mesh.Reset     = {};
        mesh.Copy      = {};
        mesh.Paste     = {};
        mesh.Draw      = DrawMesh;
        // Exclusive with an editable mesh, which renders the entity itself.
        mesh.CanAdd = [](Entity e) { return !e.HasComponent<EditableMeshComponent>() && !IsPrefabPart(e); };
        mesh.Overridden = [](Entity e, Scene& scene) {
            const auto* change = PartOverride(e, scene);
            return change && !change->Materials.empty();
        };
        mesh.Revert = [](Entity e, Scene& scene) {
            const auto* change = PartOverride(e, scene);
            if (!change)
                return;
            const auto  slots = change->Materials;
            const auto& owned = e.GetComponent<PrefabOwnedComponent>();
            Entity      root  = scene.GetEntityByUUID(owned.Instance);
            for (const auto& [slot, material] : slots)
                scene.SetPrefabMaterialOverride(root, owned.NodeKey, slot, {});
        };

        auto& editable     = registry.Register<EditableMeshComponent>("Editable Mesh", ICON_FA_SHAPES, "Rendering");
        editable.IconRank  = 5;
        editable.CanAdd    = [](Entity e) { return !e.HasComponent<MeshComponent>() && !IsPrefabPart(e); };
        editable.Add = AddEditorMesh;
        editable.Reset     = {};
        editable.Draw      = DrawEditableMesh;
        editable.CreateMenu  = "3D Object";
        editable.CreateOrder = 0;
        for (int type = 0; type <= int(ShapeType::Prism); ++type)
            editable.CreateItems.push_back(
                {ShapeName(ShapeType(type)), nullptr, [type](Entity e) { CreateShape(e, ShapeType(type)); }});

        // Added with skinned prefabs (which know their skeleton); not added by hand.
        auto& animator    = registry.Register<AnimatorComponent>("Animator", ICON_FA_PERSON_RUNNING, "Animation");
        animator.IconRank = 4;
        animator.Add      = {};
        animator.CanRemove = [](Entity e) {
            if (!e.HasComponent<PrefabInstanceComponent>() || e.HasComponent<IKComponent>() ||
                e.HasComponent<ShapeKeysComponent>())
                return true;
            const auto& prefab = e.GetComponent<PrefabInstanceComponent>();
            return !prefab.GeneratedAnimatorSkeleton.IsValid() &&
                   (!prefab.Source || !prefab.Source->GetMeshData().Skeleton.IsValid());
        };
        animator.Reset    = {};
        animator.Copy     = {};
        animator.Paste    = {};
        animator.Draw     = DrawAnimator;

        // On the model root, beside its Animator (or alone, on the bind pose).
        auto& ik    = registry.Register<IKComponent>("IK", ICON_FA_LINK, "Animation");
        ik.IconRank = 8;
        ik.Draw     = DrawIK;
        registry.Register<PoseDriverComponent>("Pose Driver", ICON_FA_LINK, "Animation").Draw = DrawPoseDrivers;

        auto& aim       = registry.Register<AimConstraintComponent>("Aim Constraint", ICON_FA_CROSSHAIRS, "Animation");
        aim.Draw        = DrawAimConstraint;
        aim.IconRank    = 9;
        ConfigureCreation(aim);
        aim.CreateOrder = 20;
        auto& anchor = registry.Register<SurfaceAnchorComponent>("Surface Anchor", ICON_FA_CROSSHAIRS, "Animation");
        anchor.Draw = DrawSurfaceAnchor;
        anchor.IconRank = 9;
        ConfigureCreation(anchor);
        anchor.CreateOrder = 22;
        auto& parentConstraint = registry.Register<MultiParentConstraintComponent>(
            "Multi-Parent Constraint", ICON_FA_CROSSHAIRS, "Animation");
        parentConstraint.Draw        = DrawMultiParentConstraint;
        parentConstraint.IconRank    = 9;
        ConfigureCreation(parentConstraint);
        parentConstraint.CreateOrder = 21;

        auto& shapeKeys    = registry.Register<ShapeKeysComponent>("Shape Keys", ICON_FA_FACE_SMILE, "Animation");
        shapeKeys.IconRank = 8;
        shapeKeys.Draw     = DrawShapeKeys;

        auto& timeline    = registry.Register<TimelinePlayerComponent>("Timeline Player", ICON_FA_FILM, "Animation");
        timeline.IconRank = 7;
        timeline.Draw     = DrawTimelinePlayer;

        auto& screen    = registry.Register<UIScreenComponent>("Screen UI", ICON_FA_DESKTOP, "UI");
        screen.IconRank = 6;
        screen.Draw     = DrawUIScreen;

        auto& world    = registry.Register<UIWorldComponent>("World UI", ICON_FA_TABLET, "UI");
        world.IconRank = 6;
        world.Draw     = DrawUIWorld;

        auto& drivers = registry.Register<MaterialParameterDriversComponent>(
            "Material Parameter Drivers", ICON_FA_SLIDERS, "Rendering");
        drivers.IconRank = 9;
        drivers.Draw     = DrawMaterialParameterDrivers;

        registry.Register<LineComponent>("Line", ICON_FA_WAND_MAGIC_SPARKLES, "Effects").Draw   = DrawLine;
        registry.Register<TrailComponent>("Trail", ICON_FA_WAND_MAGIC_SPARKLES, "Effects").Draw = DrawTrail;
        registry.Register<SortingGroupComponent>("Sorting Group", ICON_FA_IMAGE, "Rendering").Draw =
            [](Entity, ComponentUI&) {};
        registry.Register<SpriteMaskComponent>("Sprite Mask", ICON_FA_IMAGE, "Rendering").Draw     = DrawSpriteMask;
        auto& frames    = registry.Register<SpriteAnimatorComponent>("Sprite Animator", ICON_FA_IMAGE, "Rendering");
        frames.Draw     = DrawSpriteAnimator;
        auto& sprite    = registry.Register<SpriteRendererComponent>("Sprite Renderer", ICON_FA_IMAGE, "Rendering");
        sprite.IconRank = 6;
        sprite.Add      = AddEditorSprite;
        // Reset keeps the texture: it restores colour and tiling only.
        sprite.Reset = ResetEditorSprite;
        sprite.Draw       = DrawSprite;
        ConfigureCreation(sprite);
        sprite.CreateOrder = 4;

        // Plays a VideoClip into a Video render texture that materials sample.
        auto& video    = registry.Register<VideoPlayerComponent>("Video Player", ICON_FA_CLAPPERBOARD, "Rendering");
        video.IconRank = 6;
        video.Draw     = DrawVideoPlayer;
        // Reset keeps the clip and the target: it restores playback and the clock.
        video.Reset = ResetEditorVideo;
        ConfigureCreation(video);
        video.CreateOrder = 6;

        auto& directional    = registry.Register<DirLightComponent>("Directional Light", ICON_FA_SUN, "Lighting");
        directional.IconRank = 2;
        directional.Add      = [](Entity e) { DefaultDirectionalLight(e.AddComponent<DirLightComponent>()); };
        directional.Reset    = [](Entity e) { e.PatchComponent<DirLightComponent>(DefaultDirectionalLight); };
        directional.Draw     = DrawDirectionalLight;
        ConfigureCreation(directional);
        directional.CreateOrder = 2;

        auto& point      = registry.Register<PointLightComponent>("Point Light", ICON_FA_LIGHTBULB, "Lighting");
        point.IconRank   = 3;
        point.Add        = [](Entity e) { DefaultPointLight(e.AddComponent<PointLightComponent>()); };
        point.Reset      = [](Entity e) { e.PatchComponent<PointLightComponent>(DefaultPointLight); };
        point.Draw       = DrawPointLight;
        ConfigureCreation(point);
        point.CreateOrder = 3;

        auto& probe = registry.Register<ReflectionProbeComponent>("Reflection Probe", ICON_FA_CUBE, "Lighting");
        probe.Draw = DrawReflectionProbe;
        registry.Register<VolumeComponent>("Volume", ICON_FA_CUBE, "Lighting").Draw = DrawVolume;
        registry.Register<IrradianceVolumeComponent>("Irradiance Volume", ICON_FA_CUBE, "Lighting").Draw = DrawIrradianceVolume;

        auto& spot       = registry.Register<SpotLightComponent>("Spot Light", ICON_FA_LIGHTBULB, "Lighting");
        spot.IconRank    = 4;
        spot.Draw        = DrawSpotLight;
        ConfigureCreation(spot);
        spot.CreateOrder = 4;

        registry.Register<Light2DComponent>("Light 2D", ICON_FA_LIGHTBULB, "Lighting").Draw            = DrawLight2D;
        registry.Register<ShadowCaster2DComponent>("Shadow Caster 2D", ICON_FA_IMAGE, "Lighting").Draw = DrawCaster2D;
        auto& area       = registry.Register<AreaLightComponent>("Area Light", ICON_FA_LIGHTBULB, "Lighting");
        area.IconRank    = 5;
        area.Draw        = DrawAreaLight;
        ConfigureCreation(area);
        area.CreateOrder = 5;

        auto& fog       = registry.Register<FogVolumeComponent>("Fog Volume", ICON_FA_GLOBE, "Lighting");
        fog.Draw        = DrawFogVolume;
        ConfigureCreation(fog);
        fog.CreateOrder = 6;

        auto& audioSource       = registry.Register<AudioSourceComponent>("Audio Source", ICON_FA_VOLUME_HIGH, "Audio");
        audioSource.IconRank    = 6;
        audioSource.Draw        = DrawAudioSource;
        ConfigureCreation(audioSource);
        audioSource.CreateOrder = 0;

        auto& reverbZone =
            registry.Register<AudioReverbZoneComponent>("Audio Reverb Zone", ICON_FA_HEADPHONES, "Audio");
        reverbZone.Draw = DrawAudioReverbZone;
        ConfigureCreation(reverbZone);
        reverbZone.CreateOrder = 2;
        auto& listener       = registry.Register<AudioListenerComponent>("Audio Listener", ICON_FA_HEADPHONES, "Audio");
        listener.IconRank    = 7;
        listener.Draw        = DrawAudioListener;
        ConfigureCreation(listener);
        listener.CreateOrder = 1;

        auto& musicSet    = registry.Register<MusicSetPlayerComponent>("Music Set Player", ICON_FA_MUSIC, "Audio");
        musicSet.IconRank = 7;
        musicSet.Draw     = DrawMusicSetPlayer;

        // Physics: bodies, colliders, characters, joints and fields.
        auto& body    = registry.Register<RigidBodyComponent>("Rigid Body", ICON_FA_WEIGHT_HANGING, "Physics");
        body.IconRank = 10;
        body.Draw     = DrawRigidBody;

        auto& box    = registry.Register<BoxColliderComponent>("Box Collider", ICON_FA_BOX, "Physics");
        box.IconRank = 11;
        box.Draw     = DrawBoxCollider;

        auto& sphere    = registry.Register<SphereColliderComponent>("Sphere Collider", ICON_FA_BASEBALL, "Physics");
        sphere.IconRank = 11;
        sphere.Draw     = DrawSphereCollider;

        auto& capsule    = registry.Register<CapsuleColliderComponent>("Capsule Collider", ICON_FA_CAPSULES, "Physics");
        capsule.IconRank = 11;
        capsule.Draw     = DrawCapsuleCollider;

        auto& meshCollider = registry.Register<MeshColliderComponent>("Mesh Collider", ICON_FA_DRAW_POLYGON, "Physics");
        meshCollider.IconRank = 11;
        meshCollider.Draw     = DrawMeshCollider;

        auto& controller =
            registry.Register<CharacterControllerComponent>("Character Controller", ICON_FA_PERSON_WALKING, "Physics");
        controller.IconRank = 9;
        controller.Draw     = DrawCharacterController;

        auto& joint    = registry.Register<JointComponent>("Joint", ICON_FA_LINK, "Physics");
        joint.IconRank = 10;
        joint.Draw     = DrawJoint;

        auto& wind       = registry.Register<WindZoneComponent>("Wind Zone", ICON_FA_WIND, "Physics");
        wind.IconRank    = 9;
        wind.Draw        = DrawWindZone;
        ConfigureCreation(wind);
        wind.CreateOrder = 6;

        auto& field       = registry.Register<ForceFieldComponent>("Force Field", ICON_FA_TORNADO, "Physics");
        field.IconRank    = 9;
        field.Draw        = DrawForceField;
        ConfigureCreation(field);
        field.CreateOrder = 7;

        // Ragdolls and vehicles go on existing characters and chassis (Add Component).
        auto& ragdoll    = registry.Register<RagdollComponent>("Ragdoll", ICON_FA_PERSON_FALLING, "Physics");
        ragdoll.IconRank = 9;
        ragdoll.Draw     = DrawRagdoll;

        auto& vehicle    = registry.Register<VehicleComponent>("Vehicle", ICON_FA_CAR, "Physics");
        vehicle.IconRank = 9;
        vehicle.Add      = AddEditorVehicle;
        vehicle.Reset    = ResetEditorVehicle;
        vehicle.Draw     = DrawVehicle;

        // Secondary motion: spring bones and cloth on characters, and the colliders they share.
        auto& spring    = registry.Register<SpringBoneComponent>("Spring Bone", ICON_FA_BONE, "Physics");
        spring.IconRank = 9;
        spring.Draw     = DrawSpringBone;

        auto& geometry  = registry.Register<GeometryCacheComponent>("Geometry Cache", ICON_FA_FILM, "Rendering");
        geometry.CanAdd = [](Entity e) { return e.HasComponent<MeshComponent>(); };
        geometry.Draw   = DrawGeometryCache;

        auto& cloth    = registry.Register<ClothComponent>("Cloth", ICON_FA_SHIRT, "Physics");
        cloth.IconRank = 9;
        cloth.Draw     = DrawCloth;

        auto& motionCollider =
            registry.Register<MotionColliderComponent>("Motion Collider", ICON_FA_BASEBALL, "Physics");
        motionCollider.IconRank    = 11;
        motionCollider.Draw        = DrawMotionCollider;
        ConfigureCreation(motionCollider);
        motionCollider.CreateOrder = 8;

        auto& particles =
            registry.Register<ParticleSystemComponent>("Particle System", ICON_FA_WAND_MAGIC_SPARKLES, "Rendering");
        particles.IconRank = 9;
        particles.Draw     = DrawParticleSystem;
        ConfigureCreation(particles);
        particles.CreateOrder = 7;

        auto& script    = registry.Register<ScriptComponent>("Script", ICON_FA_CODE, "Scripting");
        script.IconRank = 7;
        script.Reset    = {};
        script.Overridden = [](Entity e, Scene& scene) {
            const auto* change = PartOverride(e,scene);
            return change && change->Scripts.has_value();
        };
        script.Revert = [](Entity e, Scene& scene) {
            const auto& owned = e.GetComponent<PrefabOwnedComponent>();
            auto root = scene.GetEntityByUUID(owned.Instance);
            const auto& nodes = root.GetComponent<PrefabInstanceComponent>().Nodes;
            auto it = nodes.find(owned.NodeKey);
            if (it == nodes.end()) return;
            if (it->second.BaseScripts.Entries.empty())
                e.RemoveComponent<ScriptComponent>();
            else
                e.SetComponent<ScriptComponent>(it->second.BaseScripts);
            scene.CapturePrefabOverrides();
        };
        script.Draw     = DrawScript;
    }
} // namespace Kans
