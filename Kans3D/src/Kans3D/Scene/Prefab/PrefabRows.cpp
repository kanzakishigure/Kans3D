#include "kspch.h"
#include <set>
#include <yaml-cpp/yaml.h>
#include "AuthoredPrefab.h"
#include "Kans3D/Scene/Components/ComponentRegistry.h"
#include "PrefabReferences.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"

namespace Kans
{
    namespace
    {
        template<class T>
        void ApplyValue(Entity source, Entity target)
        {
            if constexpr (!std::is_same_v<T, IDComponent> && !std::is_same_v<T, NativeScriptComponent> &&
                          !std::is_same_v<T, PrefabInstanceComponent> && !std::is_same_v<T, PrefabOwnedComponent> &&
                          !std::is_same_v<T, PrefabAttachmentComponent> && !std::is_same_v<T, BoundsComponent>)
            {
                if (source.HasComponent<T>())
                {
                    if (target.HasComponent<T>())
                        target.SetComponent(source.GetComponent<T>());
                    else
                        target.AddComponent<T>(source.GetComponent<T>());
                }
                else if (target.HasComponent<T>())
                    target.RemoveComponent<T>();
            }
        }

        template<class... T>
        void ApplyValues(Entity source, Entity target, ComponentGroup<T...>)
        {
            if (source.HasComponent<MeshComponent>() && target.HasComponent<EditableMeshComponent>())
                target.RemoveComponent<EditableMeshComponent>();
            (ApplyValue<T>(source, target), ...);
        }
        using Path = std::vector<std::string>;

        // Script slots and material slots have stable keys. Other sequences are atomic.
        YAML::Node Fields(Entity entity)
        {
            auto row = SceneSerializer::SerializeRow(entity);
            for (const char* name : {"Parent", "Entity", "PrefabInstanceComponent", "PrefabParent"})
                row.remove(name);
            if (auto sprite = row["SpriteRendererComponent"])
            {
                if (!sprite["Material"])
                    sprite["Material"] = AssetID {}.ToString();
                if (!sprite["CastShadows"])
                    sprite["CastShadows"] = true;
                if (!sprite["ReceiveShadows"])
                    sprite["ReceiveShadows"] = true;
                if (!sprite["Billboard"])
                    sprite["Billboard"] = "Off";
                if (!sprite["BothSides"])
                    sprite["BothSides"] = sprite["CastShadows"].as<bool>(true) && !sprite["ShadowOnly"].as<bool>(false);
                if (!sprite["ShadowOnly"])
                    sprite["ShadowOnly"] = false;
                if (!sprite["ShadowFacesLight"])
                    sprite["ShadowFacesLight"] = false;
                if (!sprite["FixedNormal"])
                    sprite["FixedNormal"] = false;
                if (!sprite["Normal"])
                    sprite["Normal"] = YAML::Load("[0, 1, 0]");
                if (!sprite["DrawMode"])
                    sprite["DrawMode"] = "Simple";
                if (!sprite["Size"])
                    sprite["Size"] = YAML::Load("[1, 1]");
                if (!sprite["Repeat"])
                    sprite["Repeat"] = false;
            }
            if (auto script = row["ScriptComponent"])
            {
                YAML::Node slots(YAML::NodeType::Map);
                for (YAML::Node entry : script["Entries"])
                {
                    entry.remove("Assets");
                    slots[entry["InstanceID"].Scalar()] = entry;
                }
                script["Entries"] = slots;
            }
            for (const auto* name : {"MeshComponent", "EditableMeshComponent"})
                if (auto mesh = row[name]; mesh && mesh["Materials"])
                {
                    YAML::Node slots(YAML::NodeType::Map);
                    size_t     slot = 0;
                    for (const YAML::Node material : mesh["Materials"])
                        slots[std::to_string(slot++)] = material;
                    mesh["Materials"] = slots;
                }
            return row;
        }

