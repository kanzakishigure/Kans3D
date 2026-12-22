#include "ComponentEditors.h"
#include "Kans3D/Animation/AnimatorComponent.h"
#include "Kans3D/Animation/DeformationComponents.h"
#include "Kans3D/Physics/PhysicsComponents.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Scene/Components.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Timeline/Timeline.h"
#include "Kans3D/UI/UIComponents.h"
#include "UI/EditorIcons.h"
#include "UI/PropertyGrid.h"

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

    void RegisterBuiltinComponents(ComponentRegistry& registry)
    {
        using namespace ComponentEditors;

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
        text.Add      = [](Entity e) { e.AddComponent<TextComponent>().Text = "Text"; };
        // Reset keeps the string and the font: it restores the style.
        text.Reset = [](Entity e) {
            e.PatchComponent<TextComponent>([](auto& c) {
                TextComponent style;
                style.Text = c.Text;
                style.Font = c.Font;
                c          = style;
            });
        };
        text.Draw        = DrawTextComponent;
        text.CreateName  = "Text";
        text.CreateOrder = 5;
        text.Create      = text.Add;

        auto& camera    = registry.Register<CameraComponent>("Camera", ICON_FA_VIDEO, "Rendering");
        camera.IconRank = 1;
        camera.Draw     = DrawCamera;
        camera.CreateName = "Camera";
        camera.CreateOrder = 1;
        // A camera created from the Hierarchy does not take over the primary view.
        camera.Create = [](Entity e) { e.AddComponent<CameraComponent>().Primary = false; };

        auto& prefab      = registry.Register<PrefabInstanceComponent>("Prefab", ICON_FA_CUBES, "Rendering");
        prefab.IconRank   = 4;
        prefab.CanRemove  = [](Entity e) { return !IsPrefabPart(e); };
        prefab.Reset      = [](Entity e) { e.PatchComponent<PrefabInstanceComponent>([](auto& p) { p.Overrides.clear(); }); };
        prefab.Copy       = {};
        prefab.Paste      = {};
        prefab.Draw       = DrawPrefabInstance;
        prefab.CreateName = "Model";
        prefab.CreateOrder = 0;
        prefab.Create     = [](Entity e) { e.AddComponent<PrefabInstanceComponent>(); };

        auto& mesh     = registry.Register<MeshComponent>("Mesh", ICON_FA_CUBE, "Rendering");
        mesh.IconRank  = 5;
        mesh.CanRemove = [](Entity e) { return !IsPrefabPart(e); };
        mesh.Reset     = {};
        mesh.Copy      = {};
        mesh.Paste     = {};
        mesh.Draw      = DrawMesh;
        // Exclusive with an editable mesh, which renders the entity itself.
        mesh.CanAdd = [](Entity e) { return !e.HasComponent<EditableMeshComponent>(); };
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
        editable.Add       = [](Entity e) {
            EditableMeshComponent cube;
            cube.Shape = ShapeDesc {};
            RegenerateShape(cube);
            e.AddComponent<EditableMeshComponent>(std::move(cube));
        };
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
        aim.CreateName  = "Aim Constraint";
        aim.CreateOrder = 20;
        aim.Create      = aim.Add;
        auto& anchor = registry.Register<SurfaceAnchorComponent>("Surface Anchor", ICON_FA_CROSSHAIRS, "Animation");
        anchor.Draw = DrawSurfaceAnchor;
        anchor.IconRank = 9;
        anchor.CreateName = "Surface Anchor";
        anchor.CreateOrder = 22;
        anchor.Create = anchor.Add;
        auto& parentConstraint = registry.Register<MultiParentConstraintComponent>(
            "Multi-Parent Constraint", ICON_FA_CROSSHAIRS, "Animation");
        parentConstraint.Draw        = DrawMultiParentConstraint;
        parentConstraint.IconRank    = 9;
        parentConstraint.CreateName  = "Multi-Parent Constraint";
        parentConstraint.CreateOrder = 21;
        parentConstraint.Create      = parentConstraint.Add;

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

        auto& sprite    = registry.Register<SpriteRendererComponent>("Sprite Renderer", ICON_FA_IMAGE, "Rendering");
        sprite.IconRank = 6;
        sprite.Add      = [](Entity e) { e.AddComponent<SpriteRendererComponent>(); };
        // Reset keeps the texture: it restores colour and tiling only.
        sprite.Reset = [](Entity e) {
            e.PatchComponent<SpriteRendererComponent>([](auto& c) {
                c.Color        = glm::vec4(1.0f);
                c.TilingFactor = 1.0f;
            });
        };
        sprite.Draw       = DrawSprite;
        sprite.CreateName = "Sprite";
        sprite.CreateOrder = 4;
        sprite.Create     = sprite.Add;

        // Plays a VideoClip into a Video render texture that materials sample.
        auto& video    = registry.Register<VideoPlayerComponent>("Video Player", ICON_FA_CLAPPERBOARD, "Rendering");
        video.IconRank = 6;
        video.Draw     = DrawVideoPlayer;
        // Reset keeps the clip and the target: it restores playback and the clock.
        video.Reset = [](Entity e) {
            e.PatchComponent<VideoPlayerComponent>([](auto& c) {
                VideoPlayerComponent playback;
                playback.Clip   = c.Clip;
                playback.Target = c.Target;
                c               = playback;
            });
        };
        video.CreateName  = "Video Player";
        video.CreateOrder = 6;
        video.Create      = video.Add;

        auto& directional    = registry.Register<DirLightComponent>("Directional Light", ICON_FA_SUN, "Lighting");
        directional.IconRank = 2;
        directional.Add      = [](Entity e) { DefaultDirectionalLight(e.AddComponent<DirLightComponent>()); };
        directional.Reset    = [](Entity e) { e.PatchComponent<DirLightComponent>(DefaultDirectionalLight); };
        directional.Draw     = DrawDirectionalLight;
        directional.CreateName = "Directional Light";
        directional.CreateOrder = 2;
        directional.Create     = directional.Add;

        auto& point      = registry.Register<PointLightComponent>("Point Light", ICON_FA_LIGHTBULB, "Lighting");
        point.IconRank   = 3;
        point.Add        = [](Entity e) { DefaultPointLight(e.AddComponent<PointLightComponent>()); };
        point.Reset      = [](Entity e) { e.PatchComponent<PointLightComponent>(DefaultPointLight); };
        point.Draw       = DrawPointLight;
        point.CreateName = "Point Light";
        point.CreateOrder = 3;
        point.Create     = point.Add;

        auto& probe = registry.Register<ReflectionProbeComponent>("Reflection Probe", ICON_FA_CUBE, "Lighting");
        probe.Draw = DrawReflectionProbe;
        registry.Register<VolumeComponent>("Volume", ICON_FA_CUBE, "Lighting").Draw = DrawVolume;
        registry.Register<IrradianceVolumeComponent>("Irradiance Volume", ICON_FA_CUBE, "Lighting").Draw = DrawIrradianceVolume;

        auto& spot       = registry.Register<SpotLightComponent>("Spot Light", ICON_FA_LIGHTBULB, "Lighting");
        spot.IconRank    = 4;
        spot.Draw        = DrawSpotLight;
        spot.CreateName  = "Spot Light";
        spot.CreateOrder = 4;
        spot.Create      = spot.Add;

        auto& area       = registry.Register<AreaLightComponent>("Area Light", ICON_FA_LIGHTBULB, "Lighting");
        area.IconRank    = 5;
        area.Draw        = DrawAreaLight;
        area.CreateName  = "Area Light";
        area.CreateOrder = 5;
        area.Create      = area.Add;

        auto& fog       = registry.Register<FogVolumeComponent>("Fog Volume", ICON_FA_GLOBE, "Lighting");
        fog.Draw        = DrawFogVolume;
        fog.CreateName  = "Fog Volume";
        fog.CreateOrder = 6;
        fog.Create      = fog.Add;

        auto& audioSource       = registry.Register<AudioSourceComponent>("Audio Source", ICON_FA_VOLUME_HIGH, "Audio");
        audioSource.IconRank    = 6;
        audioSource.Draw        = DrawAudioSource;
        audioSource.CreateName  = "Audio Source";
        audioSource.CreateOrder = 0;
        audioSource.Create      = audioSource.Add;

        auto& reverbZone =
            registry.Register<AudioReverbZoneComponent>("Audio Reverb Zone", ICON_FA_HEADPHONES, "Audio");
        reverbZone.Draw      = DrawAudioReverbZone;
        auto& listener       = registry.Register<AudioListenerComponent>("Audio Listener", ICON_FA_HEADPHONES, "Audio");
        listener.IconRank    = 7;
        listener.Draw        = DrawAudioListener;
        listener.CreateName  = "Audio Listener";
        listener.CreateOrder = 1;
        listener.Create      = listener.Add;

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
        wind.CreateName  = "Wind Zone";
        wind.CreateOrder = 6;
        wind.Create      = [](Entity e) { e.AddComponent<WindZoneComponent>().Strength = 1.0f; };

        auto& field       = registry.Register<ForceFieldComponent>("Force Field", ICON_FA_TORNADO, "Physics");
        field.IconRank    = 9;
        field.Draw        = DrawForceField;
        field.CreateName  = "Force Field";
        field.CreateOrder = 7;
        // A radial sphere: pushes bodies out of a 2 m ball.
        field.Create = [](Entity e) {
            auto& f  = e.AddComponent<ForceFieldComponent>();
            f.Type   = FieldType::Radial;
            f.Shape  = FieldShape::Sphere;
            f.Radius = 2.0f;
        };

        // Ragdolls and vehicles go on existing characters and chassis (Add Component).
        auto& ragdoll    = registry.Register<RagdollComponent>("Ragdoll", ICON_FA_PERSON_FALLING, "Physics");
        ragdoll.IconRank = 9;
        ragdoll.Draw     = DrawRagdoll;

        auto& vehicle    = registry.Register<VehicleComponent>("Vehicle", ICON_FA_CAR, "Physics");
        vehicle.IconRank = 9;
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
        motionCollider.CreateName  = "Motion Collider";
        motionCollider.CreateOrder = 8;
        motionCollider.Create      = [](Entity e) { e.AddComponent<MotionColliderComponent>(); };

        auto& particles =
            registry.Register<ParticleSystemComponent>("Particle System", ICON_FA_WAND_MAGIC_SPARKLES, "Rendering");
        particles.IconRank = 9;
        particles.Draw     = DrawParticleSystem;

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
