using PrefabChanges = std::map<std::string, PrefabNodeOverride>;

void BindScenePrefabs(Scene& scene, AssetManager* assets)
{
    if (!assets)
        return;
    scene.SetPrefabAssetManager(assets);
    std::set<AssetID> requested;
    WalkEntities(scene, [&](Entity entity, const std::string&) {
        if (!entity.HasComponent<PrefabInstanceComponent>())
            return;
        const auto id = entity.GetComponent<PrefabInstanceComponent>().Prefab;
        if (requested.insert(id).second && assets->GetRegistry()->Find(id, assets->GetTarget()))
            if (auto error = PreparePrefab(*assets, id); error && Log::GetCoreLogger())
                CORE_WARN("Cannot expand {}: {}", id.ToString(), error->Message);
    });
    scene.UpdatePrefabs(std::chrono::steady_clock::time_point::max(), false);
}

struct PrefabSelection
{
    Entity                   Root;
    std::vector<std::string> Keys;
    std::string              Field;
    bool                     All = false;

    PrefabSelection(Scene& scene, Entity item, const J& args) : Root(item)
    {
        Field                     = IndexedPath(args.value("field", args.value("path", "")));
        const std::string scripts = "ScriptComponent.Entries.";
        if (!args.contains("key") && Field.rfind(scripts, 0) == 0 && item.HasComponent<ScriptComponent>())
        {
            const auto end   = Field.find('.', scripts.size());
            const auto index = Field.substr(scripts.size(), end - scripts.size());
            Require(!index.empty() && index.find_first_not_of("0123456789") == std::string::npos,
                    "Use a script entry index starting at 0");
            const auto& entry = item.GetComponent<ScriptComponent>().Entries.at(std::stoull(index));
            Field.replace(scripts.size(), index.size(), std::to_string(entry.InstanceID));
        }
        while (Root.HasComponent<PrefabOwnedComponent>())
        {
            const auto& owned = Root.GetComponent<PrefabOwnedComponent>();
            Keys.push_back(owned.NodeKey);
            Root = scene.GetEntityByUUID(owned.Instance);
            Require(bool(Root), "Missing prefab owner");
        }
        std::reverse(Keys.begin(), Keys.end());
        Require(Root.HasComponent<PrefabInstanceComponent>() && Root.GetComponent<PrefabInstanceComponent>().Definition,
                "Choose a loaded user prefab");
        if (args.contains("key"))
        {
            std::istringstream path(args.at("key").get<std::string>());
            for (std::string key; std::getline(path, key, '/');)
                Keys.push_back(key);
        }
        const auto scope = args.value("scope", !Field.empty() ? "field" : Keys.empty() ? "all" : "object");
        Require(scope == "all" || scope == "object" || scope == "field", "Choose field, object or all");
        Require((scope == "field") == !Field.empty(), "Specify a path for a field change");
        All = scope == "all";
        if (Keys.empty())
            Keys.emplace_back("@");
        else if (item != Root && item.HasComponent<PrefabInstanceComponent>() && !args.contains("key") &&
                 Field != "TransformComponent.Position" && Field != "TransformComponent.Rotation")
            Keys.emplace_back("@");
    }

    PrefabChanges Take(PrefabChanges& remaining) const
    {
        if (All)
            return std::exchange(remaining, PrefabChanges {});
        PrefabChanges selected;
        auto          extract = [&](auto&& self, PrefabChanges& from, PrefabChanges& to, size_t index) -> void {
            const auto& key   = Keys[index];
            auto        found = from.find(key);
            Require(found != from.end(), "No change on " + key);
            auto& change = found->second;
            if (index + 1 < Keys.size())
                self(self, change.Nested, to[key].Nested, index + 1);
            else if (Field.empty())
                to[key] = std::exchange(change, PrefabNodeOverride {});
            else
            {
                auto& saved = to[key].Fields;
                for (auto it = change.Fields.begin(); it != change.Fields.end();)
                {
                    std::string path;
                    for (const auto& name : it->Path)
                        path += (path.empty() ? "" : ".") + name;
                    if (path == Field || path.rfind(Field + ".", 0) == 0)
                    {
                        saved.push_back(*it);
                        it = change.Fields.erase(it);
                    }
                    else
                        ++it;
                }
                Require(!saved.empty(), "No change to " + Field);
            }
            if (change.Empty())
                from.erase(found);
        };
        extract(extract, remaining, selected, 0);
        return selected;
    }
};