        void Compare(const YAML::Node& base, const YAML::Node& current, Path& path, std::vector<PrefabField>& changes)
        {
            if (base && current && base.IsMap() && current.IsMap())
            {
                for (const auto& pair : base)
                {
                    path.push_back(pair.first.Scalar());
                    Compare(pair.second, current[path.back()], path, changes);
                    path.pop_back();
                }
                for (const auto& pair : current)
                    if (!base[pair.first.Scalar()])
                    {
                        path.push_back(pair.first.Scalar());
                        changes.push_back({path, YAML::Dump(pair.second), true});
                        path.pop_back();
                    }
            }
            else if (!current)
                changes.push_back({path, {}, false});
            else if (base.IsScalar() && current.IsScalar() ? base.Scalar() != current.Scalar() :
                                                             YAML::Dump(base) != YAML::Dump(current))
                changes.push_back({path, YAML::Dump(current), false});
        }

        bool WriteField(YAML::Node row, const PrefabField& field, const std::vector<PrefabField>& edits)
        {
            for (size_t i = 0; i + 1 < field.Path.size(); ++i)
            {
                if (!row.IsMap() || !std::as_const(row)[field.Path[i]])
                    return false;
                row.reset(row[field.Path[i]]);
            }
            const auto& key = field.Path.back();
            if (!row.IsMap() || (!field.Added && !std::as_const(row)[key]))
                return false;
            // The imported matrix describes the original transform only.
            if (field.Path.size() == 2 && field.Path.front() == "TransformComponent" &&
                (key == "Position" || key == "Rotation" || key == "Scale") &&
                std::none_of(edits.begin(), edits.end(), [](const PrefabField& edit) {
                    return edit.Path.size() == 2 && edit.Path.front() == "TransformComponent" &&
                           edit.Path.back() == "Matrix";
                }))
                row.remove("Matrix");
            if (field.Value.empty())
                row.remove(key);
            else
                row[key] = YAML::Load(field.Value);
            return true;
        }

        void ApplyPlugins(const YAML::Node& row, Entity target)
        {
            const YAML::Node plugins = row["PluginComponents"];
            size_t           applied = 0;
            for (const auto& entry : ComponentRegistry::Runtime().Entries())
                if (entry.Deserialize)
                {
                    if (!entry.SceneKey.empty() && row[entry.SceneKey])
                        entry.Deserialize(target, YAML::Dump(row[entry.SceneKey]));
                    else if (entry.SceneKey.empty() && plugins && plugins[entry.Name])
                    {
                        entry.Deserialize(target, plugins[entry.Name].as<std::string>());
                        ++applied;
                    }
                    else if (entry.Has(target))
                        entry.Remove(target);
                }
            if (plugins && applied != plugins.size())
                throw std::runtime_error("A plugin required by " + target.GetComponent<TagComponent>().Tag +
                                         " is unavailable");
        }

        void DecodeFields(YAML::Node row, Entity target)
        {
            if (auto scripts = row["ScriptComponent"])
            {
                YAML::Node entries(YAML::NodeType::Sequence);
                for (const auto& slot : scripts["Entries"])
                    entries.push_back(slot.second);
                scripts["Entries"] = entries;
            }
            for (const auto* name : {"MeshComponent", "EditableMeshComponent"})
                if (auto mesh = row[name]; mesh && mesh["Materials"])
                {
                    YAML::Node list(YAML::NodeType::Sequence);
                    for (const auto& slot : mesh["Materials"])
                    {
                        const auto index = slot.first.as<uint32_t>();
                        if (index >= 65536)
                            throw std::runtime_error("Invalid prefab material slot");
                        while (list.size() <= index)
                            list.push_back(AssetID {}.ToString());
                        list[index] = slot.second;
                    }
                    mesh["Materials"] = list;
                }
            YAML::Node doc;
            row["Entity"]      = 1;
            doc["Scene"]       = "Prefab";
            doc["Version"]     = 1;
            doc["PostProcess"] = YAML::Node(YAML::NodeType::Map);
            doc["Entities"].push_back(row);
            auto decoded = SceneSerializer::DeserializeNodeChecked(doc, true);
            if (auto error = std::get_if<AssetError>(&decoded))
                throw std::runtime_error(error->Message);
            auto candidate = std::get<Ref<Scene>>(decoded);
            ApplyValues(candidate->GetEntityByUUID(1), target, AllComponents {});
            ApplyPlugins(row, target);
        }

