namespace Kans
{
    bool EditorLayer::PrefabDocument::Load(const std::string* recovered)
    {
        auto fail = [&](const AssetError& error) {
            Owner.Record(error);
            return false;
        };
        auto        bytes = ReadProductFile(File);
        std::string disk;
        if (auto error = std::get_if<AssetError>(&bytes))
        {
            if (!recovered)
                return fail(*error);
        }
        else
        {
            auto& buffer = std::get<std::vector<std::byte>>(bytes);
            if (!buffer.empty())
                disk.assign(reinterpret_cast<const char*>(buffer.data()), buffer.size());
        }
        auto parsed = ParsePrefabSource(recovered ? *recovered : disk);
        if (auto error = std::get_if<AssetError>(&parsed))
            return fail(*error);
        const auto& data = std::get<AuthoredPrefabData>(parsed);
        // The validation scene omits plugins. Decode the original rows on the editor thread.
        auto loaded = SceneSerializer::DeserializeNodeChecked(*data.Document, true);
        if (auto error = std::get_if<AssetError>(&loaded))
            return fail(*error);
        auto scene                                       = std::get<Ref<Scene>>(loaded);
        auto root                                        = scene->GetEntityByUUID(data.Root);
        root.GetComponent<TransformComponent>().Position = {};
        if (Owner.m_Assets)
        {
            scene->SetPrefabAssetManager(Owner.m_Assets.get());
            scene->GetRenderWorld().SetAssetManager(Owner.m_Assets.get());
            for (auto link : data.Links)
                if (auto error = PreparePrefab(*Owner.m_Assets, link))
                    Owner.Record(*error);
            scene->UpdatePrefabs();
        }
        auto next         = std::make_shared<SceneTabState>();
        next->Root        = data.Root;
        next->ActiveScene = scene;
        next->Visibility.Load(*scene, EditorVisibilityStore::ProjectKey(File, KansFileSystem::GetProjectRoot()));
        next->History.Reset(*scene);
        if (recovered)
            next->History.MarkRecovered();
        if (State)
        {
            next->PreviewLight = State->PreviewLight;
            next->Camera       = Active() ? Owner.m_ViewportPanel.GetCameraState() : State->Camera;
            auto keep          = [&](UUID id) {
                if (scene->GetEntityByUUID(id))
                    next->Selection.push_back(id);
            };
            if (Active())
            {
                for (auto entity : Owner.m_HierarchyPanel.GetSelection())
                    keep(entity.GetUUID());
            }
            else
                for (auto id : State->Selection)
                    keep(id);
        }
        else
        {
            next->Selection.push_back(data.Root);
            EditorCamera camera;
            camera.SetRotation(0.65f, -0.35f);
            scene->UpdateBounds();
            auto bounds = scene->GetWorldBounds(root);
            camera.Focus(bounds.IsValid() ? bounds.Center() : glm::vec3 {},
                         bounds.IsValid() ? std::max(0.5f, bounds.Radius()) : 1.f);
            next->Camera = {camera.GetState()};
        }
        if (State && Active() && !Owner.SwitchSceneTab(next))
            return false;
        Disk  = std::move(disk);
        State = std::move(next);
        return true;
    }

    bool EditorLayer::OpenPrefab(const std::filesystem::path& file)
    {
        if (m_Prefabs.Focus(file))
            return true;
        auto doc  = std::make_unique<PrefabDocument>(*this);
        doc->File = file;
        if (!doc->Load())
            return false;
        m_Prefabs.Open(std::move(doc), AssetEditorHost::MainWindow);
        return true;
    }

    bool EditorLayer::OpenPrefab(Entity instance)
    {
        if (!instance || !instance.HasComponent<PrefabInstanceComponent>())
            return false;
        const auto file = SourceFileOf(instance.GetComponent<PrefabInstanceComponent>().Prefab);
        if (!OpenPrefab(file))
            return false;
        auto* doc      = static_cast<PrefabDocument*>(m_Prefabs.Find(file));
        doc->Context   = m_ActiveScene;
        doc->Instance  = instance.GetUUID();
        doc->ShowScene = true;
        return true;
    }

    EditorLayer::PrefabDocument* EditorLayer::CurrentPrefab() const
    {
        return m_MajorTabs.ActiveEditor() == &m_Prefabs ? static_cast<PrefabDocument*>(m_MajorTabs.ActiveDocument()) :
                                                          nullptr;
    }

    void EditorLayer::PrefabDocument::SubmitContext()
    {
        if (!Active() || !ShowScene)
            return;
        auto context  = Context.lock();
        auto instance = context ? context->GetEntityByUUID(Instance) : Entity {};
        if (!instance || context == World())
            return;
        auto placement = context->GetWorldTransform(instance);
        if (glm::determinant(glm::mat3(placement)) == 0)
            return;
        // Keep picking and gizmos in prefab space. Only submit render proxies from
        // the surrounding world, in the inverse frame of the selected instance.
        auto& world = context->GetRenderWorld();
        world.Synchronize(false);
        std::unordered_set<UUID> hidden;
        if (context == Owner.LevelScene())
            hidden = Owner.m_Level.Visibility.Hidden();
        hidden.insert(Instance);
        const auto        toLocal = glm::inverse(placement);
        static const auto grey    = CreateRef<const InstanceMaterialParameters>(
            InstanceMaterialParameters {{"BaseColor", {0.32f, 0.32f, 0.32f, 1.f}, true, true}});
        std::vector<ViewShaderDraw> draws;
        for (const auto& proxy : world.CollectDraws(0, world.ResolveHiddenEntities(hidden)))
        {
            ViewShaderDraw draw {};
            draw.Mesh        = proxy.Mesh;
            draw.Section     = proxy.Section;
            draw.Transform   = toLocal * proxy.Transform;
            draw.LocalBounds = proxy.LocalBounds;
            draw.SkinPose    = proxy.SkinPose;
            draw.Parameters  = grey;
            draw.ViewMode    = SceneViewMode::Lit;
            draw.Stencil     = ModelStencilMode::Disabled;
            draw.CastShadows = false;
            draws.push_back(std::move(draw));
        }
        Owner.m_Viewport->SetSurroundings(std::move(draws));
    }