// Rows inside nested instances are stored as changes on a placement. Check
// their live component references with the same codecs as ordinary objects.
void CheckNestedReferences(Scene& scene, Entity root)
{
    SceneSnapshot      parts;
    std::set<uint64_t> included;
    auto               collect = [&](auto&& self, Entity entity) -> void {
        included.insert(entity.GetUUID());
        if (entity.HasComponent<PrefabOwnedComponent>() || entity.HasComponent<PrefabInstanceComponent>())
        {
            auto& part = parts.Entities.emplace_back(CaptureEntity(scene, entity.GetUUID()));
            part.Prefab.reset();
            part.PrefabParent.reset();
            part.Relationship = {};
            parts.RootOrder.push_back(part.ID);
        }
        for (auto child : scene.GetChildren(entity))
            self(self, child);
    };
    collect(collect, root);
    if (parts.Entities.empty())
        return;
    Scene scratch;
    scratch.Restore(parts);
    for (auto part : scratch.GetRootEntities())
        VisitEntityReferences(part, [&](uint64_t id) {
            if (id && !included.count(id))
            {
                auto       target = scene.GetEntityByUUID(id);
                const auto name   = target ? target.GetComponent<TagComponent>().Tag : std::to_string(id);
                throw std::invalid_argument(part.GetComponent<TagComponent>().Tag + " refers to " + name +
                                            " outside the prefab");
            }
            return id;
        });
}

void UnpackInstance(Scene& scene, Entity root)
{
    auto definition = root.GetComponent<PrefabInstanceComponent>().Definition;
    if (!definition)
    {
        root.RemoveComponent<PrefabInstanceComponent>();
        return;
    }
    const auto& data = definition->GetData();
    // Inner placements store their defaults in the enclosing file. Expansion
    // exposes only scene edits, so keep the other fields when writing one back.
    auto inherit = [](auto&& self, PrefabChanges& changes, const PrefabChanges& defaults) -> void {
        for (const auto& [key, saved] : defaults)
        {
            auto& current   = changes[key];
            current.Removed = current.Removed || saved.Removed;
            for (const auto& field : saved.Fields)
                if (std::none_of(current.Fields.begin(), current.Fields.end(), [&](const PrefabField& value) {
                        return value.Path == field.Path;
                    }))
                    current.Fields.push_back(field);
            self(self, current.Nested, saved.Nested);
        }
    };
    for (auto local : data.Order)
    {
        auto placement = data.Defaults->GetEntityByUUID(local);
        if (!placement.HasComponent<PrefabInstanceComponent>())
            continue;
        const auto& link = placement.GetComponent<PrefabInstanceComponent>();
        if (!link.Authored)
            continue;
        auto part = scene.GetEntityByUUID(Scene::PrefabEntityUUID(root.GetUUID(), "p" + std::to_string(local)));
        if (!part)
            continue; // A removed child has no placement to keep.
        Require(part.HasComponent<PrefabInstanceComponent>(), "Missing nested prefab");
        if (!link.Overrides.empty())
            part.PatchComponent<PrefabInstanceComponent>([&](auto& placementLink) {
                inherit(inherit, placementLink.Overrides, link.Overrides);
                RefreshPrefabFieldValues(scene, part.GetUUID(), placementLink.Overrides);
            });
    }
    root.RemoveComponent<PrefabInstanceComponent>();
}

