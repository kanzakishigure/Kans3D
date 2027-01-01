#include "SceneOperations.h"
#include <exception>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <utility>
#include "Kans3D/Renderer/View/Sorting.h"
#include "Kans3D/Tiles/Tilemap.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <charconv>
#include <cmath>
#include <set>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Animation/AnimationData.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/MaterialBindings.h"
#include "Kans3D/Asset/Runtime/TextureData.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Core/Utilities/YamlFields.h"
#include "Kans3D/Physics/PhysicsSerialization.h"
#include "Kans3D/Project/SourceTransaction.h"
#include "Kans3D/Scene/Prefab/AuthoredPrefab.h"
#include "Kans3D/Scene/Components/SortingOrder.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Environment/FogFields.h"
#include "Kans3D/Scene/Environment/LightFields.h"
#include "Kans3D/Scene/Prefab/PrefabReferences.h"
#include "Kans3D/Scene/Serialization/SceneAssetReferences.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"
#include "Kans3D/Physics/TwoD/PhysicsComponents2D.h"
#include "Kans3D/Scene/Environment/VolumeProfile.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "Kans3D/Text/FontAsset.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "Kans3D/UI/UIAsset.h"
#include "KansEditorCore/Physics/ColliderFields.h"
#include "KansEditorCore/Animation/ControllerEditing.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "EntityCreation.h"
#include "KansEditorCore/Script/GeneratedScriptFields.h"
#include "KansEditorCore/Physics/PhysicsEditing.h"
#include "SceneFieldTypes.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include "SceneComponentCommands.h"
#include "SceneCommandFields.h"
#include "ScenePrefabCommands.h"

namespace Kans
{
    using namespace SceneCommand;

    namespace
    {
        bool Equivalent(const J& actual, const J& requested)
        {
            if (actual == requested)
                return true;
            if (actual.is_number() && requested.is_number() &&
                !(actual.is_number_integer() && requested.is_number_integer()))
            {
                const double x = actual.get<double>(), y = requested.get<double>();
                return std::isfinite(x) && std::isfinite(y) &&
                       std::abs(x - y) <= 2 * FLT_EPSILON * std::max(std::abs(x), std::abs(y));
            }
            if (actual.type() != requested.type() || actual.size() != requested.size())
                return false;
            if (actual.is_array())
            {
                for (size_t i = 0; i < actual.size(); ++i)
                    if (!Equivalent(actual[i], requested[i]))
                        return false;
                return true;
            }
            if (actual.is_object())
            {
                for (auto& [k, v] : requested.items())
                    if (!actual.contains(k) || !Equivalent(actual.at(k), v))
                        return false;
                return true;
            }
            return false;
        }

        struct Location
        {
            UUID               Parent = 0, Before = 0;
            TransformComponent Transform;
            std::optional<PrefabAttachmentComponent> Attachment;
            Location(Scene& scene, Entity e) : Transform(e.GetComponent<TransformComponent>())
            {
                if (e.HasComponent<PrefabAttachmentComponent>())
                    Attachment = e.GetComponent<PrefabAttachmentComponent>();
                auto parent = scene.GetParent(e);
                if (parent)
                    Parent = parent.GetUUID();
                const auto& siblings =
                    parent ? parent.GetComponent<RelationshipComponent>().Children : scene.RootOrder();
                if (!siblings.empty() && siblings.back() != e.GetUUID())
                {
                    auto it = std::find(siblings.begin(), siblings.end(), e.GetUUID());
                    if (it != siblings.end() && ++it != siblings.end())
                        Before = *it;
                }
            }
            void Restore(Scene& scene, Entity item) const
            {
                auto parent = scene.GetEntityByUUID(Parent);
                if (Attachment)
                {
                    parent = scene.GetEntityByUUID(Scene::PrefabEntityUUID(Attachment->Instance, Attachment->NodeKey));
                    if (!parent)
                        parent = scene.PendingPrefabParent(*Attachment);
                }
                Require((!Parent || parent) && scene.SetParent(item, parent, scene.GetEntityByUUID(Before), false),
                        "Cannot restore the previous parent");
                if (Attachment)
                {
                    if (item.HasComponent<PrefabAttachmentComponent>())
                        item.SetComponent(*Attachment);
                    else
                        item.AddComponent<PrefabAttachmentComponent>(*Attachment);
                }
            }
        };

        Change RememberMove(Scene& scene, Entity e)
        {
            return [id = e.GetUUID(), location = Location(scene, e)](Scene& current) mutable {
                auto     item = current.GetEntityByUUID(id);
                Location other(current, item);
                location.Restore(current, item);
                item.SetComponent(location.Transform);
                location = other;
            };
        }
        // The same change removes a live branch or puts back its authored entities.
        Change RememberBranch(Scene& scene, Entity root, std::vector<UUID>& ids, bool deleting)
        {
            auto parent = scene.GetParent(root);
            if (parent)
                ids.push_back(parent.GetUUID());
            auto collect = [](Scene& source, Entity first, SceneSnapshot* saved, std::vector<UUID>* touched) {
                auto visit = [&](auto&& self, Entity item) -> void {
                    if (!item.HasComponent<PrefabOwnedComponent>())
                    {
                        if (touched)
                            touched->push_back(item.GetUUID());
                        if (saved)
                            saved->Entities.push_back(CaptureEntity(source, item.GetUUID()));
                    }
                    for (auto child : source.GetChildren(item))
                        self(self, child);
                };
                visit(visit, first);
            };
            SceneSnapshot branch;
            collect(scene, root, deleting ? &branch : nullptr, &ids);
            auto id = root.GetUUID();
            return [id, where = Location(scene, root), branch = std::move(branch), collect](Scene& current) mutable {
                if (auto live = current.GetEntityByUUID(id))
                {
                    where = Location(current, live);
                    branch.Entities.clear();
                    collect(current, live, &branch, nullptr);
                    current.DestroyEntity(live);
                    return;
                }
                branch.Name                         = current.GetName();
                branch.PictureOverride              = current.PictureOverride;
                branch.PostProcess                  = current.GetPostProcessSettings();
                branch.MaterialParameterCollections = current.GetMaterialParameterCollections();
                branch.Environment.reset();
                if (current.HasEnvironmentSettings())
                    branch.Environment = current.GetEnvironmentSettings();
                branch.RootOrder                            = {id};
                branch.Entities.front().Relationship.Parent = UUID(0);
                current.AppendSnapshot(branch);
                auto live = current.GetEntityByUUID(id);
                if (where.Parent || where.Before)
                    where.Restore(current, live);
                branch.Entities.clear();
            };
        }
        bool UsesAsset(const Node& n, const std::string& path, const std::string& id)
        {
            if (n.IsMap())
            {
                for (auto entry : n)
                {
                    auto k = entry.first.Scalar();
                    if (UsesAsset(entry.second, path.empty() ? k : path + "." + k, id))
                        return true;
                }
            }
            else if (n.IsSequence())
            {
                for (auto item : n)
                    if (UsesAsset(item, path + ".*", id))
                        return true;
            }
            else if (n.IsScalar() && n.Scalar() == id)
                return Kind(Pattern(path)).find("asset:") == 0;
            return false;
        }
    } // namespace

