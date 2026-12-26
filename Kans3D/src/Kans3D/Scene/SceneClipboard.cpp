#include "kspch.h"
#include "SceneClipboard.h"
#include "Kans3D/Script/ScriptReferences.h"
#include <algorithm>
#include <functional>
#include <set>
#include <yaml-cpp/yaml.h>
#include "SceneSerializer.h"
#include "ComponentRegistry.h"
#include "PrefabReferences.h"
#include "SceneAssetReferences.h"

namespace Kans
{
    // Keep creation, hierarchy edits and component notifications on Scene's normal
    // paths. Suppress prefab override capture only while installing a new forest.
    struct SceneClipboardAccess
    {
        static bool Owns(Scene& scene, Entity entity)
        {
            return entity && entity.m_Scene == &scene && scene.m_Registry.valid(entity.m_EntityHandle);
        }
        template<typename T>
        static void CloneComponent(Entity source, Entity target)
        {
            if constexpr (!std::is_same_v<T, IDComponent> && !std::is_same_v<T, BoundsComponent> &&
                          !std::is_same_v<T, NativeScriptComponent>)
                if (source.HasComponent<T>())
                {
                    if (target.HasComponent<T>())
                        target.SetComponent<T>(source.GetComponent<T>());
                    else
                        target.AddComponent<T>(source.GetComponent<T>());
                    if constexpr (std::is_same_v<T, AnimatorComponent>)
                        target.GetComponent<T>().JointEntities = source.GetComponent<T>().JointEntities;
                }
        }
        template<typename... T>
        static void Clone(Entity source, Entity target, ComponentGroup<T...>)
        {
            (CloneComponent<T>(source, target), ...);
            for (const auto& entry : ComponentRegistry::Runtime().Entries())
                if (entry.Serialize && entry.Has(source))
                    entry.Deserialize(target, entry.Serialize(source));
        }
        static void FinishCopy(Scene& scratch, Scene& source, const std::vector<Entity>& ordered)
        {
            scratch.m_ReconcilingPrefab = true;
            for (auto original : ordered)
            {
                auto copy   = scratch.GetEntityByUUID(original.GetUUID());
                auto parent = source.GetParent(original);
                scratch.SetParent(copy, parent ? scratch.GetEntityByUUID(parent.GetUUID()) : Entity {}, {}, false);
                if (copy.HasComponent<PrefabOwnedComponent>())
                    scratch.m_CapturePrefabNodes.insert(copy);
            }
            scratch.m_ReconcilingPrefab = false;
            scratch.CapturePrefabOverrides();
            for (auto original : ordered)
            {
                auto copy = scratch.GetEntityByUUID(original.GetUUID());
                if (copy && copy.HasComponent<PrefabInstanceComponent>())
                    scratch.ExpandPrefab(copy);
            }
        }
        static std::vector<Entity>
        Insert(Scene& destination, Scene& source, const std::vector<Entity>& ordered, Entity parent)
        {
            const bool previous             = destination.m_ReconcilingPrefab;
            destination.m_ReconcilingPrefab = true;
            std::vector<Entity> created, roots;
            try
            {
                ScriptSlotMap slots;
                auto assign = [&](UUID owner, ScriptEntry& entry) {
                    auto& slot = slots[{owner, entry.InstanceID}];
                    if (!slot)
                        slot = UUID();
                    entry.InstanceID = slot;
                };
                auto assignOverrides = [&](auto&& self, UUID owner, auto& overrides) -> void {
                    for (auto& [key, change] : overrides)
                    {
                        const auto part = Scene::PrefabEntityUUID(owner, key);
                        if (change.Scripts)
                            for (auto& entry : change.Scripts->Entries)
                                if (!entry.Patch)
                                    assign(part, entry);
                        self(self, part, change.Nested);
                    }
                };
                created.reserve(ordered.size());
                for (auto entity : ordered)
                {
                    auto copy = destination.CreateEntityWithID(entity.GetUUID(), "", false);
                    created.push_back(copy);
                    // Reset the decoded scratch copy before AddComponent issues the destination serial.
                    if (entity.HasComponent<PrefabInstanceComponent>())
                        entity.GetComponent<PrefabInstanceComponent>().SubmissionOrder = 0;
                    Clone(entity, copy, AllComponents {});
                    if (copy.HasComponent<PrefabInstanceComponent>())
                        assignOverrides(assignOverrides, copy.GetUUID(), copy.GetComponent<PrefabInstanceComponent>().Overrides);
                    if (copy.HasComponent<ScriptComponent>() && !copy.HasComponent<PrefabOwnedComponent>())
                        for (auto& entry : copy.GetComponent<ScriptComponent>().Entries)
                            assign(copy.GetUUID(), entry);
                }
                for (auto entity : ordered)
                {
                    auto copy  = destination.GetEntityByUUID(entity.GetUUID());
                    if (copy.HasComponent<ScriptComponent>())
                    {
                        auto& scripts = copy.GetComponent<ScriptComponent>();
                        if (copy.HasComponent<PrefabOwnedComponent>())
                            for (auto& entry : scripts.Entries)
                                if (auto found = slots.find({copy.GetUUID(), entry.InstanceID}); found != slots.end())
                                    entry.InstanceID = found->second;
                        RemapScriptSlots(scripts, slots);
                    }
                    if (copy.HasComponent<PrefabInstanceComponent>())
                    {
                        auto fix = [&](auto&& self, auto& overrides) -> void {
                            for (auto& [key, change] : overrides)
                            {
                                if (change.Scripts)
                                    RemapScriptSlots(*change.Scripts, slots);
                                self(self, change.Nested);
                            }
                        };
                        fix(fix, copy.GetComponent<PrefabInstanceComponent>().Overrides);
                    }
                    auto owner = source.GetParent(entity);
                    destination.SetParent(
                        copy, owner ? destination.GetEntityByUUID(owner.GetUUID()) : parent, {}, false);
                    if (!owner)
                        roots.push_back(copy);
                }
                destination.m_ReconcilingPrefab = previous;
                if (parent && parent.HasComponent<PrefabOwnedComponent>())
                    for (auto root : roots)
                    {
                        if (!root.HasComponent<PrefabAttachmentComponent>())
                            root.AddComponent<PrefabAttachmentComponent>();
                        root.GetComponent<PrefabAttachmentComponent>() = destination.PrefabAttachment(parent);
                    }
                return roots;
            }
            catch (...)
            {
                destination.m_ReconcilingPrefab = true;
                for (auto it = created.rbegin(); it != created.rend(); ++it)
                    if (Owns(destination, *it))
                        destination.DestroyEntity(*it);
                destination.m_ReconcilingPrefab = previous;
                throw;
            }
        }
    };
} // namespace Kans