// Keep source object numbers stable when writing back the selected changes.
// First use the normal encoder to check references using the scene's names.
std::string AppliedPrefabSource(Scene& scene, Entity root, const PrefabChanges& selected, bool additions, UUID addition)
{
    const auto& instance = root.GetComponent<PrefabInstanceComponent>();
    Require(scene.GetAssetManager() != nullptr, "No project assets");
    if (auto error = PreparePrefab(*scene.GetAssetManager(), instance.Prefab))
        throw std::invalid_argument(error->Message);
    SceneSnapshot snapshot;
    if (root.HasComponent<PrefabOwnedComponent>())
    {
        auto& placement        = snapshot.Entities.emplace_back(CaptureEntity(scene, root.GetUUID()));
        placement.Relationship = {};
        placement.PrefabParent.reset();
        placement.Prefab->GeneratedInstance = false;
        snapshot.RootOrder.push_back(root.GetUUID());
    }
    else
        snapshot = scene.Capture();
    const auto& data     = instance.Definition->GetData();
    for (auto& item : snapshot.Entities)
        if (item.ID == root.GetUUID())
        {
            item.Prefab->Overrides = selected;
            item.Transform         = data.Defaults->GetEntityByUUID(data.Root).GetComponent<TransformComponent>();
        }
    Scene copy;
    copy.SetPrefabAssetManager(scene.GetAssetManager());
    copy.Restore(snapshot);
    auto projected = copy.GetEntityByUUID(root.GetUUID());
    Require(projected && projected.GetComponent<PrefabInstanceComponent>().Expanded,
            "Could not expand the prefab before applying changes. " + copy.GetLoadState().Describe());
    if (!additions)
    {
        auto prune = [&](auto&& self, Entity parent) -> void {
            for (auto child : copy.GetChildren(parent))
                if (child.HasComponent<PrefabOwnedComponent>())
                    self(self, child);
                else if (child.GetUUID() != addition)
                    copy.DestroyEntity(child);
        };
        prune(prune, projected);
    }
    UnpackInstance(copy, projected);
    CheckNestedReferences(copy, projected);
    const auto                   encoded = Checked(EncodePrefabSource(copy, projected));
    auto                         source  = YAML::Load(encoded);
    std::map<uint64_t, uint64_t> ids {{root.GetUUID(), data.Root}};
    for (auto local : data.Order)
        if (local != data.Root)
            ids.emplace(Scene::PrefabEntityUUID(root.GetUUID(), "p" + std::to_string(local)), local);
    auto localID   = [&](uint64_t id) { return ids.count(id) ? ids.at(id) : id; };
    source["Root"] = data.Root;
    for (YAML::Node row : source["Entities"])
    {
        const auto original = row["Entity"].as<uint64_t>();
        auto       entity   = copy.GetEntityByUUID(original);
        VisitEntityReferences(entity, localID);
        if (entity.HasComponent<PrefabInstanceComponent>())
            RefreshPrefabFieldValues(copy, original, entity.GetComponent<PrefabInstanceComponent>().Overrides, localID);
        auto updated = SceneSerializer::SerializeRow(entity);
        if (entity.HasComponent<CameraComponent>() && !entity.GetComponent<CameraComponent>().FixedAspectRatio)
            updated["CameraComponent"]["AspectRatio"] = row["CameraComponent"]["AspectRatio"];
        updated["Entity"] = localID(original);
        if (const YAML::Node parent = std::as_const(row)["Parent"])
            updated["Parent"] = localID(parent.as<uint64_t>());
        else
        {
            updated.remove("Parent");
            updated.remove("PrefabParent");
        }
        if (entity.HasComponent<PrefabInstanceComponent>())
        {
            updated["PrefabInstanceComponent"]["DrawOrder"] = 0;
            if (entity.GetComponent<PrefabInstanceComponent>().Authored)
                updated.reset(PrefabPlacement(updated));
        }
        row = updated;
    }
    if (auto targets = std::as_const(source)["Targets"])
        for (auto entry : targets)
        {
            auto first = entry.second[0];
            first      = "p" + std::to_string(localID(std::stoull(first.Scalar().substr(1))));
        }
    return YAML::Dump(source);
}