    namespace SceneCommand
    {
        J Execute(Scene&                                    scene,
                  const std::string&                        op,
                  const J&                                  a,
                  Journal*                                  journal   = nullptr,
                  std::vector<UUID>*                        touched   = nullptr,
                  const std::map<std::string, std::string>* aliases   = nullptr,
                  const std::function<J()>&                 assetRows = {},
                  const AssetDocuments*                     documents = nullptr,
                  PrefabWrites*                             writes = nullptr)
        {
            std::string path = a.value("path", ""), component = a.value("component", ""), name = a.value("name", "");
            if (op == "read" && !component.empty())
            {
                Require(path.empty() && !a.contains("paths"), "Specify component, path or paths");
                path = component;
            }
            if (op == "read" || op == "write" || op == "insert" || op == "erase" || op == "reorder")
                path = IndexedPath(path);
            if (op == "attach_script")
                component = "ScriptComponent";
            if (op == "add_sound")
                component = "AudioSourceComponent";
            if (op == "history")
                throw std::invalid_argument("history outside batch only");
            if (op == "components")
            {
                J shapes = J::array(), types = J::array();
                for (int i = 0; i <= int(ShapeType::Prism); ++i)
                    shapes.push_back(ComponentEditors::ShapeName(ShapeType(i)));
                for (auto& item : Types())
                    types.push_back(item.first);
                J presets = J::array();
                for (auto& preset : CreationPresets())
                    presets.push_back(preset.Name);
                static const J descriptions = {
                    {"ActiveComponent", "Enable or disable an entity."},
                    {"AnimatorComponent",
                     "Assign a skeleton and controller. In Play wait for AnimatorComponent.Ready, then read "
                     "AnimatorComponent.Playback or AnimatorComponent.Events for the last frame."},
                    {"AimConstraintComponent", "Rotate toward weighted targets."},
                    {"Light2DComponent", "Light selected sorting layers."},
                    {"ShadowCaster2DComponent", "Block 2D lights with a sprite, polygon or 2D colliders."},
                    {"AreaLightComponent", "Emit light from a rectangle or disc."},
                    {"AudioListenerComponent", "Receive spatial sound."},
                    {"AudioReverbZoneComponent", "Blend reverb inside a box or sphere."},
                    {"AudioSourceComponent", "Play a clip, event or generated sound."},
                    {"RigidBody2DComponent", "Simulate a rigid body on the project plane."},
                    {"BoxCollider2DComponent", "Collide using a rectangle."},
                    {"CircleCollider2DComponent", "Collide using a circle."},
                    {"CapsuleCollider2DComponent", "Collide using a flat capsule."},
                    {"PolygonCollider2DComponent", "Collide using an outline."},
                    {"EdgeCollider2DComponent", "Join edges into a smooth chain."},
                    {"Area2DComponent", "Apply forces inside a trigger."},
                    {"Joint2DComponent", "Connect two flat bodies."},
                    {"CharacterController2DComponent", "Move a character along a path."},
                    {"BoxColliderComponent", "Collide using a box."},
                    {"CameraComponent", "Project a scene into a view."},
                    {"CapsuleColliderComponent", "Collide using a capsule aligned to an axis."},
                    {"CharacterControllerComponent", "Move a character against obstacles."},
                    {"ClothComponent", "Simulate a deformable mesh section."},
                    {"DirLightComponent", "Illuminate the scene with parallel rays, like sunlight."},
                    {"EditableMeshComponent", "Edit vertices and faces or generate a primitive."},
                    {"FogVolumeComponent", "Add local fog in a box or sphere."},
                    {"ForceFieldComponent", "Apply forces inside a region."},
                    {"GeometryCacheComponent", "Play a recorded deformation on a mesh. Add MeshComponent first."},
                    {"IKComponent", "Solve inverse kinematics on a skeleton."},
                    {"IrradianceVolumeComponent", "Sample diffuse indirect lighting on a probe grid."},
                    {"JointComponent", "Constrain two rigid bodies or a body and the world."},
                    {"MaterialParameterDriversComponent", "Drive material parameters from entity transforms."},
                    {"MeshColliderComponent", "Collide using mesh geometry."},
                    {"MeshComponent", "Draw a mesh asset with material slots."},
                    {"MotionColliderComponent", "Constrain secondary motion particles."},
                    {"MultiParentConstraintComponent", "Blend transforms from multiple source entities."},
                    {"MusicSetPlayerComponent", "Play an adaptive music set."},
                    {"ParticleSystemComponent", "Play a visual effects system."},
                    {"PointLightComponent", "Emit local light in all directions."},
                    {"PoseDriverComponent", "Drive values from a skeletal pose."},
                    {"PrefabInstanceComponent", "Link a model and store instance overrides."},
                    {"RagdollComponent", "Simulate a skeleton as connected rigid bodies."},
                    {"ReflectionProbeComponent", "Capture local specular reflections."},
                    {"RigidBodyComponent", "Control static, dynamic or kinematic physics motion."},
                    {"ScriptComponent", "Attach managed script instances and serialized fields."},
                    {"SphereColliderComponent", "Collide using a sphere."},
                    {"ShapeKeysComponent", "Set named morph weights on a mesh and bind expressions."},
                    {"SpotLightComponent", "Emit light inside a cone."},
                    {"SpringBoneComponent", "Simulate secondary bone motion."},
                    {"SortingGroupComponent", "Sort the renderers in this hierarchy as a group."},
                    {"SpriteMaskComponent", "Clip renderers using the alpha of a sprite."},
                    {"LineComponent", "Draw a line through points."},
                    {"TrailComponent", "Leave a fading trail as the object moves."},
                    {"TilemapComponent", "Paint cells from a tile set."},
                    {"SpriteAnimatorComponent", "Play named sprite animations."},
                    {"SpriteRendererComponent", "Draw a textured quad."},
                    {"SurfaceAnchorComponent", "Follow a triangle on a mesh."},
                    {"TextComponent", "Draw styled text in world space."},
                    {"TimelinePlayerComponent", "Play a timeline and bind its tracks to entities."},
                    {"UIScreenComponent", "Draw a UI document on screen."},
                    {"UIWorldComponent", "Draw a UI document in world space."},
                    {"VehicleComponent", "Simulate wheels, suspension and drivetrain."},
                    {"VideoPlayerComponent", "Play a video clip into a texture."},
                    {"VolumeComponent", "Blend environment and post-processing overrides."},
                    {"WindZoneComponent", "Apply wind to affected simulation layers."}};
                return {
                    {"descriptions", descriptions}, {"components", types}, {"shapes", shapes}, {"presets", presets}};
            }
            if (op == "fields")
            {
                auto sample = CreateRef<Scene>();
                sample->SetEnvironmentSettings(EnvironmentSettings {});
                if (component.empty())
                {
                    auto root = Value(Settings(*sample));
                    root.erase("Entities");
                    root.erase("Version");
                    root.erase("Scene");
                    return Describe(root);
                }
                auto e = sample->CreateEntity("Entity");
                if (component != "TagComponent" && component != "TransformComponent")
                {
                    Lookup(component);
                    if (component == "EditableMeshComponent")
                    {
                        auto kind = a.value("kind", "Cube");
                        for (int i = 0; i <= int(ShapeType::Prism); ++i)
                            if (kind == ComponentEditors::ShapeName(ShapeType(i)))
                                ComponentEditors::CreateShape(e, ShapeType(i));
                        Require(e.HasComponent<EditableMeshComponent>(),
                                "Unknown shape " + kind + ". See components.shapes");
                    }
                    else
                        Types().at(component).Add(e);
                }
                auto row = Row(e);
                if (component == "EditableMeshComponent")
                    for (auto key : {"Positions", "Indices", "FaceSizes", "FaceAttributes"})
                        row[component].remove(key);
                return Describe(Value(Field(row, component), component), "." + component);
            }

            auto resolve = [&](std::string ref) {
                if (aliases && aliases->count(ref))
                    ref = aliases->at(ref);
                return ResolveToolEntity(scene, ref);
            };
            auto optional = [&](const char* key) {
                return a.contains(key) ? resolve(a.at(key).get<std::string>()) : Entity {};
            };
            if (touched)
            {
                if (auto target = optional("entity"))
                {
                    touched->push_back(target.GetUUID());
                    if (target.HasComponent<PrefabOwnedComponent>())
                        touched->push_back(target.GetComponent<PrefabOwnedComponent>().Instance);
                }
                else if (op != "create" && op != "place")
                    touched->push_back(UUID(0));
                if (auto parent = optional("parent"))
                    touched->push_back(parent.GetUUID());
            }
            if (op == "find")
            {
                J    rows  = J::array();
                auto lower = [](std::string v) {
                    for (char& c : v)
                        c = char(std::tolower((unsigned char)c));
                    return v;
                };
                auto filter = component.empty() ? nullptr : &Lookup(component);
                name        = lower(name);
                WalkEntities(scene, [&](Entity e, const std::string& full) {
                    auto tag = e.GetComponent<TagComponent>().Tag;
                    if (tag.find(a.value("tag", "")) == std::string::npos ||
                        (!path.empty() && full != path))
                        return;
                    J matches = J::array();
                    if (!name.empty())
                    {
                        if (lower(tag).find(name) != std::string::npos)
                            matches.push_back("name");
                        for (const auto& item : Types())
                            if (lower(item.first).find(name) != std::string::npos && item.second.Has(e))
                                matches.push_back(item.first);
                        if (matches.empty())
                            return;
                    }
                    if (filter && !filter->Has(e))
                        return;
                    if (a.contains("asset") && !UsesAsset(Row(e), "", a.at("asset").get<std::string>()))
                        return;
                    auto pos = e.GetComponent<TransformComponent>().Position;
                    for (int i = 0; i < 3; i++)
                        if ((a.contains("lower") && pos[i] < a["lower"].at(i).get<float>()) ||
                            (a.contains("upper") && pos[i] > a["upper"].at(i).get<float>()))
                            return;
                    rows.push_back({{"id", Id(e)}, {"name", tag}, {"path", full}});
                    if (!matches.empty())
                        rows.back()["matched"] = std::move(matches);
                });
                return Page(a, "entities", std::move(rows));
            }
            if (op == "create")
            {
                Require(name.size() <= 4096 && name.find('\0') == std::string::npos, "Invalid name");
                auto parent = optional("parent");
                auto e      = scene.CreateEntity(name);
                if (journal)
                    journal->push_back(RememberBranch(scene, e, *touched, false));
                if (parent)
                    Require(scene.SetParent(e, parent, {}, false), "Invalid parent");
                auto kind = a.value("kind", "");
                const bool firstCamera = (kind == "Camera" || kind == "CameraComponent") && !scene.GetCameraEntity();
                if (!kind.empty())
                {
                    if (Types().count(kind))
                    {
                        if (kind == "GeometryCacheComponent")
                            e.AddComponent<MeshComponent>();
                        Types().at(kind).Add(e);
                    }
                    else
                    {
                        bool found = false;
                        for (auto& preset : CreationPresets())
                            if (preset.Name == kind)
                            {
                                preset.Create(e);
                                found = true;
                                break;
                            }
                        for (int i = 0; i <= int(ShapeType::Prism); ++i)
                            if (kind == ComponentEditors::ShapeName(ShapeType(i)))
                            {
                                ComponentEditors::CreateShape(e, ShapeType(i));
                                if (parent)
                                    e.PatchComponent<TransformComponent>([](TransformComponent& t) { t.Position = {}; });
                                found = true;
                                break;
                            }
                        if (!found)
                        {
                            auto list    = Execute(scene, "components", J::object());
                            J    options = J::array();
                            for (auto k : {"components", "presets", "shapes"})
                                for (auto& item : list[k])
                                    options.push_back(item);
                            throw std::invalid_argument("Unknown kind " + kind + Suggest(kind, options));
                        }
                    }
                }
                if (kind == "Camera" || kind == "CameraComponent")
                    e.PatchComponent<CameraComponent>([&](CameraComponent& c) {
                        c.Primary = firstCamera;
                        c.Draw    = true;
                    });
                return {{"id", Id(e)}, {"old", nullptr}, {"new", {{"name", name}, {"kind", kind}}}};
            }
            if (op == "place")
            {
                auto id = AssetID::FromString(a.at("asset").get<std::string>());
                Require(id.IsValid(), "Expected prefab product id");
                auto parent   = optional("parent");
                auto instance = scene.GetAssetManager() ?
                                    Checked(InstantiatePrefabChecked(scene, id, parent ? uint64_t(parent.GetUUID()) : 0)) :
                                    scene.InstantiatePrefab(id, {}, parent ? parent.GetUUID() : UUID(0));
                Require(bool(instance), "Could not instantiate prefab");
                if (journal)
                    journal->push_back(RememberBranch(scene, instance, *touched, false));
                return {{"id", Id(instance)}, {"old", nullptr}, {"new", id.ToString()}};
            }
            if (op == "uses")
            {
                auto id    = a.at("asset").get<std::string>();
                J    paths = J::array();
                scene.CapturePrefabOverrides();
                std::set<std::string> seen;
                VisitSceneReferences(SceneSerializer::SerializeNode(scene), [&](const SceneReference& ref) {
                    if (ref.ID.ToString() != id)
                        return;
                    const auto path = (ref.Owner().empty() ? "scene" : ref.Owner()) + "." +
                                      (ref.StoredPath.empty() ? ref.Field : ref.StoredPath);
                    if (seen.insert(path).second)
                        paths.push_back(path);
                });
                return {{"references", paths}};
            }
            auto e = optional("entity");
            if (op == "prefab_unpack")
            {
                const bool complete = a.value("complete", false);
                const auto reason   = SceneOperations::UnpackReason(scene, e, complete);
                Require(reason.empty(), reason);
                scene.CapturePrefabOverrides();
                auto unpack = [&](auto&& self, Entity part) -> void {
                    if (part.HasComponent<PrefabInstanceComponent>())
                        UnpackInstance(scene, part);
                    if (complete)
                        for (auto child : scene.GetChildren(part))
                            self(self, child);
                };
                unpack(unpack, e);
                return {{"id", Id(e)}};
            }
            if (op == "prefab_create" || op == "prefab_apply" || op == "prefab_revert")
                return EditPrefab(scene, e, op, a, documents, writes);
            if (op == "read" && a.contains("paths"))
            {
                Require(path.empty(), "Specify path or paths");
                J    fields  = J::object();
                auto request = a;
                request.erase("paths");
                for (const auto& p : a.at("paths"))
                {
                    const auto key  = p.get<std::string>();
                    request["path"] = key;
                    fields[key]     = Execute(scene, op, request, nullptr, nullptr, aliases).at("value");
                }
                return {{"value", fields}};
            }
            if (op == "read" && (path == "AnimatorComponent.Playback" || path == "AnimatorComponent.Ready" ||
                                 path == "AnimatorComponent.Events"))
            {
                Require(e && e.HasComponent<AnimatorComponent>(), "Choose an entity with an AnimatorComponent");
                const auto& animator = e.GetComponent<AnimatorComponent>();
                if (path == "AnimatorComponent.Ready" && !animator.LastError)
                    return {{"value", bool(animator.Player && animator.ControllerSource)}};
                Require(animator.Player && animator.ControllerSource,
                        animator.LastError ?
                            animator.LastError->Message :
                            "Animator is not ready. Assign a skeleton and controller and advance Play");
                if (path == "AnimatorComponent.Events")
                {
                    J events = J::array();
                    for (const auto& event : animator.Events)
                        if (event.Event)
                            events.push_back(ControllerEvent(event));
                    return {{"value", std::move(events)}};
                }
                return {{"value", ControllerLayers(*animator.Player, animator.ControllerSource->GetData())}};
            }
            const std::string prefix = "ScriptComponent.Entries.";
            auto scriptStorage       = [&](const std::string& script, const std::string& key, J envelope, J& value) {
                auto type = envelope.at("type").get<std::string>();
                auto data = value;
                if (type.find("ref:") != std::string::npos)
                {
                    auto encodeRef = [&](J& ref) {
                        if (ref.is_null())
                            return;
                        if (ref.is_object())
                        {
                            Require(ref.contains("$entity") && ref.at("$entity").is_number_unsigned() &&
                                        (!ref.contains("slot") || ref.at("slot").is_number_unsigned()),
                                    path + " expects an entity reference");
                            return;
                        }
                        if (ref.is_number_integer())
                            ref = ref.dump();
                        Require(ref.is_string(), path + " expects an entity id");
                        ref = J {{"$entity", uint64_t(resolve(ref.get<std::string>()).GetUUID())}, {"slot", 0}};
                    };
                    if (data.is_array())
                        for (auto& item : data)
                            encodeRef(item);
                    else
                        encodeRef(data);
                }
                if (!script.empty())
                {
                    const auto payload = J {{"$validate", {{"name", key}, {"value", data}}}}.dump();
                    auto       result  = J::parse(ScriptEngine::Fields(0, 0, script, payload.c_str()), nullptr, false);
                    Require(result.is_object() && result.value("valid", false),
                            path + " expects " + type + " for " + key +
                                (result.is_object() ? " " + result.value("error", "") : ""));
                }
                value             = ScriptValue(data);
                envelope["value"] = data;
                return envelope.dump();
            };
            if ((op == "read" || op == "write") && path.rfind(prefix, 0) == 0 &&
                ScriptEngine::GetSceneContext() == &scene && e && e.HasComponent<ScriptComponent>())
            {
                auto dot = path.find(".Fields.", prefix.size());
                if (dot != std::string::npos)
                {
                    auto index = path.substr(prefix.size(), dot - prefix.size());
                    Require(!index.empty() && index.find_first_not_of("0123456789") == std::string::npos,
                            "Use a script entry index starting at 0");
                    const auto& entry = e.GetComponent<ScriptComponent>().Entries.at(std::stoul(index));
                    const auto key = path.substr(dot + 8);
                    auto data = [&]() {
                        auto rows = J::parse(ScriptEngine::Fields(e.GetUUID(), entry.InstanceID, entry.ClassName),
                                             nullptr, false);
                        J names = J::array();
                        for (const auto& field : rows)
                        {
                            names.push_back(field.at("name"));
                            if (field.at("name") == key)
                            {
                                Require(field.contains("live"), "Script instance unavailable");
                                return field.at("live");
                            }
                        }
                        throw std::invalid_argument("Unknown script field " + key + Suggest(key, names));
                    };
                    auto envelope = data();
                    J    old      = ScriptValue(envelope.at("value"));
                    if (op == "read")
                        return {{"value", old}};
                    auto value = a.at("value");
                    auto payload = J {{key, scriptStorage(entry.ClassName, key, envelope, value)}}.dump();
                    ScriptEngine::Fields(e.GetUUID(), entry.InstanceID, entry.ClassName, payload.c_str());
                    return {{"old", old}, {"new", ScriptValue(data().at("value"))}, {"saved", false}};
                }
            }
            if (op == "overrides" || op == "revert_override")
            {
                scene.CapturePrefabOverrides();
                if (e && e.HasComponent<PrefabOwnedComponent>() && !e.HasComponent<PrefabInstanceComponent>())
                    e = scene.GetPrefabInstanceRoot(e);
                Require(e && e.HasComponent<PrefabInstanceComponent>(), "Expected prefab instance root");
                auto values = [e]() {
                    return Value(Row(e)["PrefabInstanceComponent"]["Overrides"], "PrefabInstanceComponent.Overrides");
                };
                auto previous = values();
                if (op == "overrides")
                    return {{"overrides", previous}};
                auto nodeKey = a.at("key").get<std::string>();
                while (e.GetComponent<PrefabInstanceComponent>().Authored && nodeKey.find('/') != std::string::npos)
                {
                    const auto split = nodeKey.find('/');
                    e = scene.GetEntityByUUID(Scene::PrefabEntityUUID(e.GetUUID(), nodeKey.substr(0, split)));
                    Require(e && e.HasComponent<PrefabInstanceComponent>(), "Unknown nested prefab");
                    nodeKey.erase(0, split + 1);
                }
                Require(e.GetComponent<PrefabInstanceComponent>().Overrides.count(nodeKey) != 0,
                        "Unknown override key");
                const auto  field = a.value("field", "");
                const auto& link  = e.GetComponent<PrefabInstanceComponent>();
                if (field.empty())
                {
                    scene.ClearPrefabOverride(e, nodeKey);
                    Require(!link.Overrides.count(nodeKey), "Cannot restore this part. Another entity uses its ID.");
                }
                else
                {
                    Require(!link.Authored, "Use Revert to Prefab for an authored field");
                    const auto& edit = link.Overrides.at(nodeKey);
                    if (field.rfind("MeshComponent.Materials.", 0) == 0)
                    {
                        const auto index  = field.substr(std::string("MeshComponent.Materials.").size());
                        uint32_t   slot   = 0;
                        const auto end    = index.data() + index.size();
                        const auto result = std::from_chars(index.data(), end, slot);
                        Require(result.ec == std::errc {} && result.ptr == end && edit.Materials.count(slot),
                                "Choose a changed material slot");
                        scene.SetPrefabMaterialOverride(e, nodeKey, slot, {});
                    }
                    else
                    {
                        Require(edit.LocalTransform && link.Nodes.count(nodeKey), "Choose a changed transform");
                        auto        transform = *edit.LocalTransform;
                        const auto& base      = link.Nodes.at(nodeKey).BaseTransform;
                        if (field == "TransformComponent.Position")
                            transform.Position = base.Position;
                        else if (field == "TransformComponent.Rotation")
                            transform.Rotation = base.Rotation;
                        else if (field == "TransformComponent.Scale")
                            transform.Scale = base.Scale;
                        else
                        {
                            Require(field == "TransformComponent", "Choose position, rotation or scale");
                            transform = base;
                        }
                        scene.SetPrefabTransformOverride(e, nodeKey, transform);
                    }
                }
                return {{"old", previous}, {"new", values()}};
            }
            if (op == "read" || op == "write" || op == "insert" || op == "erase" || op == "reorder")
            {
                if (e && path == "TransformComponent.SortingGroup" && (op == "read" || op == "write"))
                {
                    const bool old =
                        e.HasComponent<SortingGroupComponent>() || e.GetComponent<TransformComponent>().SortingGroup;
                    if (op == "read")
                        return {{"value", old}};
                    const bool enabled = a.at("value").get<bool>();
                    if (old != enabled)
                    {
                        if (journal)
                        {
                            journal->push_back(Component<SortingGroupComponent>().Remember(e));
                            const auto& t = e.GetComponent<TransformComponent>();
                            if (t.SortingGroup || (enabled && (t.SortingOrder || t.SortingLayer)))
                                journal->push_back(Component<TransformComponent>().Remember(e));
                        }
                        SetSortingGroup(e, enabled);
                    }
                    return {{"old", old}, {"new", enabled}};
                }
                if (e && (path == "TransformComponent.SortingLayer" || path == "TransformComponent.SortingOrder" ||
                          path == "TransformComponent.MaskInteraction" || path == "TransformComponent.SortByCentre"))
                {
                    const auto field = path.substr(path.find('.'));
                    const bool key   = field == ".SortingLayer" || field == ".SortingOrder";
                    if (key && e.HasComponent<SortingGroupComponent>())
                        path = "SortingGroupComponent" + field;
                    else if (e.HasComponent<SpriteRendererComponent>())
                        path = "SpriteRendererComponent" + field;
                    else if (field != ".SortByCentre" && e.HasComponent<TilemapComponent>())
                        path = "TilemapComponent" + field;
                    else if (key && e.HasComponent<MeshComponent>())
                        path = "MeshComponent" + field;
                    else if (key && e.HasComponent<EditableMeshComponent>())
                        path = "EditableMeshComponent" + field;
                    else if (field != ".SortByCentre" && e.HasComponent<TextComponent>())
                        path = "TextComponent" + field;
                    else if (key && e.HasComponent<UIWorldComponent>())
                        path = "UIWorldComponent" + field;
                    else if (field != ".SortByCentre" && e.HasComponent<ParticleSystemComponent>())
                        path = "ParticleSystemComponent" + field;
                    else if (field != ".SortByCentre" && e.HasComponent<LineComponent>())
                        path = "LineComponent" + field;
                    else if (field != ".SortByCentre" && e.HasComponent<TrailComponent>())
                        path = "TrailComponent" + field;
                }
                auto        row    = e ? Row(e) : Settings(scene);
                J           codecs = J::object();
                std::string script, fieldKey;
                size_t      scriptIndex = 0;
                bool        cleanup     = false;
                const auto  target      = Pattern(path);
                if (e &&
                    (target == "ScriptComponent.Entries.*.Fields" || target == "ScriptComponent.Entries.*.Fields.*"))
                {
                    auto end            = path.find(".Fields", prefix.size());
                    auto entry = Field(row, path.substr(0, end));
                    scriptIndex         = std::stoul(path.substr(prefix.size(), end - prefix.size()));
                    const auto& current = e.GetComponent<ScriptComponent>().Entries.at(scriptIndex);
                    script              = current.ClassName;
                    if (!entry["Fields"])
                        entry["Fields"] = Node(YAML::NodeType::Map);
                    if (target == "ScriptComponent.Entries.*.Fields.*")
                        fieldKey = path.substr(end + 8);
                    if (ScriptEngine::EntityClassExists(script))
                    {
                        auto stored  = J(current.Fields).dump();
                        auto preview = J::parse(
                            ScriptEngine::Fields(0, current.InstanceID, script, stored.c_str()), nullptr, false);
                        Require(preview.is_array(), "Cannot preview fields for " + script);
                        for (const auto& field : preview)
                        {
                            auto key    = field.at("name").get<std::string>();
                            codecs[key] = field.at("default");
                            if (!fieldKey.empty() && key != fieldKey)
                                continue;
                            for (const auto& alias : field.at("aliases"))
                                cleanup |= entry["Fields"].remove(alias.get<std::string>());
                            if (field.at("restored") || key == fieldKey)
                            {
                                entry["Fields"][key] = field.at("authored").dump();
                                cleanup |= field.at("restored") && field.at("authored") == field.at("default");
                            }
                        }
                    }
                }
                if (op == "read")
                {
                    J result = Value(Field(row, path), path);
                    if (e && path.empty())
                    {
                        auto children = [&](auto&& self, Entity parent, J& data, int depth) -> void {
                            if (depth <= 0)
                                return;
                            data["children"] = J::array();
                            auto   children  = scene.GetChildren(parent);
                            size_t i = 0, offset = parent == e ? a.value("offset", 0) : 0,
                                   limit  = parent == e ? a.value("limit", children.size()) : children.size();
                            data["count"] = children.size();
                            data["more"]  = offset + limit < children.size();
                            for (auto child : children)
                            {
                                if (i++ < offset)
                                    continue;
                                if (i > offset + limit)
                                    break;
                                auto item = Value(Row(child));
                                self(self, child, item, depth - 1);
                                data["children"].push_back(item);
                            }
                        };
                        children(children, e, result, a.value("depth", 0));
                    }
                    return {{"value", result}};
                }
                auto top = path.substr(0, path.find('.'));
                Require(!path.empty() && (e ? (top != "Entity" && top != "Parent") :
                                              (top == "Environment" || top == "PostProcess" ||
                                               top == "MaterialParameterCollections")),
                        "Invalid editable path " + path);
                if (e && e.HasComponent<PrefabOwnedComponent>() &&
                    !scene.GetPrefabInstanceRoot(e).GetComponent<PrefabInstanceComponent>().Authored)
                {
                    Require(top != "TagComponent" && top != "PrefabInstanceComponent",
                            "The parent prefab sets this part's name and model");
                    Require(path != "MeshComponent" && path != "MeshComponent.Mesh" &&
                                path != "MeshComponent.Section" && path != "MeshComponent.CastShadows" &&
                                path != "MeshComponent.ReceiveShadows",
                            "The prefab sets this part's mesh and shadow flags");
                }
                const bool shapeEdit = path == "EditableMeshComponent.Shape" ||
                                       path.rfind("EditableMeshComponent.Shape.", 0) == 0;
                if (shapeEdit && e.HasComponent<EditableMeshComponent>())
                    Require(e.GetComponent<EditableMeshComponent>().Shape.has_value(),
                            "Mesh was edited by hand. Create a primitive to edit Shape parameters.");
                auto node = Field(row, path);

                J    old = Value(node, path), next = old;
                auto rule    = Describe(old, "." + path);
                if (old.is_object())
                    rule = {{"type", "object"}};
                auto pattern = Pattern(path);
                if (op == "write")
                {
                    next = a.at("value");
                    if (path == "ShadowCaster2DComponent" && next.is_object() && !next.contains("Colliders"))
                        next["Colliders"] = false;
                    if (path == "EditableMeshComponent.Shape" && next.is_object() &&
                        next.value("Type", old.at("Type")) == old.at("Type"))
                    {
                        auto merged = old;
                        merged.update(next);
                        next = std::move(merged);
                    }
                    if (rule.contains("choices"))
                    {
                        auto& options = rule.at("choices");
                        auto  base    = Base(pattern);
                        if (next.is_number_integer() && next >= base && next < options.size() + base)
                            next = options.at(next.get<size_t>() - base);
                        Require(std::find(options.begin(), options.end(), next) != options.end(),
                                path + " expects one of " + options.dump());
                    }
                    if (rule.contains("minimum") && !next.is_null())
                    {
                        bool valid = next.is_number() && ((rule["type"] != "integer" && rule["type"] != "layer mask") ||
                                                          next.is_number_integer());
                        auto within = [&](const J& x) {
                            return x.is_number() && x.get<float>() >= rule["minimum"].get<float>() &&
                                   x.get<float>() <= rule["maximum"].get<float>();
                        };
                        if (valid)
                            valid = within(next);
                        else if (next.is_array() && rule.contains("length"))
                            valid = next.size() == old.size() && std::all_of(next.begin(), next.end(), within);
                        Require(valid,
                                path + " expects " + rule["type"].get<std::string>() + " in [" +
                                    rule["minimum"].dump() + ", " + rule["maximum"].dump() + "]");
                    }
                    if (rule["type"] == "entity")
                    {
                        if (next.is_number_integer())
                            next = next.dump();
                        Require(next.is_string(), path + " expects entity id, name or hierarchy path");
                        if (next != "0")
                        {
                            auto target = resolve(next.get<std::string>());
                            auto needed = rule.at("component").get<std::string>();
                            Require(Lookup(needed).Has(target), path + " requires " + needed);
                            next = Id(target);
                        }
                    }
                    Require((target == "ScriptComponent.Entries.*.Fields.*" &&
                             (old.is_null() || codecs.contains(fieldKey))) ||
                                (pattern == "AudioSourceComponent.LfeSendDb" && (next.is_null() || next.is_number())) ||
                                old.type() == next.type() || (old.is_number() && next.is_number()) ||
                                (rule["type"] == "integer" && (old.is_null() || next.is_null())),
                            path + " expects " + rule["type"].get<std::string>());
                }
                else if (next.is_array())
                {
                    auto listIndex = [&](const J& value) {
                        Require(value.is_number_integer() && value >= 0 && value.get<uint64_t>() <= SIZE_MAX,
                                path + " needs a whole number starting at 0");
                        return value.get<size_t>();
                    };
                    auto index = listIndex(a.at("index"));
                    Require(index < next.size() || (op == "insert" && index == next.size()),
                            path + " index out of bounds");
                    if (op == "insert")
                        next.insert(next.begin() + index, a.at("value"));
                    else
                    {
                        J item = next.at(index);
                        next.erase(index);
                        if (op == "reorder")
                        {
                            auto to = listIndex(a.at("to"));
                            Require(to <= next.size(), "Invalid destination");
                            next.insert(next.begin() + to, item);
                        }
                    }
                }
                else
                {
                    Require(next.is_object() && op != "reorder", path + " expects list or map");
                    auto k = a.at("index").get<std::string>();
                    if (op == "insert")
                    {
                        Require(!next.contains(k), "Key already exists");
                        next[k] = a.at("value");
                    }
                    else
                        Require(next.erase(k) == 1, "Unknown key " + k);
                }

                auto references = [&](auto&& self, J& value, const std::string& key) -> void {
                    if (Kind(key) == "entity")
                    {
                        if (value.is_number_unsigned() || value.is_number_integer())
                            value = value.dump();
                        Require(value.is_string(), path + " expects an entity id");
                        if (value != "0")
                            value = Id(resolve(value.get<std::string>()));
                    }
                    else if (value.is_object() || value.is_array())
                        for (auto& [part, child] : value.items())
                            self(self, child, Pattern(key + "." + part));
                };
                if (next.is_structured() && top != "ScriptComponent")
                    references(references, next, pattern);
                if (aliases && (path == "TimelinePlayerComponent.Bindings" ||
                                path.rfind("TimelinePlayerComponent.Bindings.", 0) == 0))
                {
                    auto checkTarget = [&](const std::string& key, const J& value) {
                        if (value != "0")
                            CheckTimelineBinding(scene,
                                                 e.GetComponent<TimelinePlayerComponent>().Timeline,
                                                 key,
                                                 resolve(value.get<std::string>()),
                                                 assetRows,
                                                 documents);
                    };
                    if (next.is_object())
                    {
                        for (const auto& [key, value] : next.items())
                            if (!old.contains(key) || old.at(key) != value)
                                checkTarget(key, value);
                    }
                    else if (old != next)
                        checkTarget(path.substr(path.rfind('.') + 1), next);
                }
                if (!cleanup && old == next)
                    return {{"old", old}, {"new", old}};
                if (path == "ShadowCaster2DComponent.Colliders" && next == true)
                    row[top]["Polygon"] = false;
                if (path == "ShadowCaster2DComponent.Polygon" && next == true)
                    row[top]["Colliders"] = false;
                if (path == "SpriteRendererComponent.CastShadows" && next == false)
                {
                    row[top]["ShadowOnly"] = false;
                    row[top]["BothSides"]  = false;
                }
                if ((path == "SpriteRendererComponent.ShadowOnly" || path == "SpriteRendererComponent.BothSides") &&
                    next == true)
                {
                    row[top]["CastShadows"]                                                             = true;
                    row[top][path == "SpriteRendererComponent.ShadowOnly" ? "BothSides" : "ShadowOnly"] = false;
                }
                if (auto envelope = ScriptEnvelope(node, pattern); !envelope.is_null())
                    node = scriptStorage(codecs.contains(fieldKey) ? script : "", fieldKey, envelope, next);
                else if (target == "ScriptComponent.Entries.*.Fields")
                {
                    Node stored(YAML::NodeType::Map);
                    for (auto& [key, value] : next.items())
                    {
                        auto prior = ScriptEnvelope(node[key], target + ".*");
                        if (prior.is_null() && codecs.contains(key))
                            prior = codecs.at(key);
                        if (prior.is_null())
                        {
                            Require(value.is_string(),
                                    "Unknown script field " + key + ". Build scripts and call fields");
                            stored[key] = value.get<std::string>();
                        }
                        else
                            stored[key] = scriptStorage(codecs.contains(key) ? script : "", key, prior, value);
                    }
                    node = stored;
                }
                else if (rule.contains("firstIndex"))
                {
                    auto& options = rule.at("choices");
                    int   ordinal =
                        int(std::find(options.begin(), options.end(), next) - options.begin()) + Base(pattern);
                    if (pattern == "MotionColliderComponent.Shape.Type")
                    {
                        auto collider = e.GetComponent<MotionColliderComponent>();
                        collider.Shape    = SceneFields::ChangeColliderType(collider.Shape, ordinal);
                        row[top]["Shape"] = PhysicsYaml::Encode(collider)["Shape"];
                    }
                    else
                        node = ordinal;
                }
                else if (IsSortingLayer(pattern))
                {
                    Require(next.is_string(), "Choose a sorting layer by name");
                    const auto  name  = next.get<std::string>();
                    const auto* layer = KansFileSystem::Sorting().Find(name);
                    Require(layer != nullptr, "Unknown sorting layer " + name);
                    node = layer->ID;
                }
                else if (pattern == "AudioSourceComponent.LfeSendDb" && next.is_null())
                    row[top].remove("LfeSendDb");
                else
                    node = Encode(next);
                try
                {
                    Node root;
                    if (e)
                    {
                        Require(Lookup(top).Has(e), "Missing " + top);
                        root["Version"]     = 1;
                        root["Scene"]       = "Edit";
                        root["PostProcess"] = Node(YAML::NodeType::Map);
                        Node edit;
                        if (top == "EditableMeshComponent" && row[top]["Shape"])
                        {
                            auto shape = row[top]["Shape"];
                            if (shape["Segments"] && shape["Type"].Scalar() != "Sphere")
                            {
                                shape["Sides"] = shape["Segments"];
                                shape.remove("Segments");
                            }
                        }
                        for (auto k : {"Entity", "TagComponent", "TransformComponent", top.c_str()})
                            edit[k] = row[k];
                        // Inspection expands legacy defaults. Only a direct edit opts into explicit drawing.
                        if (top == "CameraComponent" && path != "CameraComponent.Draw" &&
                            !e.GetComponent<CameraComponent>().Draw.has_value())
                            edit[top].remove("Draw");
                        if (top == "TransformComponent" && path != "TransformComponent.Mobility" &&
                            path != "TransformComponent.Matrix")
                            edit[top].remove("Matrix");
                        root["Entities"].push_back(edit);
                    }
                    else
                        root = row;
                    auto candidate = Checked(SceneSerializer::DeserializeNodeChecked(root, true));
                    auto source    = e ? candidate->GetEntityByUUID(e.GetUUID()) : Entity {};
                    if (top == "EditableMeshComponent")
                    {
                        auto& mesh   = source.GetComponent<EditableMeshComponent>();
                        mesh.Visible = e.GetComponent<EditableMeshComponent>().Visible;
                        if (shapeEdit)
                            RegenerateShape(mesh);
                    }
                    else if (top == "AnimatorComponent")
                    {
                        auto& animator      = source.GetComponent<AnimatorComponent>();
                        animator.InstanceID = e.GetComponent<AnimatorComponent>().InstanceID;
                        if (path == "AnimatorComponent.Controller" && next != old)
                            AssignController(animator, animator.Controller);
                    }
                    else if (top == "MeshComponent")
                    {
                        auto&       mesh     = source.GetComponent<MeshComponent>();
                        const auto& previous = e.GetComponent<MeshComponent>();
                        mesh.Visible         = previous.Visible;
                        mesh.PreviewMask     = previous.PreviewMask;
                        if (path == "MeshComponent.Mesh" && mesh.Mesh != previous.Mesh)
                            mesh.Materials.clear();
                    }
                    auto decodedRow = e ? Row(source) : Settings(*candidate);
                    if (target == "ScriptComponent.Entries.*.Fields" && next.empty())
                    {
                        auto entry = Field(decodedRow, path.substr(0, path.rfind('.')));
                        if (!entry["Fields"])
                            entry["Fields"] = Node(YAML::NodeType::Map);
                    }
                    auto actual = Value(Field(decodedRow, path), path);
                    // Structure elements may omit members with defaults. Verify every supplied
                    // member, including nested curve keys, without requiring redundant defaults.
                    auto complete = [&](auto&& self, J& input, const J& output, bool element) -> void {
                        if (input.is_array() && output.is_array() && input.size() == output.size())
                            for (size_t i = 0; i < input.size(); ++i)
                                self(self, input[i], output[i], true);
                        if (input.is_object() && output.is_object())
                            for (const auto& [key, v] : output.items())
                            {
                                if (input.contains(key))
                                    self(self, input[key], v, element);
                                else if (element)
                                    input[key] = v;
                            }
                    };
                    complete(complete, next, actual, pattern.size() >= 2 && pattern.substr(pattern.size() - 2) == ".*");
                    Require(Equivalent(actual, next), "Value would change to " + actual.dump());
                    if (e)
                    {
                        auto& commands = Lookup(top);
                        Require(commands.Has(source), "Decoder omitted " + top);
                        if (!codecs.empty())
                        {
                            auto& stored = source.GetComponent<ScriptComponent>().Entries.at(scriptIndex).Fields;
                            for (const auto& [key, initial] : codecs.items())
                            {
                                if (!fieldKey.empty() && key != fieldKey)
                                    continue;
                                auto it = stored.find(key);
                                if (it != stored.end() && J::parse(it->second) == initial)
                                {
                                    stored.erase(it);
                                    if (fieldKey.empty())
                                        actual.erase(key);
                                }
                            }
                        }
                        // A field replay cannot recover regenerated geometry, variant payloads,
                        // material slots or runtime state omitted from the authored representation.
                        const bool whole =
                            IsSortingLayer(path) || path == "SpriteRendererComponent.CastShadows" ||
                            path == "ShadowCaster2DComponent.Colliders" || path == "ShadowCaster2DComponent.Polygon" ||
                            path == "SpriteRendererComponent.ShadowOnly" ||
                            path == "SpriteRendererComponent.BothSides" || path == "AnimatorComponent.Controller" ||
                            top == "ScriptComponent" || top == "EditableMeshComponent" || top == "MeshComponent" ||
                            top == "MotionColliderComponent" || top == "PrefabInstanceComponent" ||
                            top == "IKComponent" || top == "MaterialParameterDriversComponent";
                        if (journal && op == "write" && !whole &&
                            ((old.is_primitive() && actual.is_primitive()) || Kind(pattern) == "vector" ||
                             Kind(pattern) == "colour"))
                        {
                            journal->emplace_back(SceneHistory::FieldChange {
                                [id = Id(e), path, value = old, expected = actual](Scene& current) mutable {
                                    J input = {{"entity", id}, {"path", path}};
                                    Require(Execute(current, "read", input).at("value") == expected, path + " changed");
                                    input["value"] = value;
                                    Execute(current, "write", input);
                                    std::swap(value, expected);
                                }});
                        }
                        else if (journal)
                            journal->push_back(commands.Remember(e));
                        // Inspector TRS edits leave the imported matrix and its original TRS intact.
                        // GetTransform then recomposes until the original values are restored.
                        if (top == "TransformComponent" && path.find(".Matrix") == std::string::npos && path != top)
                        {
                            const auto& decoded = source.GetComponent<TransformComponent>();
                            e.PatchComponent<TransformComponent>([&](auto& transform) {
                                transform.Position       = decoded.Position;
                                transform.Rotation       = decoded.Rotation;
                                transform.Scale          = decoded.Scale;
                                transform.RenderMobility = decoded.RenderMobility;
                                transform.RenderLayers   = decoded.RenderLayers;
                                transform.CastWhenHidden = decoded.CastWhenHidden;
                                transform.SortingLayer    = decoded.SortingLayer;
                                transform.SortingOrder    = decoded.SortingOrder;
                                transform.SortingGroup    = decoded.SortingGroup;
                                transform.SortByCentre    = decoded.SortByCentre;
                                transform.SortingOverride = decoded.SortingOverride;
                                transform.MaskInteraction = decoded.MaskInteraction;
                                transform.SortingAxis     = decoded.SortingAxis;
                            });
                        }
                        else if (path == "AnimatorComponent.Parameters" || pattern == "AnimatorComponent.Parameters.*")
                        {
                            const auto& values = source.GetComponent<AnimatorComponent>().Parameters;
                            e.PatchComponent<AnimatorComponent>(
                                [&](auto& animator) { ApplyAnimatorParameters(animator, values); });
                        }
                        else if (top == "PrefabInstanceComponent")
                        {
                            const auto& decoded = source.GetComponent<PrefabInstanceComponent>();
                            e.PatchComponent<PrefabInstanceComponent>([&](auto& prefab) {
                                prefab.Prefab = decoded.Prefab;
                                prefab.SceneryMobility = decoded.SceneryMobility;
                                prefab.SubmissionOrder = decoded.SubmissionOrder;
                                prefab.Overrides = decoded.Overrides;
                                prefab.LegacyPending = decoded.LegacyPending;
                            });
                        }
                        else
                            commands.Copy(e, source);
                    }
                    else if (top == "Environment")
                    {
                        if (journal)
                            journal->push_back([state   = scene.GetEnvironmentSettings(),
                                                enabled = scene.HasEnvironmentSettings()](Scene& current) mutable {
                                auto other = current.GetEnvironmentSettings();
                                bool had   = current.HasEnvironmentSettings();
                                if (enabled)
                                    current.SetEnvironmentSettings(state);
                                else
                                    current.ClearEnvironmentSettings();
                                state   = other;
                                enabled = had;
                            });
                        scene.SetEnvironmentSettings(candidate->GetEnvironmentSettings());
                    }
                    else if (top == "PostProcess")
                    {
                        if (journal)
                            journal->push_back([state = scene.GetPostProcessSettings()](Scene& current) mutable {
                                auto other = current.GetPostProcessSettings();
                                current.SetPostProcessSettings(state);
                                state = other;
                            });
                        scene.SetPostProcessSettings(candidate->GetPostProcessSettings());
                    }
                    else
                        Require(scene.SetMaterialParameterCollections(candidate->GetMaterialParameterCollections()),
                                "Invalid parameter collections");
                    return {{"old", old}, {"new", actual}};
                }
                catch (const std::exception& error)
                {
                    throw std::invalid_argument(path + " expects " + rule.value("type", std::string("object")) + " " +
                                                rule.value("comment", "") + ": " + error.what());
                }
            }
            Require(bool(e), "Missing entity");
            auto id      = Id(e);
            auto summary = [&](Entity item) {
                auto row = Row(item);
                if (op == "rename")
                    return Value(row["TagComponent"]["Tag"], "TagComponent.Tag");
                if (op == "active")
                    return J(scene.IsEntityActive(item));
                if (op == "move")
                    return J {{"parent", row["Parent"] ? J(row["Parent"].Scalar()) : J(nullptr)},
                              {"transform", Value(row["TransformComponent"], "TransformComponent")}};
                if (!component.empty())
                    return Value(row[component], component);
                return Value(row);
            };
            auto old = summary(e);
            if (op == "delete")
            {
                if (journal)
                {
                    Require(!e.HasComponent<PrefabOwnedComponent>(),
                            "Cannot delete a generated node through this operation");
                    journal->push_back(RememberBranch(scene, e, *touched, true));
                }
                scene.DestroyEntity(e);
                return {{"old", old}, {"new", nullptr}};
            }
            if (op == "duplicate")
            {
                auto copy = scene.DuplicateEntity(e);
                Require(bool(copy), "Duplicate failed");
                if (journal)
                    journal->push_back(RememberBranch(scene, copy, *touched, false));
                id  = Id(copy);
                old = nullptr;
            }
            else if (op == "move")
            {
                Require(!e.HasComponent<PrefabOwnedComponent>(), "The prefab sets this part's parent.");
                if (journal)
                {
                    if (auto parent = scene.GetParent(e))
                        touched->push_back(parent.GetUUID());
                    journal->push_back(RememberMove(scene, e));
                }
                Require(scene.SetParent(e, optional("parent"), optional("before"), a.value("keepWorld", true)),
                        "Invalid hierarchy move");
            }
            else if (op == "active")
            {
                if (journal)
                    journal->push_back(Component<ActiveComponent>().Remember(e));
                scene.SetEntityActive(e, a.at("value").get<bool>());
            }
            else if (op == "rename")
            {
                Require(!e.HasComponent<PrefabOwnedComponent>() ||
                            scene.GetPrefabInstanceRoot(e).GetComponent<PrefabInstanceComponent>().Authored,
                        "The prefab sets this name");
                Require(name.size() <= 4096 && name.find('\0') == std::string::npos, "Invalid name");
                if (journal)
                    journal->emplace_back(SceneHistory::FieldChange {
                        [id = e.GetUUID(), expected = name, value = e.GetComponent<TagComponent>().Tag](
                            Scene& current) mutable {
                            auto item = current.GetEntityByUUID(id);
                            Require(item && item.GetComponent<TagComponent>().Tag == expected, "Tag changed");
                            item.PatchComponent<TagComponent>([&](auto& tag) { tag.Tag = value; });
                            std::swap(value, expected);
                        }});
                e.PatchComponent<TagComponent>([&](TagComponent& tag) { tag.Tag = name; });
            }
            else if (op == "attach_script" || op == "add_sound")
            {
                auto& type = Lookup(component);
                if (journal)
                    journal->push_back(type.Remember(e));
                if (op == "attach_script")
                {
                    auto script = a.at("class").get<std::string>();
                    if (!ScriptEngine::EntityClassExists(script))
                        throw std::invalid_argument("Unknown script class " + script + ". Build scripts or choose from " +
                                                    J(ScriptEngine::GetEntityClasses()).dump());
                    if (!type.Has(e))
                        type.Add(e);
                    e.PatchComponent<ScriptComponent>([&](auto& scripts) {
                        scripts.Entries.emplace_back().ClassName = script;
                    });
                }
                else
                {
                    Require(!type.Has(e), "Entity already has a sound");
                    auto clip = AssetID::FromString(a.at("clip").get<std::string>());
                    Require(clip.IsValid(), "Choose an audio clip asset ID");
                    type.Add(e);
                    e.PatchComponent<AudioSourceComponent>([&](auto& sound) {
                        sound.Clip = clip;
                        sound.Kind = AudioSourceKind::Clip;
                    });
                }
            }
            else if (op == "add" || op == "remove" || op == "reset")
            {
                auto& type = Lookup(component);
                if (op == "add" && component == "GeometryCacheComponent")
                    Require(e.HasComponent<MeshComponent>(), "GeometryCacheComponent requires MeshComponent");
                Require(Types().count(component) != 0 || (op == "reset" && component == "TransformComponent"),
                        "Required component " + component);
                Require(op != "reset" || type.Reset, "Inspector does not offer reset for " + component);
                if (e.HasComponent<PrefabOwnedComponent>() &&
                    !scene.GetPrefabInstanceRoot(e).GetComponent<PrefabInstanceComponent>().Authored)
                {
                    Require(op != "remove" || (component != "MeshComponent" && component != "PrefabInstanceComponent"),
                            "Cannot remove generated prefab data");
                    Require(component != "PrefabInstanceComponent" &&
                                (op != "add" || (component != "MeshComponent" && component != "EditableMeshComponent")),
                            "The prefab sets this part's model and mesh");
                }
                if (op == "add" && component == "AnimatorComponent" && type.Has(e) &&
                    e.HasComponent<PrefabInstanceComponent>() &&
                    e.GetComponent<PrefabInstanceComponent>().IsGeneratedAnimator(e.GetComponent<AnimatorComponent>()))
                {
                    e.GetComponent<PrefabInstanceComponent>().GeneratedAnimatorSkeleton = {};
                    return {{"old", old}, {"new", summary(e)}, {"id", id}};
                }
                Require(type.Has(e) == (op != "add"), "Component already present or missing: " + component);
                if (journal)
                    journal->push_back(type.Remember(e));
                if (op == "reset")
                    type.Reset(e);
                else if (op == "remove")
                    type.Remove(e);
                else if (!PhysicsEditing::AddPrimitiveCollider(scene, e, type.Type))
                    type.Add(e);
            }
            else
                throw std::invalid_argument("Unsupported step " + op);
            return {{"old", old}, {"new", summary(scene.GetEntityByUUID(UUID(std::stoull(id))))}, {"id", id}};
        }
    } // namespace SceneCommand
} // namespace Kans
