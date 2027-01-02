#include "Kans3D/Script/Bindings/ScriptRendering.inl"
// Mirrors Kans.SceneOp. All pointers are borrowed for this call only.
enum class SceneOp : uint32_t
{
    Valid,
    Name,
    Rename,
    Active,
    Activate,
    Hierarchy,
    Parent,
    Reparent,
    Count,
    Child,
    Find,
    Path,
    FindChild,
    Create,
    Instantiate,
    World,
    Scale,
    SetScale,
    Clock,
    Speed,
    Draw,
    Pending,
    Orientation,
    Clone,
    BindScripts,
    Prefab,
    AppendScript,
    EnableScript,
    RemoveScript,
    RemoveNative,
    AnimatorEnabled,
    PhysicsMask,
    RecordRebuild,
    ScriptOrder,
    Render,
    MainCamera,
    LoadAsync,
    LoadControl,
    Persistent,
    UserDataPath,
    IsEditor,
    Quit,
    AssetFind,
    AssetPrefix,
    AssetPreload
};

template<class T>
uint64_t RemoveNative(Entity entity)
{
    if (!entity.HasComponent<T>())
        return 0;
    entity.RemoveComponent<T>();
    return 1;
}

void BindScripts(Scene& scene, Entity entity)
{
    if (entity.HasComponent<ScriptComponent>())
        ScriptEngine::OnCreateEntity(entity);
    for (auto child : scene.GetChildren(entity))
        BindScripts(scene, child);
}

glm::quat WorldOrientation(Scene& scene, Entity e)
{
    glm::quat result(1, 0, 0, 0);
    for (; e; e = scene.GetParent(e))
        result = glm::quat(e.GetComponent<TransformComponent>().Rotation) * result;
    return glm::normalize(result);
}