AssetID ImportSavedPrefab(Scene& scene, const AssetDocuments& documents, const AssetPath& path)
{
    auto& imports = *documents.Imports;
    auto  paths   = J::array({path.ToString()});
    if (documents.Build)
        documents.Build(paths);
    else
    {
        auto reply = std::make_shared<J>();
        Checked(imports.StartToolImport({{"paths", paths}}, reply));
        while (!Checked(imports.Poll()))
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        // The scan preceding this build can leave a notification for the
        // pre-import registry. Consume it before installing the newer one.
        Checked(imports.ConsumeRuntimeRegistryChange());
        Checked(scene.GetAssetManager()->SetRegistry(imports.GetRuntimeAssetRegistry()));
        if (reply->contains("error"))
            throw std::runtime_error(reply->at("error").at("message").get<std::string>());
        if (reply->contains("results"))
            for (const auto& row : reply->at("results"))
                if (row.contains("error"))
                    throw std::runtime_error(row.at("error").at("message").get<std::string>());
    }
    auto*      assets   = scene.GetAssetManager();
    const auto registry = assets->GetRegistry();
    for (const auto& source : imports.GetKnownSources())
        if (source.Path == path)
            for (const auto& product : registry->GetAllProducts())
                if (product.Target == assets->GetTarget() && product.Metadata.Type == AssetType::Prefab &&
                    product.Metadata.assetID.GetSourceID() == source.sourceAssetID)
                {
                    // Undo must be able to restore all generated children before the next command runs.
                    if (auto error = PreparePrefab(*assets, product.Metadata.assetID))
                        throw std::runtime_error(error->Message);
                    return product.Metadata.assetID;
                }
    throw std::runtime_error("The prefab was not imported");
}

using PrefabWrites = std::vector<std::pair<AssetPath, SourceChange>>;

std::function<void(Scene&, bool)> PrefabFileHistory(const AssetDocuments* documents, const PrefabWrites& writes)
{
    PrefabWrites files;
    for (const auto& [path, change] : writes)
    {
        auto existing =
            std::find_if(files.begin(), files.end(), [&path = path](const auto& file) { return file.first == path; });
        if (existing != files.end())
            existing->second.After = change.After;
        else if (change.Before)
            files.emplace_back(path, change);
    }
    if (files.empty())
        return {};
    return [documents, files = std::move(files)](Scene& scene, bool redo) {
        std::vector<SourceChange> batch;
        for (const auto& [path, change] : files)
        {
            if (auto draft = documents->Find(change.File))
                Require(!draft->Dirty(), "Save the changes to " + path.ToString() + " first");
            batch.push_back(redo ? change : SourceChange {change.File, change.After, *change.Before});
            Require(Contents(change.File) == *batch.back().Before, path.ToString() + " changed since this step");
        }
        const auto& directory = documents->Imports->GetConfig().RootDirectory;
        SaveSources(directory, batch);
        try
        {
            for (const auto& file : files)
                ImportSavedPrefab(scene, *documents, file.first);
        }
        catch (...)
        {
            for (auto& change : batch)
                std::swap(*change.Before, change.After);
            SaveSources(directory, batch);
            for (const auto& file : files)
                ImportSavedPrefab(scene, *documents, file.first);
            throw;
        }
    };
}

void RollbackPrefabs(Scene& scene, const AssetDocuments& documents, PrefabWrites& writes)
{
    const auto& directory = documents.Imports->GetConfig().RootDirectory;
    for (auto it = writes.rbegin(); it != writes.rend(); ++it)
    {
        auto& [path, change] = *it;
        if (change.Before)
        {
            SaveSources(directory, {{change.File, change.After, *change.Before}});
            ImportSavedPrefab(scene, documents, path);
        }
        else
        {
            Require(Contents(change.File) == change.After, "File changed during rollback: " + path.ToString());
            auto&         imports = *documents.Imports;
            SourceAssetID created;
            for (const auto& source : imports.GetKnownSources())
                if (source.Path == path && source.Exists)
                    created = source.sourceAssetID;
            if (created.IsValid())
            {
                Checked(imports.DeleteSourceAsset(created));
                Checked(scene.GetAssetManager()->SetRegistry(imports.GetRuntimeAssetRegistry()));
            }
            else
                fs::remove(change.File);
        }
    }
}