namespace Kans::SceneClipboard
{
    namespace
    {
        constexpr std::string_view Header   = "KansClipboard: 1\n";
        constexpr size_t           MaxBytes = 64ull * 1024 * 1024;
        void                       Require(bool value, const char* message)
        {
            if (!value)
                throw std::runtime_error(message);
        }
        std::vector<Entity> Ordered(Scene& scene)
        {
            std::vector<Entity> result;
            auto                visit = [&](auto&& self, Entity entity) -> void {
                result.push_back(entity);
                for (auto child : scene.GetChildren(entity))
                    self(self, child);
            };
            for (auto root : scene.GetRootEntities())
                visit(visit, root);
            return result;
        }
    } // namespace

    bool IsClipboardText(std::string_view text)
    {
        return text.size() <= MaxBytes && text.substr(0, Header.size()) == Header;
    }

    std::string Copy(Scene& scene, const std::vector<Entity>& entities)
    {
        std::set<UUID> selected, included;
        for (auto entity : entities)
            if (SceneClipboardAccess::Owns(scene, entity))
                selected.insert(entity.GetUUID());
        std::vector<Entity> ordered;
        auto visit = [&](auto&& self, Entity entity, unsigned depth) -> void {
            if (!included.insert(entity.GetUUID()).second)
                return;
            Require(depth <= 256, "The selection is more than 256 levels deep.");
            Require(ordered.size() < 65536, "Select at most 65,536 entities.");
            Require(!entity.HasComponent<NativeScriptComponent>(), "Native scripts cannot be copied.");
            ordered.push_back(entity);
            for (auto child : scene.GetChildren(entity))
                self(self, child, depth + 1);
        };
        for (auto entity : entities)
        {
            if (!SceneClipboardAccess::Owns(scene, entity))
                continue;
            bool covered = false;
            for (auto ancestor = scene.GetParent(entity); ancestor; ancestor = scene.GetParent(ancestor))
                covered |= selected.count(ancestor.GetUUID()) != 0;
            if (!covered)
                visit(visit, entity, 0);
        }

        // Capture pending prefab edits on a private copy; Copy must not flush or
        // reconcile the source scene (including its render-world dirty queues).
        Scene scratch(scene.GetName());
        // Insert only links within the forest; selected roots lose their old parent.
        for (auto entity : ordered)
        {
            auto copy = scratch.CreateEntityWithID(entity.GetUUID(), "", false);
            SceneClipboardAccess::Clone(entity, copy, AllComponents {});
            if (copy.HasComponent<PrefabOwnedComponent>() &&
                !included.count(copy.GetComponent<PrefabOwnedComponent>().Instance))
                copy.RemoveComponent<PrefabOwnedComponent>();
            if (copy.HasComponent<PrefabAttachmentComponent>())
            {
                // An absent instance can leave an attached child under a copied ancestor.
                // Only discard the part of its owner chain above the copied forest.
                auto& link      = copy.GetComponent<PrefabAttachmentComponent>();
                auto& ancestors = link.Ancestors;
                ancestors.erase(ancestors.begin(),
                                std::find_if(ancestors.begin(), ancestors.end(), [&](UUID id) { return included.count(id); }));
                if (ancestors.empty() && !included.count(link.Instance))
                    copy.RemoveComponent<PrefabAttachmentComponent>();
            }
        }
        SceneClipboardAccess::FinishCopy(scratch, scene, ordered);
        YAML::Emitter out;
        out.SetFloatPrecision(std::numeric_limits<float>::max_digits10);
        out.SetDoublePrecision(std::numeric_limits<double>::max_digits10);
        out << YAML::BeginMap << YAML::Key << "KansClipboard" << YAML::Value << 1 << YAML::Key << "Scene" << YAML::Value
            << scene.GetName() << YAML::Key << "Entities" << YAML::Value << YAML::BeginSeq;
        SceneSerializer serializer(nullptr);
        for (auto entity : Ordered(scratch))
            serializer.SerializeEntity(out, entity, true);
        out << YAML::EndSeq;
        // The receiving scene may have no model loaded. Carry only the owner
        // and key for parts hidden by a removal, in parent-before-child order.
        bool hidden = false;
        for (auto entity : ordered)
            if (entity.HasComponent<PrefabInstanceComponent>() &&
                (!entity.HasComponent<PrefabOwnedComponent>() ||
                 !included.count(entity.GetComponent<PrefabOwnedComponent>().Instance)))
                VisitPrefabPartKeys(scene, entity, [&](UUID owner, const std::string& key) {
                    if (included.count(Scene::PrefabEntityUUID(owner, key)))
                        return;
                    if (!hidden)
                        out << YAML::Key << "HiddenParts" << YAML::Value << YAML::BeginSeq;
                    hidden = true;
                    out << YAML::Flow << YAML::BeginSeq << uint64_t(owner) << key << YAML::EndSeq;
                });
        if (hidden)
            out << YAML::EndSeq;
        out << YAML::EndMap;
        Require(out.good(), "Could not encode the selection.");
        Require(out.size() < MaxBytes, "The selection exceeds the 64 MiB clipboard limit.");
        return std::string(out.c_str()) + '\n';
    }

