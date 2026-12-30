#include "EntityCreation.h"
#include "Kans3D/Animation/DeformationComponents.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Physics/Scene/PhysicsComponents.h"
#include "Kans3D/Scene/Components/ComponentRegistry.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/UI/UIComponents.h"
#include "KansEditorCore/Audio/AudioEditing.h"
#include "SceneHistory.h"
namespace Kans
{
    namespace ComponentEditors
    {
        const char* ShapeName(ShapeType type)
        {
            static const char* names[] = {
                "Cube", "Plane", "Sphere", "Cylinder", "Cone", "Torus", "Stairs", "Arch", "Pipe", "Prism"};
            return names[int(type)];
        }
        void CreateShape(Entity entity, ShapeType type)
        {
            EditableMeshComponent component;
            component.Shape       = ShapeDesc {};
            component.Shape->Type = type;
            RegenerateShape(component);
            // Rest the new shape on the ground plane instead of half below it.
            float bottom = 0.0f;
            if (!component.Mesh.Positions.empty())
            {
                bottom = component.Mesh.Positions.front().y;
                for (const auto& p : component.Mesh.Positions)
                    bottom = p.y < bottom ? p.y : bottom;
            }
            entity.AddComponent<EditableMeshComponent>(std::move(component));
            entity.PatchComponent<TransformComponent>([&](TransformComponent& t) { t.Position.y -= bottom; });
        }

    } // namespace ComponentEditors
    Entity
    PlaceEntity(Scene& scene, const std::string& name, Entity parent, std::optional<glm::vec3> position)
    {
        Entity entity = scene.CreateEntity(name);
        if (parent)
            scene.SetParent(entity, parent);
        if (position)
        {
            glm::mat4 world = scene.GetWorldTransform(entity);
            world[3]        = glm::vec4(*position, 1.0f);
            scene.SetWorldTransform(entity, world);
        }
        return entity;
    }

    Entity
    PlaceModel(Scene& scene, AssetID model, const std::string& name, UUID parent, std::optional<glm::vec3> position)
    {
        auto entity                             = scene.InstantiatePrefab(model, {}, parent);
        entity.GetComponent<TagComponent>().Tag = name;
        if (position)
        {
            auto world = scene.GetWorldTransform(entity);
            world[3]   = glm::vec4(*position, 1.0f);
            scene.SetWorldTransform(entity, world);
        }
        return entity;
    }

    std::vector<Entity> PlaceDroppedAssets(Scene&                             scene,
                                           SceneHistory&                      history,
                                           Entity                             parent,
                                           std::optional<glm::vec3>           position,
                                           const std::vector<DroppedAsset>&   assets,
                                           bool                               topView,
                                           const std::function<void(Entity)>& snap)
    {
        std::vector<Entity> placed;
        for (const auto& asset : assets)
        {
            if (asset.Type == AssetType::Model || asset.Type == AssetType::Prefab)
                placed.push_back(
                    PlaceModel(scene, asset.ID, asset.Name, parent ? parent.GetUUID() : UUID(0), position));
            else if (asset.Type == AssetType::AudioClip)
                placed.push_back(AudioEditing::PlaceAudioSource(scene, asset.ID, asset.Name, parent, position));
            else
            {
                auto entity = PlaceEntity(scene, asset.Name, parent, position);
                if (asset.Type == AssetType::VideoClip)
                    entity.AddComponent<VideoPlayerComponent>().Clip = asset.ID;
                else
                {
                    if (topView)
                        scene.SetWorldTransform(
                            entity,
                            glm::rotate(scene.GetWorldTransform(entity), -glm::half_pi<float>(), glm::vec3(1, 0, 0)));
                    AddEditorSprite(entity);
                    auto& sprite = entity.GetComponent<SpriteRendererComponent>();
                    (asset.Type == AssetType::Sprite ? sprite.Sprite : sprite.Texture) = asset.ID;
                }
                placed.push_back(entity);
            }
        }
        if (snap && position)
            for (Entity entity : placed)
                if (entity && entity.HasComponent<SpriteRendererComponent>())
                    snap(entity);
        history.Record(scene);
        return placed;
    }

    void ResetEditorText(Entity e)
    {
        e.PatchComponent<TextComponent>([](auto& c) {
            TextComponent style;
            style.Text = c.Text;
            style.Font = c.Font;
            c          = style;
        });
    }
    void AddEditorSprite(Entity e) { e.AddComponent<SpriteRendererComponent>().Material = SpriteLitMaterialID(); }
    void ResetEditorSprite(Entity e)
    {
        e.PatchComponent<SpriteRendererComponent>([](auto& c) {
            c.Color        = glm::vec4(1.0f);
            c.TilingFactor = 1.0f;
        });
    }
    void ResetEditorVideo(Entity e)
    {
        e.PatchComponent<VideoPlayerComponent>([](auto& c) {
            VideoPlayerComponent playback;
            playback.Clip   = c.Clip;
            playback.Target = c.Target;
            c               = playback;
        });
    }
    void AddEditorMesh(Entity e)
    {
        EditableMeshComponent cube;
        cube.Shape = ShapeDesc {};
        RegenerateShape(cube);
        e.AddComponent<EditableMeshComponent>(std::move(cube));
    }