AssetID PublishPrefab(Scene&                            scene,
                      PrefabWrites&                     writes,
                      const AssetDocuments&             documents,
                      const AssetPath&                  path,
                      const std::optional<std::string>& previous,
                      const std::string&                text,
                      bool                              restoring = false)
{
    auto& imports = *documents.Imports;
    auto  file    = imports.ResolveSourcePath(path);
    Require(path.IsValid() && file.extension() == ".prefab" && !imports.IsReadOnly(file),
            "Choose a writable .prefab in the project");
    Require(fs::is_directory(file.parent_path()), "Choose an existing asset folder");
    if (!previous && !restoring)
    {
        auto sidecar = file;
        sidecar += ".kmeta";
        Require(!fs::exists(fs::symlink_status(sidecar)), "This path already has an asset ID. Choose a new name");
    }
    Require(Checked(imports.GetSnapshot()).State != EditorAssetImportState::Building,
            "Wait for the current import to finish");
    if (auto draft = documents.Find(file))
        Require(!draft->Dirty(), "Save the changes to this prefab first");
    auto  definition = Checked(ParsePrefabSource(text));
    auto  registry   = imports.GetRuntimeAssetRegistry();
    auto* assets     = scene.GetAssetManager();
    Require(assets != nullptr, "No project assets");
    for (const auto& [id, type] : definition.Dependencies)
    {
        auto product = registry->Find(id, assets->GetTarget());
        Require(product && (type == AssetType::None || product->Metadata.Type == type),
                "Missing prefab dependency " + id.ToString());
    }
    if (!definition.Links.empty())
    {
        ImportContext context;
        context.SourceFile = file;
        for (const auto& source : imports.GetKnownSources())
            if (source.Path == path)
                context.SourceID = source.sourceAssetID;
        auto provider = Checked(LooseFileAssetProvider::Open(imports.GetProductDirectory()));
        auto pending  = definition.Links;
        while (!pending.empty())
        {
            const auto id = pending.back();
            pending.pop_back();
            if (context.ProductBytes.count(id))
                continue;
            auto product = registry->Find(id, assets->GetTarget());
            Require(bool(product), "Missing nested dependency " + id.ToString());
            const auto& metadata = product->Metadata;
            if (metadata.Type != AssetType::Prefab && metadata.Type != AssetType::Model)
                continue;
            context.ProductBytes.emplace(id, Checked(provider->Read(*product)));
            pending.insert(pending.end(), metadata.Dependencies.begin(), metadata.Dependencies.end());
        }
        if (auto error = ValidatePrefabGraph(definition, context))
            throw std::invalid_argument(error->Message);
    }
    Checked(EncodePrefabProduct(text));
    SourceChange change {file, previous, text};
    SaveSources(imports.GetConfig().RootDirectory, {change});
    writes.emplace_back(path, std::move(change));
    const auto id     = ImportSavedPrefab(scene, documents, path);
    auto       loaded = Checked(assets->Load<AuthoredPrefabAsset>(id));
    Require(YAML::Dump(*loaded->GetData().Document) == YAML::Dump(*definition.Document),
            "The prefab import did not publish the new file");
    return id;
}