uint64_t KANS_SCRIPT_CALL
SceneCall(uint32_t command, uint64_t id, uint64_t arg, const char* text, void* data, int32_t capacity) noexcept
{
    try
    {
        auto* context = ScriptEngine::GetSceneContext();
        if (!context)
            return SceneOp(command) == SceneOp::AssetPreload ? 2 : 0;
        auto& scene = *context;
        auto  e     = Resolve(id);
        auto  op    = SceneOp(command);
        if (op == SceneOp::AssetFind || op == SceneOp::AssetPrefix)
        {
            auto* assets = scene.GetAssetManager();
            if (!assets || !text || capacity < 0)
                return 0;
            auto type    = AssetType(id);
            auto matches = assets->FindPaths(type, text, op == SceneOp::AssetPrefix);
            if (matches.empty() && Log::GetCoreLogger())
                CORE_ERROR("{} asset '{}' not found. Check its type and add its folder to Export > Always include.",
                           AssetTypeName(type),
                           text);
            if (data && matches.size() <= size_t(capacity))
            {
                auto* output = static_cast<RenderAsset*>(data);
                for (auto match : matches)
                    *output++ = {match.GetSourceID().GetUUID(), match.GetLocalID()};
            }
            return matches.size();
        }
        if (op == SceneOp::AssetPreload)
        {
            auto* assets = scene.GetAssetManager();
            if (!assets)
                return 2;
            auto status = assets->Preload(assets->FromHandle(id, arg));
            if (status.Error)
            {
                const auto& message = status.Error->Message;
                if (data && capacity >= 0 && size_t(capacity) >= message.size())
                    std::memcpy(data, message.data(), message.size());
                return 2 + message.size();
            }
            return uint64_t(status.State);
        }
        if (op == SceneOp::IsEditor)
            return !Application::TryGet() || !Application::Get().GetSpecification().Player;
        if (op == SceneOp::Quit)
        {
            ScriptInput::RequestQuit();
            return 1;
        }
        if (op == SceneOp::UserDataPath)
        {
            const auto directory = Player::UserDirectory(KansFileSystem::GetProjectName());
            const auto path = directory.u8string();
            if (data && capacity >= 0 && size_t(capacity) >= path.size())
            {
                std::filesystem::create_directories(directory);
                std::memcpy(data, path.data(), path.size());
            }
            return path.size();
        }
        if (op == SceneOp::Render && arg == 60008 && text)
        {
            const auto* layer = KansFileSystem::Sorting().Find(text);
            return layer ? uint64_t(layer->ID) + 1 : 0;
        }
        if (op == SceneOp::Render && arg == 60009 && e)
        {
            const auto& settings = KansFileSystem::Sorting();
            const auto  index    = settings.Rank(SortingLayerValue(e));
            const auto& name     = settings.Layers[index].Name;
            if (data && capacity >= 0 && size_t(capacity) >= name.size())
                std::memcpy(data, name.data(), name.size());
            return name.size();
        }
        if (op == SceneOp::Render && arg == 60000 && text)
            return KansFileSystem::RenderLayers().Find(text);
        if (op == SceneOp::Render && arg >= 60001 && arg <= 60039)
            return PictureOperation(scene, e, arg, text, static_cast<uint64_t*>(data), capacity);
        if (op == SceneOp::Render)
            return RenderProperty(scene,e,arg,data,capacity);
        if (op == SceneOp::MainCamera)
        {
            auto camera = scene.GetCameraEntity();
            return camera ? uint64_t(camera.GetUUID()) : 0;
        }
        if (op == SceneOp::LoadAsync)
            return ScriptInput::QueueAsync(text, arg, capacity != 0);
        if (op == SceneOp::LoadControl)
        {
            ScriptInput::Control(arg, capacity != 0);
            return 1;
        }
        if (op == SceneOp::Persistent)
        {
            if (capacity)
                scene.SetPersistent(e, arg != 0);
            return scene.IsPersistent(e);
        }
        if (op == SceneOp::ScriptOrder)
        {
            const auto& order = ScriptEngine::ScriptOrder();
            *static_cast<const uint64_t**>(data) = order.data();
            return order.size();
        }
        if (op == SceneOp::RecordRebuild)
        {
            ScriptEngine::RecordRebuild();
            return 1;
        }
        if (op == SceneOp::Clock)
        {
            auto clock  = scene.Clock;
            clock.Scale = scene.GetTimeScale();
            clock.Fixed = float(scene.GetPhysicsSettings().FixedTimeStep);
            static_assert(sizeof(clock) == 40);
            std::memcpy(data, &clock, sizeof(clock));
            return 1;
        }
        if (op == SceneOp::Speed)
        {
            scene.SetTimeScale(*static_cast<float*>(data));
            return 1;
        }
        if (op == SceneOp::Draw)
        {
            static_assert(sizeof(Scene::ScriptLine) == 44);
            Scene::ScriptLine line;
            std::memcpy(&line, data, sizeof(line));
            scene.ScriptLines.push_back(line);
            return 1;
        }
        if ((op == SceneOp::Create || op == SceneOp::Instantiate || op == SceneOp::Clone) &&
            !scene.AllowScriptCreation())
            return 0;
        if (op == SceneOp::Create || op == SceneOp::Instantiate)
        {
            if (id && !e)
                return 0;
            if (op == SceneOp::Create)
            {
                auto child = scene.CreateEntity(text);
                if (e)
                    scene.SetParent(child, e, {}, false);
                return child.GetUUID();
            }
            auto* assets = scene.GetAssetManager();
            if (!assets)
                return 0;
            auto asset = AssetID::FromString(text);
            if (!asset.IsValid())
                asset = assets->ResolveModelPath(text);
            if (!asset.IsValid())
                return 0;
            auto result = InstantiatePrefabChecked(scene, asset, id);
            if (auto error = std::get_if<AssetError>(&result))
            {
                CORE_WARN("Could not instantiate {}: {}", text, error->Message);
                return 0;
            }
            return std::get<Entity>(result).GetUUID();
        }
        if (op == SceneOp::Find || op == SceneOp::Path || op == SceneOp::FindChild)
        {
            if (op == SceneOp::FindChild && !e)
                return 0;
            int32_t count  = 0;
            auto    search = [&](auto&& self, const std::vector<UUID>& ids, std::string_view key) -> uint64_t {
                auto split = op == SceneOp::Path ? key.find('/') : key.npos;
                for (auto uuid : ids)
                {
                    auto node = scene.GetEntityByUUID(uuid);
                    if (!node)
                        continue;
                    auto& children = node.GetComponent<RelationshipComponent>().Children;
                    if (node.GetComponent<TagComponent>().Tag == key.substr(0, split))
                    {
                        if (split != key.npos)
                        {
                            if (auto found = self(self, children, key.substr(split + 1)))
                                return found;
                        }
                        else if (arg)
                            --arg;
                        else if (!data)
                            return uuid;
                        else
                        {
                            static_cast<uint64_t*>(data)[count++] = uuid;
                            if (count == capacity)
                                return uuid;
                        }
                    }
                    if (op == SceneOp::Find)
                        if (auto found = self(self, children, key))
                            return found;
                }
                return 0;
            };
            auto found = search(search, e ? e.GetComponent<RelationshipComponent>().Children : scene.RootOrder(), text);
            return data ? uint64_t(count) : found;
        }
        if (!e)
            return 0;
        auto& links = e.GetComponent<RelationshipComponent>();
        switch (op)
        {
            case SceneOp::Clone: {
                auto parent = Resolve(arg);
                if ((arg && !parent) || scene.PendingDestroy(id))
                    return 0;
                auto copy = scene.DuplicateEntity(e);
                if (!copy)
                    return 0;
                if (scene.GetParent(copy) != parent && !scene.SetParent(copy, parent, {}, false))
                {
                    scene.QueueDestroy(copy.GetUUID());
                    return 0;
                }
                return copy.GetUUID();
            }
            case SceneOp::BindScripts:
                BindScripts(scene, e);
                return 1;
            case SceneOp::PhysicsMask:
                ScriptEngine::SetPhysicsMask(id, uint32_t(arg));
                return 1;
            case SceneOp::Prefab: {
                auto root = scene.GetPrefabInstanceRoot(e);
                if (!root)
                    return 0;
                auto asset                    = root.GetComponent<PrefabInstanceComponent>().Prefab;
                *static_cast<uint64_t*>(data) = asset.GetLocalID();
                return asset.GetSourceID().GetUUID();
            }
            case SceneOp::AppendScript: {
                if (!e.HasComponent<ScriptComponent>())
                    e.AddComponent<ScriptComponent>();
                ScriptEngine::OnCreateEntity(e);
                const ScriptEntry entry {text};
                e.PatchComponent<ScriptComponent>([&](auto& scripts) { scripts.Entries.push_back(entry); });
                return entry.InstanceID;
            }
            case SceneOp::EnableScript:
            case SceneOp::RemoveScript: {
                if (!e.HasComponent<ScriptComponent>())
                    return 0;
                auto& entries = e.GetComponent<ScriptComponent>().Entries;
                for (auto it = entries.begin(); it != entries.end(); ++it)
                    if (it->InstanceID == arg)
                    {
                        e.PatchComponent<ScriptComponent>([&](auto& scripts) {
                            if (op == SceneOp::EnableScript)
                                it->Enabled = capacity != 0;
                            else
                                scripts.Entries.erase(it);
                        });
                        return 1;
                    }
                return 0;
            }
            case SceneOp::AnimatorEnabled:
                if (!e.HasComponent<AnimatorComponent>())
                    return 0;
                if (arg)
                    e.GetComponent<AnimatorComponent>().Enabled = arg == 2;
                return e.GetComponent<AnimatorComponent>().Enabled;
            case SceneOp::RemoveNative:
                switch (Scripting::ComponentType(arg))
                {
                    case Scripting::ComponentType::DirLightComponent:
                        return RemoveNative<DirLightComponent>(e);
                    case Scripting::ComponentType::PointLightComponent:
                        return RemoveNative<PointLightComponent>(e);
                    case Scripting::ComponentType::SpotLightComponent:
                        return RemoveNative<SpotLightComponent>(e);
                    case Scripting::ComponentType::AreaLightComponent:
                        return RemoveNative<AreaLightComponent>(e);
                    case Scripting::ComponentType::MeshComponent:
                        return RemoveNative<EditableMeshComponent>(e) ? 1 : RemoveNative<MeshComponent>(e);
                    case Scripting::ComponentType::VideoPlayerComponent:
                        return RemoveNative<VideoPlayerComponent>(e);
                    case Scripting::ComponentType::VolumeComponent:
                        return RemoveNative<VolumeComponent>(e);
                    case Scripting::ComponentType::ReflectionProbeComponent:
                        return RemoveNative<ReflectionProbeComponent>(e);
                    case Scripting::ComponentType::IrradianceVolumeComponent:
                        return RemoveNative<IrradianceVolumeComponent>(e);
                    case Scripting::ComponentType::FogVolumeComponent:
                        return RemoveNative<FogVolumeComponent>(e);
                    case Scripting::ComponentType::IKComponent:
                        return RemoveNative<IKComponent>(e);
                    case Scripting::ComponentType::ShapeKeysComponent:
                        return RemoveNative<ShapeKeysComponent>(e);
                    case Scripting::ComponentType::AimConstraintComponent:
                        return RemoveNative<AimConstraintComponent>(e);
                    case Scripting::ComponentType::MultiParentConstraintComponent:
                        return RemoveNative<MultiParentConstraintComponent>(e);
                    case Scripting::ComponentType::PoseDriverComponent:
                        return RemoveNative<PoseDriverComponent>(e);
                    case Scripting::ComponentType::SurfaceAnchorComponent:
                        return RemoveNative<SurfaceAnchorComponent>(e);
                    case Scripting::ComponentType::AudioListenerComponent:
                        return RemoveNative<AudioListenerComponent>(e);
                    case Scripting::ComponentType::AudioReverbZoneComponent:
                        return RemoveNative<AudioReverbZoneComponent>(e);
                    case Scripting::ComponentType::GeometryCacheComponent:
                        return RemoveNative<GeometryCacheComponent>(e);
                    case Scripting::ComponentType::MaterialParameterDriversComponent:
                        return RemoveNative<MaterialParameterDriversComponent>(e);
                    case Scripting::ComponentType::CameraComponent:
                        return RemoveNative<CameraComponent>(e);
                    case Scripting::ComponentType::ScriptComponent:
                        return RemoveNative<ScriptComponent>(e);
                    case Scripting::ComponentType::TextComponent:
                        return RemoveNative<TextComponent>(e);
                    case Scripting::ComponentType::LineComponent:
                        return RemoveNative<LineComponent>(e);
                    case Scripting::ComponentType::TrailComponent:
                        return RemoveNative<TrailComponent>(e);
                    case Scripting::ComponentType::TilemapComponent:
                        return RemoveNative<TilemapComponent>(e);
                    case Scripting::ComponentType::SpriteAnimatorComponent:
                        return RemoveNative<SpriteAnimatorComponent>(e);
                    case Scripting::ComponentType::SortingGroupComponent:
                        return RemoveNative<SortingGroupComponent>(e);
                    case Scripting::ComponentType::Light2DComponent:
                        return RemoveNative<Light2DComponent>(e);
                    case Scripting::ComponentType::ShadowCaster2DComponent:
                        return RemoveNative<ShadowCaster2DComponent>(e);
                    case Scripting::ComponentType::SpriteMaskComponent:
                        return RemoveNative<SpriteMaskComponent>(e);
                    case Scripting::ComponentType::SpriteRendererComponent:
                        return RemoveNative<SpriteRendererComponent>(e);
                    case Scripting::ComponentType::UIScreenComponent:
                        return RemoveNative<UIScreenComponent>(e);
                    case Scripting::ComponentType::UIWorldComponent:
                        return RemoveNative<UIWorldComponent>(e);
                    case Scripting::ComponentType::AnimatorComponent:
                        return RemoveNative<AnimatorComponent>(e);
                    case Scripting::ComponentType::TimelinePlayerComponent:
                        return RemoveNative<TimelinePlayerComponent>(e);
                    case Scripting::ComponentType::RigidBodyComponent:
                        return RemoveNative<RigidBodyComponent>(e);
                    case Scripting::ComponentType::RigidBody2DComponent:
                        return RemoveNative<RigidBody2DComponent>(e);
                    case Scripting::ComponentType::BoxCollider2DComponent:
                        return RemoveNative<BoxCollider2DComponent>(e);
                    case Scripting::ComponentType::CircleCollider2DComponent:
                        return RemoveNative<CircleCollider2DComponent>(e);
                    case Scripting::ComponentType::CapsuleCollider2DComponent:
                        return RemoveNative<CapsuleCollider2DComponent>(e);
                    case Scripting::ComponentType::PolygonCollider2DComponent:
                        return RemoveNative<PolygonCollider2DComponent>(e);
                    case Scripting::ComponentType::EdgeCollider2DComponent:
                        return RemoveNative<EdgeCollider2DComponent>(e);
                    case Scripting::ComponentType::Area2DComponent:
                        return RemoveNative<Area2DComponent>(e);
                    case Scripting::ComponentType::Joint2DComponent:
                        return RemoveNative<Joint2DComponent>(e);
                    case Scripting::ComponentType::CharacterController2DComponent:
                        return RemoveNative<CharacterController2DComponent>(e);
                    case Scripting::ComponentType::BoxColliderComponent:
                        return RemoveNative<BoxColliderComponent>(e);
                    case Scripting::ComponentType::SphereColliderComponent:
                        return RemoveNative<SphereColliderComponent>(e);
                    case Scripting::ComponentType::CapsuleColliderComponent:
                        return RemoveNative<CapsuleColliderComponent>(e);
                    case Scripting::ComponentType::MeshColliderComponent:
                        return RemoveNative<MeshColliderComponent>(e);
                    case Scripting::ComponentType::WindZoneComponent:
                        return RemoveNative<WindZoneComponent>(e);
                    case Scripting::ComponentType::CharacterControllerComponent:
                        return RemoveNative<CharacterControllerComponent>(e);
                    case Scripting::ComponentType::JointComponent:
                        return RemoveNative<JointComponent>(e);
                    case Scripting::ComponentType::SpringBoneComponent:
                        return RemoveNative<SpringBoneComponent>(e);
                    case Scripting::ComponentType::MotionColliderComponent:
                        return RemoveNative<MotionColliderComponent>(e);
                    case Scripting::ComponentType::ClothComponent:
                        return RemoveNative<ClothComponent>(e);
                    case Scripting::ComponentType::RagdollComponent:
                        return RemoveNative<RagdollComponent>(e);
                    case Scripting::ComponentType::ForceFieldComponent:
                        return RemoveNative<ForceFieldComponent>(e);
                    case Scripting::ComponentType::VehicleComponent:
                        return RemoveNative<VehicleComponent>(e);
                    case Scripting::ComponentType::ParticleSystemComponent:
                        return RemoveNative<ParticleSystemComponent>(e);
                    case Scripting::ComponentType::AudioSourceComponent:
                        return RemoveNative<AudioSourceComponent>(e);
                    case Scripting::ComponentType::MusicSetPlayerComponent: return RemoveNative<MusicSetPlayerComponent>(e);
                    default: return 0;
                }
            case SceneOp::Valid:
                return 1;
            case SceneOp::Pending:
                return scene.PendingDestroy(id);
            case SceneOp::Name: {
                auto& name = e.GetComponent<TagComponent>().Tag;
                if (name.size() <= size_t(capacity))
                    std::memcpy(data, name.data(), name.size());
                return name.size();
            }
            case SceneOp::Rename:
                e.PatchComponent<TagComponent>([&](auto& tag) { tag.Tag = text; });
                return 1;
            case SceneOp::Active:
                return !e.HasComponent<ActiveComponent>() || e.GetComponent<ActiveComponent>().Active;
            case SceneOp::Activate:
                scene.SetEntityActive(e, arg != 0);
                return 1;
            case SceneOp::Hierarchy:
                return scene.IsEntityActive(e);
            case SceneOp::Parent:
                return links.Parent;
            case SceneOp::Orientation: {
                auto q = WorldOrientation(scene, e);
                static_assert(sizeof(q) == 16 && offsetof(glm::quat, w) == 0);
                std::memcpy(data, &q, sizeof(q));
                return 1;
            }
            case SceneOp::Reparent: {
                auto parent = Resolve(arg);
                if (arg && !parent)
                    return 0;
                if (!capacity)
                    return scene.SetParent(e, parent, {}, false);
                auto local = glm::inverse(WorldOrientation(scene, parent)) * WorldOrientation(scene, e);
                if (!scene.SetParent(e, parent, {}, true))
                    return 0;
                // Preserve the exact matrix and rotation separately when scale introduces shear.
                e.PatchComponent<TransformComponent>([&](auto& tr) {
                    tr.ImportedRotation = tr.Rotation = glm::eulerAngles(local);
                });
                return 1;
            }
            case SceneOp::Count:
                return links.Children.size();
            case SceneOp::Child:
                return arg < links.Children.size() ? uint64_t(links.Children[arg]) : 0;
            case SceneOp::World: {
                static_assert(sizeof(glm::mat4) == 64 && sizeof(glm::vec3) == 12);
                auto world = scene.GetWorldTransform(e);
                std::memcpy(data, &world, sizeof(world));
                return 1;
            }
            case SceneOp::Scale:
                std::memcpy(data, &e.GetComponent<TransformComponent>().Scale, sizeof(glm::vec3));
                return 1;
            case SceneOp::SetScale:
                e.PatchComponent<TransformComponent>([&](auto& tr) { std::memcpy(&tr.Scale, data, sizeof(tr.Scale)); });
                return 1;
            default:
                return 0;
        }
    }
    catch (const std::exception& error)
    {
        if (Log::GetCoreLogger())
            CORE_ERROR("Scene operation {} on entity {} failed: {}", command, id, error.what());
        return 0;
    }
    catch (...)
    {
        if (Log::GetCoreLogger())
            CORE_ERROR("Scene operation {} on entity {} failed", command, id);
        return 0;
    }
}