    void ResetEditorPrefab(Entity e)
    {
        e.PatchComponent<PrefabInstanceComponent>([](auto& p) { p.Overrides.clear(); });
    }
    // Physics serialization requires at least one wheel.
    static VehicleComponent EditorVehicle()
    {
        VehicleComponent vehicle;
        vehicle.Wheels.resize(4);
        vehicle.Wheels[2].Axle = vehicle.Wheels[3].Axle = 1;
        return vehicle;
    }
    void                             AddEditorVehicle(Entity e) { e.AddComponent<VehicleComponent>(EditorVehicle()); }
    void                             ResetEditorVehicle(Entity e) { e.SetComponent(EditorVehicle()); }
    void                             AddEditorText(Entity e) { e.AddComponent<TextComponent>().Text = "Text"; }
    const std::vector<EntityPreset>& CreationPresets()
    {
        static const std::vector<EntityPreset> presets = {
            {typeid(TextComponent), "Text", AddEditorText},
            {typeid(CameraComponent),
             "Camera",
             [](Entity e) {
                 auto& camera   = e.AddComponent<CameraComponent>();
                 camera.Primary = false;
                 camera.Draw    = true;
             }},
            {typeid(PrefabInstanceComponent), "Model", [](Entity e) { e.AddComponent<PrefabInstanceComponent>(); }},
            {typeid(AimConstraintComponent),
             "Aim Constraint",
             [](Entity e) { e.AddComponent<AimConstraintComponent>(); }},
            {typeid(SurfaceAnchorComponent),
             "Surface Anchor",
             [](Entity e) { e.AddComponent<SurfaceAnchorComponent>(); }},
            {typeid(MultiParentConstraintComponent),
             "Multi-Parent Constraint",
             [](Entity e) { e.AddComponent<MultiParentConstraintComponent>(); }},
            {typeid(SpriteRendererComponent), "Sprite", AddEditorSprite},
            {typeid(VideoPlayerComponent), "Video Player", [](Entity e) { e.AddComponent<VideoPlayerComponent>(); }},
            {typeid(DirLightComponent), "Directional Light", [](Entity e) { e.AddComponent<DirLightComponent>(); }},
            {typeid(PointLightComponent), "Point Light", [](Entity e) { e.AddComponent<PointLightComponent>(); }},
            {typeid(SpotLightComponent), "Spot Light", [](Entity e) { e.AddComponent<SpotLightComponent>(); }},
            {typeid(Light2DComponent), "Light 2D", [](Entity e) { e.AddComponent<Light2DComponent>(); }},
            {typeid(ShadowCaster2DComponent),
             "Shadow Caster 2D",
             [](Entity e) { e.AddComponent<ShadowCaster2DComponent>(); }},
            {typeid(AreaLightComponent), "Area Light", [](Entity e) { e.AddComponent<AreaLightComponent>(); }},
            {typeid(FogVolumeComponent), "Fog Volume", [](Entity e) { e.AddComponent<FogVolumeComponent>(); }},
            {typeid(AudioSourceComponent), "Audio Source", [](Entity e) { e.AddComponent<AudioSourceComponent>(); }},
            {typeid(AudioListenerComponent),
             "Audio Listener",
             [](Entity e) { e.AddComponent<AudioListenerComponent>(); }},
            {typeid(AudioReverbZoneComponent),
             "Reverb Zone",
             [](Entity e) { e.AddComponent<AudioReverbZoneComponent>(); }},
            {typeid(ParticleSystemComponent),
             "Particle System",
             [](Entity e) { e.AddComponent<ParticleSystemComponent>(); }},
            {typeid(WindZoneComponent),
             "Wind Zone",
             [](Entity e) { e.AddComponent<WindZoneComponent>().Strength = 1.0f; }},
            {typeid(ForceFieldComponent),
             "Force Field",
             [](Entity e) {
                 auto& f  = e.AddComponent<ForceFieldComponent>();
                 f.Type   = FieldType::Radial;
                 f.Shape  = FieldShape::Sphere;
                 f.Radius = 2.0f;
             }},
            {typeid(MotionColliderComponent), "Motion Collider", [](Entity e) {
                 e.AddComponent<MotionColliderComponent>();
             }}};
        return presets;
    }
    void ConfigureCreation(ComponentEntry& entry)
    {
        for (auto& preset : CreationPresets())
            if (preset.Type == entry.Type)
            {
                entry.CreateName = preset.Name;
                entry.Create     = preset.Create;
                return;
            }
        throw std::logic_error("Missing creation preset for " + entry.Name);
    }
} // namespace Kans