J EditPrefab(Scene&                scene,
             Entity                item,
             const std::string&    op,
             const J&              args,
             const AssetDocuments* documents,
             PrefabWrites*         writes)
{
    Require(bool(item), "Choose an object");
    Require(!scene.GetPhysicsWorld(), "Stop Play before changing a prefab");
    scene.CapturePrefabOverrides();
    const bool    create = op == "prefab_create";
    const bool    save   = op != "prefab_revert";
    Entity        root   = item;
    PrefabChanges remaining, selected;
    const UUID    addition = args.contains("addition") ?
                                 ResolveToolEntity(scene, args.at("addition").get<std::string>()).GetUUID() :
                                 UUID(0);
    bool          all = true;
    if (create)
    {
        const auto name  = item.GetComponent<TagComponent>().Tag;
        auto       check = [&](auto&& self, Entity object) -> void {
            const auto& tag = object.GetComponent<TagComponent>().Tag;
            if (object.HasComponent<VolumeComponent>() &&
                object.GetComponent<VolumeComponent>().Shape == VolumeShape::Global)
                throw std::invalid_argument(tag + " affects the whole scene. Set Volume Shape to Box or Sphere.");
            if (object.HasComponent<WindZoneComponent>() &&
                object.GetComponent<WindZoneComponent>().Shape == FieldShape::Infinite)
                throw std::invalid_argument(tag + " affects the whole scene. Choose a bounded Wind Zone Shape.");
            if (object.HasComponent<ForceFieldComponent>() &&
                object.GetComponent<ForceFieldComponent>().Shape == FieldShape::Infinite)
                throw std::invalid_argument(tag + " affects the whole scene. Choose a bounded Force Field Shape.");
            for (auto child : scene.GetChildren(object))
                self(self, child);
        };
        check(check, item);
        Require(!item.HasComponent<PrefabOwnedComponent>(), name + " belongs to an instance. Unpack its root first.");
        if (item.HasComponent<PrefabInstanceComponent>())
        {
            Require(args.contains("nested"), "Choose whether to keep the instance inside the new prefab.");
            Require(item.GetComponent<PrefabInstanceComponent>().Expanded,
                    "Wait for " + name + " to load before making a copy.");
            if (args.at("nested").get<bool>())
            {
                root = scene.CreateEntity(name);
                Require(scene.SetParent(root, scene.GetParent(item), item, false) &&
                            scene.SetParent(item, root, {}, false),
                        "Cannot group " + name);
                auto& transform = item.GetComponent<TransformComponent>();
                auto& group     = root.GetComponent<TransformComponent>();
                group.Position  = std::exchange(transform.Position, glm::vec3(0));
                group.Rotation  = std::exchange(transform.Rotation, glm::vec3(0));
            }
            else
            {
                const auto reason = SceneOperations::UnpackReason(scene, item, false);
                Require(reason.empty(), reason);
                UnpackInstance(scene, item);
            }
        }
    }
    else
    {
        PrefabSelection selection(scene, item, args);
        root      = selection.Root;
        all       = selection.All;
        remaining = root.GetComponent<PrefabInstanceComponent>().Overrides;
        if (addition == UUID(0))
            selected = selection.Take(remaining);
        else
            all = false;
    }
    auto destination = root;
    if (op == "prefab_apply" && args.contains("target"))
    {
        const auto target = Id(ResolveToolEntity(scene, args.at("target").get<std::string>()));
        while (Id(destination) != target)
        {
            Require(selected.size() == 1 && !selected.begin()->second.Nested.empty(),
                    "Choose a prefab containing this change");
            const auto& [key, edit] = *selected.begin();
            destination             = scene.GetEntityByUUID(Scene::PrefabEntityUUID(destination.GetUUID(), key));
            Require(destination && destination.HasComponent<PrefabInstanceComponent>() &&
                        destination.GetComponent<PrefabInstanceComponent>().Definition,
                    "The nested prefab is unavailable");
            PrefabChanges nested = edit.Nested;
            selected             = std::move(nested);
        }
    }
    // Additions become inherited objects on apply. Reserve the complete replacement
    // tree first, including the generated children of nested placements.
    std::vector<Entity>          additions;
    std::map<uint64_t, uint64_t> remap;
    std::set<uint64_t>           reserved;
    if (all || addition != UUID(0))
    {
        auto visit = [&](auto&& self, Entity parent, bool added) -> void {
            for (auto child : scene.GetChildren(parent))
            {
                const bool ordinary = !child.HasComponent<PrefabOwnedComponent>();
                if (ordinary && !added)
                {
                    if (!all && child.GetUUID() != addition)
                        continue;
                    additions.push_back(child);
                }
                if (save && (ordinary || added))
                {
                    auto id = child.GetUUID();
                    auto target =
                        ordinary ?
                            Scene::PrefabEntityUUID(root.GetUUID(), "p" + std::to_string(uint64_t(id))) :
                            Scene::PrefabEntityUUID(remap.at(child.GetComponent<PrefabOwnedComponent>().Instance),
                                                    child.GetComponent<PrefabOwnedComponent>().NodeKey);
                    Require(!scene.GetEntityByUUID(target) && reserved.insert(target).second,
                            "An object already uses the prefab part ID");
                    remap.emplace(id, target);
                }
                self(self, child, ordinary || added);
            }
        };
        visit(visit, root, false);
        Require(all || !additions.empty(), "Choose an object added to this instance");
    }
    AssetID     product;
    std::string path;
    if (save)
    {
        Require(documents && documents->Imports && writes, "Open the project before saving a prefab");
        auto&                      imports = *documents->Imports;
        std::optional<std::string> previous;
        if (create)
        {
            path               = args.at("path").get<std::string>();
            const auto& config = imports.GetConfig();
            const auto prefix = config.AssetDirectory.lexically_relative(config.RootDirectory).generic_u8string() + "/";
            if (path.rfind(prefix, 0) == 0)
                path.erase(0, prefix.size());
        }
        else
        {
            const auto& link = destination.GetComponent<PrefabInstanceComponent>();
            for (const auto& source : imports.GetKnownSources())
                if (source.sourceAssetID == link.Prefab.GetSourceID())
                {
                    path             = source.Path.ToString();
                    previous         = Contents(imports.ResolveSourcePath(source.Path));
                    const auto registry = imports.GetRuntimeAssetRegistry();
                    const auto product  = registry->Find(link.Prefab, scene.GetAssetManager()->GetTarget());
                    Require(product &&
                                ComputeContentDigest(Checked(EncodePrefabProduct(*previous))) ==
                                    product->Location.ContentDigest &&
                                scene.GetAssetManager()->GetLoaded<AuthoredPrefabAsset>(link.Prefab) == link.Definition,
                            "The prefab changed on disk. Import it before applying changes");
                    break;
                }
            Require(previous.has_value(), "Missing prefab source");
        }
        AssetPath source(fs::u8path(path));
        Require(source.IsValid() && !fs::u8path(path).is_absolute(), "Choose a project asset path");
        if (create)
        {
            CheckNestedReferences(scene, root);
            if (args.value("replace", false))
                previous = Contents(imports.ResolveSourcePath(source));
        }
        const auto text = create ? Checked(EncodePrefabSource(scene, root)) :
                                   AppliedPrefabSource(scene, destination, selected, all, addition);
        product = PublishPrefab(scene, *writes, *documents, source, previous, text);
    }
    for (auto added : additions)
        scene.DestroyEntity(added);
    if (!remap.empty())
        WalkEntities(scene, [&](Entity entity, const std::string&) {
            VisitEntityReferences(entity, [&](uint64_t id) { return remap.count(id) ? remap.at(id) : id; });
        });
    if (create)
    {
        auto& link    = root.AddComponent<PrefabInstanceComponent>();
        link.Prefab   = product;
        link.Authored = true;
    }
    else
        root.PatchComponent<PrefabInstanceComponent>([&](auto& link) { link.Overrides = std::move(remaining); });
    scene.UpdatePrefabs();
    Require(root.GetComponent<PrefabInstanceComponent>().Expanded, "Could not expand the saved prefab");
    return {
        {"id", Id(root)}, {"asset", root.GetComponent<PrefabInstanceComponent>().Prefab.ToString()}, {"path", path}};
}