        void ResolveReferences(const AuthoredPrefabData& data, Entity target, UUID owner, bool enclosing)
        {
            VisitEntityReferences(target, [&](uint64_t local) -> uint64_t {
                if (!local || local == data.Root)
                    return local ? uint64_t(owner) : 0;
                if (auto alias = data.Targets.find(local); alias != data.Targets.end())
                {
                    UUID current = owner;
                    for (const auto& key : alias->second)
                        current = Scene::PrefabEntityUUID(current, key);
                    return current;
                }
                if (!data.Defaults->GetEntityByUUID(local))
                {
                    // Enclosing edits share the row with already resolved inner references.
                    if (enclosing)
                        return local;
                    throw std::runtime_error(target.GetComponent<TagComponent>().Tag + " refers outside the prefab");
                }
                return Scene::PrefabEntityUUID(owner, "p" + std::to_string(local));
            });
        }

        // Each enclosing placement stores changes relative to the layer inside it.
        // Walk from the closest placement towards the scene, keeping the numbered path.
        bool ApplyEnclosingFields(Scene& scene, Entity root, const std::string& key, Entity target)
        {
            std::vector<std::string> path {key};
            while (root.HasComponent<PrefabOwnedComponent>())
            {
                const auto& owned = root.GetComponent<PrefabOwnedComponent>();
                auto        outer = scene.GetEntityByUUID(owned.Instance);
                if (!outer || !outer.HasComponent<PrefabInstanceComponent>())
                    break;
                const auto& parent = outer.GetComponent<PrefabInstanceComponent>();
                if (parent.Definition)
                {
                    const auto& data      = parent.Definition->GetData();
                    auto        placement = data.Defaults->GetEntityByUUID(data.Order.at(owned.Order + 1));
                    const auto* changes   = &placement.GetComponent<PrefabInstanceComponent>().Overrides;
                    for (auto it = path.rbegin(); it != path.rend(); ++it)
                    {
                        auto found = changes->find(*it);
                        if (found == changes->end())
                            break;
                        if (it + 1 == path.rend() && found->second.Removed)
                            return true;
                        if (target && it + 1 == path.rend() && !found->second.Fields.empty())
                        {
                            auto values = Fields(target);
                            for (const auto& edit : found->second.Fields)
                                WriteField(values, edit, found->second.Fields);
                            DecodeFields(values, target);
                            ResolveReferences(data, target, outer.GetUUID(), true);
                        }
                        changes = &found->second.Nested;
                    }
                }
                path.push_back(owned.NodeKey);
                root = outer;
            }
            return false;
        }

        void SetDefaults(const AuthoredPrefabData& data, size_t index, Entity target, UUID owner)
        {
            auto source = data.Defaults->GetEntityByUUID(data.Order[index]);
            ApplyValues(source, target, AllComponents {});
            if (index)
            {
                if (source.HasComponent<PrefabAttachmentComponent>())
                {
                    if (!target.HasComponent<PrefabAttachmentComponent>())
                        target.AddComponent<PrefabAttachmentComponent>();
                    target.GetComponent<PrefabAttachmentComponent>() = source.GetComponent<PrefabAttachmentComponent>();
                }
                else if (target.HasComponent<PrefabAttachmentComponent>())
                    target.RemoveComponent<PrefabAttachmentComponent>();
            }
            const YAML::Node row = (*data.Document)["Entities"][index];
            ApplyPlugins(row, target);
            ResolveReferences(data, target, owner, false);
        }
    } // namespace

    bool InheritedPrefabRemoval(Scene& scene, Entity root, const std::string& key)
    {
        return ApplyEnclosingFields(scene, root, key, {});
    }