    std::variant<std::vector<Entity>, AssetError> Paste(Scene& scene, std::string_view text, Entity parent)
    {
        try
        {
            Require(!parent || SceneClipboardAccess::Owns(scene, parent), "Invalid clipboard destination parent");
            Require(!text.empty() && text.size() <= MaxBytes && text.find('\0') == std::string_view::npos,
                    "Invalid clipboard text");
            // Read the version before enforcing the supported header so version
            // errors identify the supplied version, including future versions.
            Require(text.substr(0, 15) == "KansClipboard: ", "Not Kans entity clipboard text");
            const auto documents = YAML::LoadAll(std::string(text));
            Require(documents.size() == 1, "Clipboard requires one YAML document");
            auto root = documents.front();
            ValidateSceneGraph(root);
            Require(root.IsMap() && root["KansClipboard"] && root["KansClipboard"].IsScalar(),
                    "Missing clipboard version");
            const auto version = root["KansClipboard"].as<std::string>();
            if (version != "1")
                return AssetError {AssetErrorCode::UnsupportedVersion,
                                   "Unsupported Kans clipboard version: " + version.substr(0, 2048)};
            Require(IsClipboardText(text), "Invalid clipboard header");
            const YAML::Node hidden = std::as_const(root)["HiddenParts"];
            Require(root.size() == (hidden ? 4u : 3u) && root["Scene"] && root["Entities"], "Invalid clipboard fields");
            Require(!hidden || hidden.IsSequence(), "Invalid hidden prefab parts");
            auto nodes = root["Entities"];
            Require(nodes.IsSequence() && nodes.size() <= 65536, "Invalid clipboard entities");
            std::map<uint64_t, YAML::Node> byID;
            for (auto node : nodes)
            {
                Require(node.IsMap() && node["Entity"], "Invalid clipboard entity");
                const auto id = node["Entity"].as<uint64_t>();
                Require(id && byID.emplace(id, node).second, "Duplicate/zero clipboard identity");
            }
            // Validate ownership/hierarchy before component construction calls any
            // world-transform helpers. This also bounds recursive Scene traversal.
            for (const auto& [id, node] : byID)
            {
                std::set<uint64_t> ancestors;
                auto               current = id;
                while (byID.at(current)["Parent"])
                {
                    current = byID.at(current)["Parent"].as<uint64_t>();
                    Require(byID.count(current) && current != id && ancestors.insert(current).second &&
                                ancestors.size() <= 256,
                            "Invalid clipboard hierarchy");
                }
                if (const auto owned = node["PrefabOwnedComponent"])
                    Require(ancestors.count(owned["Instance"].as<uint64_t>()), "Invalid prefab owner hierarchy");
            }
            std::map<uint64_t, uint64_t> remap;
            std::set<uint64_t>           reserved;
            for (const auto& [id, node] : byID)
                reserved.insert(id);
            // Parts retain the deterministic instance/key identity used by prefab
            // reconciliation. Retry the forest's new IDs on a hash collision.
            bool allocated = false;
            for (unsigned attempt = 0; attempt < 32 && !allocated; ++attempt)
            {
                remap.clear();
                auto                              used = reserved;
                std::set<uint64_t>                visiting;
                std::function<uint64_t(uint64_t)> allocate = [&](uint64_t id) -> uint64_t {
                    if (remap.count(id))
                        return remap.at(id);
                    Require(visiting.insert(id).second, "Cyclic prefab ownership");
                    const auto node = byID.at(id);
                    uint64_t   value;
                    if (const auto owned = node["PrefabOwnedComponent"])
                    {
                        const auto owner = owned["Instance"].as<uint64_t>();
                        Require(byID.count(owner) && byID.at(owner)["PrefabInstanceComponent"],
                                "Missing clipboard prefab instance");
                        const auto instance = allocate(owner);
                        if (!instance)
                            return 0;
                        value = Scene::PrefabEntityUUID(UUID(instance), owned["Node"].as<std::string>());
                    }
                    else
                        do
                        {
                            value = UUID();
                        } while (!value || used.count(value) || scene.GetEntityByUUID(UUID(value)));
                    visiting.erase(id);
                    if (used.count(value) || scene.GetEntityByUUID(UUID(value)))
                        return 0;
                    used.insert(value);
                    remap[id] = value;
                    return value;
                };
                allocated = true;
                for (const auto& [id, node] : byID)
                    if (!allocate(id))
                    {
                        allocated = false;
                        break;
                    }
                if (!allocated)
                    continue;

                // Removed parts have no entity row. Reserve their future IDs before
                // resolving references, including script slots and parked children.
                auto reservePart = [&](UUID original, UUID copy) {
                    const auto [entry, added] = remap.emplace(original, copy);
                    if (!added)
                        Require(entry->second == uint64_t(copy), "Conflicting prefab identities in the clipboard.");
                    else if (!used.insert(copy).second || scene.GetEntityByUUID(copy))
                        allocated = false;
                };
                auto overrides = [&](auto&& self, const YAML::Node& list, UUID original, UUID copy, unsigned depth) -> void {
                    Require(depth <= 64 && list.IsSequence() && list.size() <= 65536, "Invalid prefab overrides");
                    for (const YAML::Node change : list)
                    {
                        const auto key    = change["Node"].as<std::string>();
                        const auto source = Scene::PrefabEntityUUID(original, key);
                        const auto target = Scene::PrefabEntityUUID(copy, key);
                        reservePart(source, target);
                        if (const YAML::Node nested = change["Nested"])
                            self(self, nested, source, target, depth + 1);
                    }
                };
                for (const auto& [id, node] : byID)
                    if (const YAML::Node prefab = node["PrefabInstanceComponent"])
                    {
                        const UUID copy = remap.at(id);
                        if (const YAML::Node list = prefab["Overrides"])
                            overrides(overrides, list, id, copy, 0);
                    }
                if (hidden)
                    for (const YAML::Node part : hidden)
                    {
                        Require(part.IsSequence() && part.size() == 2, "Invalid hidden prefab part");
                        const auto owner = part[0].as<uint64_t>();
                        const auto key = part[1].as<std::string>();
                        Require(remap.count(owner) && !key.empty() && key.size() <= 4096,
                                "Invalid hidden prefab part owner or key");
                        reservePart(Scene::PrefabEntityUUID(owner, key), Scene::PrefabEntityUUID(remap.at(owner), key));
                    }
                for (const auto& [id, node] : byID)
                    if (const YAML::Node link = node["PrefabParent"])
                    {
                        const auto owner = link["Instance"].as<uint64_t>();
                        Require(remap.count(owner), "Load the parent prefab before pasting this child.");
                        for (const YAML::Node ancestor : link["Ancestors"])
                            Require(remap.count(ancestor.as<uint64_t>()), "Load the parent prefab before pasting this child.");
                        const auto key = link["Node"].as<std::string>();
                        reservePart(Scene::PrefabEntityUUID(owner, key), Scene::PrefabEntityUUID(remap.at(owner), key));
                    }
            }
            Require(allocated, "Could not allocate clipboard identities");
            auto reference = [&](YAML::Node value) {
                // Optional references (e.g. an IK constraint without a pole) are simply absent.
                if (!value || !value.IsScalar())
                    return;
                const auto id = value.as<uint64_t>();
                value         = remap.count(id) ? remap.at(id) : (scene.GetEntityByUUID(UUID(id)) ? id : 0);
            };
            auto remapComponents = [&](auto&& self, const YAML::Node& node) -> void {
                if (auto camera = node["CameraComponent"])
                    if (auto post = camera["PostProcessOverride"])
                        if (auto dof = post["DepthOfField"])
                            reference(dof["FocusTarget"]);
                auto jointReferences = [&](YAML::Node joint) {
                    if (joint)
                    {
                        reference(joint["BodyA"]);
                        reference(joint["BodyB"]);
                    }
                };
                auto springReferences = [&](YAML::Node spring) {
                    if (!spring)
                        return;
                    reference(spring["Center"]);
                    for (auto id : spring["ColliderGroups"])
                        reference(id);
                    // Cloth shares center/groups, but has no chain field. Const lookup must not add it to YAML.
                    for (auto chain : std::as_const(spring)["Chains"])
                    {
                        reference(chain["RootBone"]);
                        reference(chain["EndBone"]);
                        for (auto id : chain["ExcludedBones"])
                            reference(id);
                    }
                };
                auto aimReferences = [&](YAML::Node aim) {
                    if (!aim)
                        return;
                    reference(aim["UpObject"]);
                    for (auto source : aim["Sources"])
                        reference(source["Entity"]);
                };
                auto deformerReferences = [&](const YAML::Node& settings) {
                    if (settings)
                        for (auto d : settings["Stack"])
                            if (d["Entity"])
                                reference(d["Entity"]);
                };
                if (node["MeshComponent"])
                    deformerReferences(node["MeshComponent"]["Deformation"]);
                springReferences(node["SpringBoneComponent"]);
                springReferences(node["ClothComponent"]);
                auto vehicleReferences = [&](YAML::Node vehicle) {
                    if (vehicle)
                        for (auto wheel : vehicle["Wheels"])
                            reference(wheel["Visual"]);
                };
                vehicleReferences(node["VehicleComponent"]);
                jointReferences(node["JointComponent"]);
                deformerReferences(node["Deformation"]);
                if (auto prefab = node["PrefabInstanceComponent"])
                    for (const auto& change : prefab["Overrides"])
                        self(self, change);
                if (auto components = node["Components"])
                    self(self, components);
                if (auto nested = node["Nested"])
                    for (const auto& change : nested)
                        self(self, change);
                if (auto drivers = node["MaterialParameterDriversComponent"])
                    for (auto binding : drivers["Bindings"])
                        reference(binding["SourceEntity"]);
                if (auto anchor = node["SurfaceAnchorComponent"])
                    reference(anchor["Mesh"]);
                aimReferences(node["MultiParentConstraintComponent"]);
                if (auto aim = node["AimConstraintComponent"])
                {
                    reference(aim["UpObject"]);
                    for (auto source : aim["Sources"])
                        reference(source["Entity"]);
                }
                auto ikReferences = [&](YAML::Node ik) {
                    if (!ik)
                        return;
                    for (auto constraint : ik["Constraints"])
                    {
                        const auto type = constraint["Type"].as<std::string>();
                        if (type == "TwoBone" || type == "LookAt")
                            reference(constraint["Data"]["target"]["entity"]);
                        if (type == "FullBody")
                            for (auto effector : constraint["Data"]["Effectors"])
                                reference(effector["Entity"]);
                        if (type == "FootPlacement")
                            for (auto leg : constraint["Data"]["Legs"])
                                reference(leg["PoleEntity"]);
                        if (constraint["Type"].as<std::string>() == "TwoBone")
                            reference(constraint["Data"]["pole_entity"]);
                    }
                };
                auto poseReferences = [&](YAML::Node drivers) {
                    if (drivers)
                        for (auto d : drivers)
                            for (auto i : d["Inputs"])
                            {
                                reference(i["EntityA"]);
                                reference(i["EntityB"]);
                            }
                };
                poseReferences(node["PoseDriverComponent"]);
                ikReferences(node["IKComponent"]);
                if (auto timeline = node["TimelinePlayerComponent"])
                    for (auto binding : timeline["Bindings"])
                        reference(binding.second);
                if (auto video = node["VideoPlayerComponent"])
                    reference(video["ClockEntity"]);
                if (auto animator = node["AnimatorComponent"])
                {
                    reference(animator["ClockEntity"]);
                    if (auto joints = animator["JointEntities"])
                        for (size_t i = 0; i < joints.size(); ++i)
                            reference(joints[i]);
                    if (auto controller = animator["InlineController"])
                    {
                        for (auto constraint : controller["two_bone_ik"])
                        {
                            reference(constraint["target"]["entity"]);
                            reference(constraint["pole_entity"]);
                        }
                        for (auto constraint : controller["look_at_ik"])
                            reference(constraint["target"]["entity"]);
                    }
                }
            };
            for (auto node : nodes)
            {
                node["Entity"] = remap.at(node["Entity"].as<uint64_t>());
                if (node["Parent"])
                {
                    const auto id = node["Parent"].as<uint64_t>();
                    Require(remap.count(id), "Clipboard parent outside copied forest");
                    node["Parent"] = remap.at(id);
                }
                if (auto owned = node["PrefabOwnedComponent"])
                    reference(owned["Instance"]);
                if (auto attachment = node["PrefabParent"])
                {
                    reference(attachment["Instance"]);
                    for (auto ancestor : attachment["Ancestors"])
                        reference(ancestor);
                    if (!attachment["Instance"].as<uint64_t>())
                        node.remove("PrefabParent");
                }
                remapComponents(remapComponents, node);
            }
            YAML::Node document;
            document["Version"]  = 1;
            document["Scene"]    = root["Scene"];
            document["Entities"] = nodes;
            // A clipboard is a forest, not a legacy scene: retain camera overrides on its components.
            document["PostProcess"] = YAML::Node(YAML::NodeType::Map);
            auto decoded         = SceneSerializer::DeserializeNodeChecked(document, true);
            if (auto error = std::get_if<AssetError>(&decoded))
                return *error;
            auto candidate = std::get<Ref<Scene>>(decoded);
            auto ordered   = Ordered(*candidate);
            const auto scriptTarget = [&](uint64_t id) {
                return remap.count(id) ? remap.at(id) : (scene.GetEntityByUUID(UUID(id)) ? id : uint64_t(0));
            };
            for (auto entity : ordered)
            {
                if (entity.HasComponent<ScriptComponent>())
                    entity.GetComponent<ScriptComponent>().RemapEntities(scriptTarget);
                if (entity.HasComponent<PrefabInstanceComponent>())
                {
                    auto fix = [&](auto&& self, auto& overrides) -> void {
                        for (auto& [key, change] : overrides)
                        {
                            if (change.Scripts)
                                change.Scripts->RemapEntities(scriptTarget);
                            self(self, change.Nested);
                        }
                    };
                    fix(fix, entity.GetComponent<PrefabInstanceComponent>().Overrides);
                }
            }
            return SceneClipboardAccess::Insert(scene, *candidate, ordered, parent);
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::InvalidData, std::string(error.what()).substr(0, 2048)};
        }
        catch (...)
        {
            return AssetError {AssetErrorCode::InvalidData, "Invalid entity clipboard data"};
        }
    }
} // namespace Kans::SceneClipboard