    void EditorLayer::ApplyPreviewLight()
    {
        m_Viewport->PreviewExposure.reset();
        if (!m_EditingPrefab)
            return;
        auto& world           = m_ActiveScene->GetRenderWorld();
        world.EnvironmentPath = KansFileSystem::GetResoucesFolder() / "Environment/sea_of_clouds_2k.hdr";
        if (m_EditingPrefab->PreviewLight)
        {
            MaterialPreviewRenderer::SetPreviewLight(world);
            // Match ConfigureWorldView's prepared maps. Never request a bake for an unlit viewport.
            if (m_Viewport->GetEnvironment()->Maps.IrradianceMap)
                world.Environment->Map = world.EnvironmentPath;
            m_Viewport->PreviewExposure = MaterialPreviewRenderer::PreviewExposure;
        }
        else
        {
            world.Environment.emplace().Map.clear();
            world.SetProceduralLights({});
        }
    }

    void EditorLayer::SyncSceneTab()
    {
        auto* doc = CurrentPrefab();
        SwitchSceneTab(doc ? doc->State : nullptr);
    }

    bool EditorLayer::AcceptPrefab(const std::filesystem::path& file)
    {
        auto* active = CurrentPrefab();
        if (!active || Browser::KindOf(file, false) != Browser::AssetKind::Prefab)
            return true;
        std::set<std::filesystem::path> visited;
        std::string                     chain = active->GetName();
        auto                            check = [&](auto&& self, const std::filesystem::path& path) -> bool {
            if (!visited.insert(path).second)
                return true;
            const auto length = chain.size();
            chain += " -> " + path.stem().u8string();
            if (SameEditorSource(active->File, path))
            {
                Record(AssetError {AssetErrorCode::InvalidData, "Nested prefab cycle: " + chain});
                return false;
            }
            if (auto* doc = static_cast<PrefabDocument*>(m_Prefabs.Find(path)); doc && doc->IsDirty())
            {
                auto world = doc->World();
                auto visit = [&](auto&& walk, Entity entity) -> bool {
                    if (entity.HasComponent<PrefabInstanceComponent>() &&
                        !self(self, SourceFileOf(entity.GetComponent<PrefabInstanceComponent>().Prefab)))
                        return false;
                    for (auto child : world->GetChildren(entity))
                        if (!walk(walk, child))
                            return false;
                    return true;
                };
                if (!visit(visit, world->GetEntityByUUID(doc->State->Root)))
                    return false;
            }
            if (auto id = FindPublished(path, AssetType::Prefab); id.IsValid() && m_Assets)
            {
                auto loaded = m_Assets->Load<AuthoredPrefabAsset>(id);
                if (auto error = std::get_if<AssetError>(&loaded))
                {
                    Record(*error);
                    return false;
                }
                for (auto link : std::get<Ref<const AuthoredPrefabAsset>>(loaded)->GetData().Links)
                    if (!self(self, SourceFileOf(link)))
                        return false;
            }
            chain.resize(length);
            return true;
        };
        return check(check, file);
    }

    AutosaveSource EditorLayer::PrefabDocument::CaptureAutosave()
    {
        return {File, "Prefab", [restore = History().EditedScene(), root = State->Root] {
                    Scene scene;
                    restore(scene);
                    auto encoded = EncodePrefabSource(scene, scene.GetEntityByUUID(root));
                    if (auto error = std::get_if<AssetError>(&encoded))
                        throw std::runtime_error(error->Message);
                    return std::get<std::string>(std::move(encoded));
                }};
    }

    bool EditorLayer::PrefabDocument::Save()
    {
        if (Active())
            Owner.CommitSceneEdits();
        if (!IsDirty())
            return true;
        auto scene = World();
        auto fail  = [&](const AssetError& error) {
            Owner.Record(error);
            return false;
        };
        if (scene->GetRootEntities().size() != 1)
            return fail({AssetErrorCode::InvalidData, "A prefab needs one root"});
        auto result = EncodePrefabSource(*scene, scene->GetEntityByUUID(State->Root));
        if (auto error = std::get_if<AssetError>(&result))
            return fail(*error);
        auto& text = std::get<std::string>(result);
        if (Owner.m_AssetImports)
        {
            if (auto error = SavePrefabDocument(*scene, *Owner.m_AssetImports, File, Disk, text))
                return fail(*error);
            if (Owner.m_MaterialThumbnails && Owner.m_Assets)
                Owner.Record(Owner.RefreshProductAssets());
            if (!Owner.m_Play.IsActive())
                Owner.LevelScene()->UpdatePrefabs();
        }
        else
        {
            AssetDocument source;
            source.Disk = Disk;
            if (auto error = source.WriteSource(File, text))
                return fail(*error);
        }
        Disk = std::move(text);
        History().MarkSaved();
        return true;
    }
} // namespace Kans