    // The clipboard carries both live components and sparse changes. Read the
    // changed leaves back after the component codecs have remapped references.
    void RefreshPrefabFieldValues(const Scene&                               scene,
                                  UUID                                       owner,
                                  std::map<std::string, PrefabNodeOverride>& overrides,
                                  const std::function<uint64_t(uint64_t)>&   remap)
    {
        for (auto& [key, change] : overrides)
        {
            const auto id = key == "@" ? owner : Scene::PrefabEntityUUID(owner, key);
            if (auto part = scene.GetEntityByUUID(id); part && !change.Fields.empty())
            {
                auto row = Fields(part);
                if (remap)
                {
                    // Decode a copy so component codecs can translate references without changing the live part.
                    Scene scratch;
                    auto  copy = scratch.CreateEntity("Part");
                    DecodeFields(row, copy);
                    VisitEntityReferences(copy, remap);
                    row.reset(Fields(copy));
                }
                for (auto& field : change.Fields)
                {
                    if (field.Value.empty())
                        continue;
                    YAML::Node value = row;
                    for (const auto& name : field.Path)
                    {
                        if (!value.IsMap() || !std::as_const(value)[name])
                        {
                            value.reset();
                            break;
                        }
                        value.reset(std::as_const(value)[name]);
                    }
                    if (value && !value.IsNull())
                        field.Value = YAML::Dump(value);
                }
            }
            RefreshPrefabFieldValues(scene, id, change.Nested, remap);
        }
    }

    struct PrefabRows
    {
        YAML::Node               Base;
        std::vector<PrefabField> Lost;
        std::set<std::string>    MissingObjects;
    };

    std::string PrefabFieldBase(const PrefabNodeState& state, const PrefabField& field, bool& lost)
    {
        if (!state.Rows)
            return {};
        const auto& rows = *state.Rows;
        lost             = std::find(rows.Lost.begin(), rows.Lost.end(), field) != rows.Lost.end();
        YAML::Node value = rows.Base;
        for (const auto& name : field.Path)
        {
            const YAML::Node child = std::as_const(value)[name];
            if (!child)
                return {};
            value.reset(child);
        }
        return YAML::Dump(value);
    }

    void Scene::CapturePrefabRow(Entity root, Entity part, const std::string& key)
    {
        auto& instance = root.GetComponent<PrefabInstanceComponent>();
        auto  found    = instance.Nodes.find(key);
        if (found == instance.Nodes.end())
            return;
        auto& state = found->second;
        if (!state.Rows || !state.Rows->Base.IsMap())
        {
            auto       scratch = CreateRef<Scene>("Prefab defaults");
            auto       source  = scratch->CreateEntity("Part");
            const auto index   = root == part ? size_t(0) : part.GetComponent<PrefabOwnedComponent>().Order + 1;
            SetDefaults(instance.Definition->GetData(), index, source, root.GetUUID());
            ApplyEnclosingFields(*this, root, key, source);
            state.Rows = std::make_shared<PrefabRows>(PrefabRows {Fields(source), {}});
        }
        auto        current = Fields(part);
        const auto& base    = state.Rows->Base;
        if (root == part)
        {
            for (auto name : {"Position", "Rotation"})
                current["TransformComponent"][name] = YAML::Clone(base["TransformComponent"][name]);
            current["TransformComponent"].remove("Matrix");
        }
        const auto& transform = part.GetComponent<TransformComponent>();
        if (root == part || !transform.ImportedMatrix || transform.GetTransform() != *transform.ImportedMatrix)
            if (const auto matrix = base["TransformComponent"]["Matrix"])
                current["TransformComponent"]["Matrix"] = YAML::Clone(matrix);
        if (root != part && part.HasComponent<PrefabInstanceComponent>() &&
            part.GetComponent<PrefabInstanceComponent>().Authored)
        {
            // Position and rotation belong to this placement. The inner root owns the rest.
            auto placement = YAML::Clone(base);
            for (const auto* name : {"Position", "Rotation"})
                placement["TransformComponent"][name] = current["TransformComponent"][name];
            current.reset(placement);
        }
        Path  path;
        auto& change  = instance.Overrides[key];
        change.Fields = state.Rows->Lost;
        Compare(base, current, path, change.Fields);
        if (change.Empty())
        {
            instance.Overrides.erase(key);
            instance.AppliedOverrides.erase(key);
        }
        else
            instance.AppliedOverrides[key] = change;
        PublishNestedOverrides(root);
    }

