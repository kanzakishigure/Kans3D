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
    Orientation
};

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
            return 0;
        auto& scene = *context;
        auto  e     = Resolve(id);
        auto  op    = SceneOp(command);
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
                for (const auto& product : assets->GetRegistry()->GetAllProducts())
                    if (product.Location.RelativeFile.GetPath() == std::filesystem::u8path(text))
                    {
                        asset = product.Metadata.assetID;
                        break;
                    }
            if (!asset.IsValid() || !std::holds_alternative<Ref<const PrefabAsset>>(assets->Load<PrefabAsset>(asset)))
                return 0;
            auto root = scene.InstantiatePrefab(asset, {}, id);
            scene.UpdatePrefabs();
            return root.GetUUID();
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
    catch (...)
    {
        return 0;
    }
}