    bool Scene::ApplyPrefabRows(Entity root)
    {
        auto&                                  instance = root.GetComponent<PrefabInstanceComponent>();
        const auto&                            data     = instance.Definition->GetData();
        const auto&                            nodes    = data.Hierarchy->GetEntities();
        std::map<std::string, PrefabNodeState> states;
        const auto                             placement = root.GetComponent<TransformComponent>();
        try
        {
            for (size_t index = 0; index < data.Order.size(); ++index)
            {
                const std::string key    = index ? nodes[index - 1].Key : "@";
                auto              target = index ? GetEntityByUUID(PrefabEntityUUID(root.GetUUID(), key)) : root;
                if (!target || (index && (!target.HasComponent<PrefabOwnedComponent>() ||
                                          target.GetComponent<PrefabOwnedComponent>().Instance != root.GetUUID())))
                    continue;
                SetDefaults(data, index, target, root.GetUUID());
                if (root.HasComponent<PrefabOwnedComponent>())
                    ApplyEnclosingFields(*this, root, key, target);
                auto& state         = states[key];
                state.BaseTransform = target.GetComponent<TransformComponent>();
                if (target.HasComponent<MeshComponent>())
                    state.BaseMesh = target.GetComponent<MeshComponent>();
                if (auto saved = instance.Overrides.find(key);
                    saved != instance.Overrides.end() && !saved->second.Fields.empty())
                {
                    auto rows   = std::make_shared<PrefabRows>();
                    rows->Base  = Fields(target);
                    auto edited = YAML::Clone(rows->Base);
                    for (const auto& field : saved->second.Fields)
                        if (!WriteField(edited, field, saved->second.Fields))
                        {
                            rows->Lost.push_back(field);
                            const auto  previous = instance.Nodes.find(key);
                            const auto* prior =
                                previous == instance.Nodes.end() ? nullptr : previous->second.Rows.get();
                            if (Log::GetCoreLogger() &&
                                (!prior ||
                                 std::find(prior->Lost.begin(), prior->Lost.end(), field) == prior->Lost.end()))
                                CORE_WARN("Prefab {} has no field {} on {}. Its change is kept.",
                                          data.Name,
                                          field.Path.back(),
                                          key);
                        }
                    DecodeFields(edited, target);
                    state.Rows = std::move(rows);
                }
                if (!index)
                    target.PatchComponent<TransformComponent>([&](auto& value) {
                        value.Position = placement.Position;
                        value.Rotation = placement.Rotation;
                        // Reparenting can leave shear that the placement's TRS cannot reproduce.
                        if (placement.ImportedMatrix && placement.Scale == value.Scale)
                        {
                            value.ImportedMatrix   = placement.ImportedMatrix;
                            value.ImportedPosition = placement.ImportedPosition;
                            value.ImportedRotation = placement.ImportedRotation;
                            value.ImportedScale    = placement.ImportedScale;
                        }
                    });
                state.AppliedTransform = target.GetComponent<TransformComponent>();
                if (target.HasComponent<MeshComponent>())
                    state.AppliedMesh = target.GetComponent<MeshComponent>();
            }
            std::shared_ptr<PrefabRows> missing;
            for (const auto& [key, edit] : instance.Overrides)
            {
                if (states.count(key) || edit.Removed)
                    continue;
                const auto old = instance.Nodes.find("@");
                if (Log::GetCoreLogger() &&
                    (old == instance.Nodes.end() || !old->second.Rows || !old->second.Rows->MissingObjects.count(key)))
                    CORE_WARN("Prefab {} has no object {}. Its changes are kept.", data.Name, key);
                auto& rootRows = states.at("@").Rows;
                if (!missing)
                {
                    missing  = rootRows ? std::make_shared<PrefabRows>(*rootRows) : std::make_shared<PrefabRows>();
                    rootRows = missing;
                }
                missing->MissingObjects.insert(key);
            }
            instance.Nodes = std::move(states);
            return true;
        }
        catch (const std::exception& error)
        {
            m_PrefabLoadErrors.insert_or_assign(entt::entity(root),
                                                AssetError {AssetErrorCode::InvalidData, error.what()});
            return false;
        }
    }
} // namespace Kans
