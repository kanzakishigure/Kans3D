#include "kspch.h"
#include <functional>
#include <set>
#include <glm/gtc/type_ptr.hpp>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Core/Math/Math.h"
#include "Kans3D/Physics/Cloth/ClothSolver.h"
#include "Kans3D/Physics/Motion/GeometryCache.h"
#include "Kans3D/Renderer/2D/SpriteDeformation.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Renderer/Shading/Deformation/Skinning.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "AuthoredPrefab.h"
#include "Kans3D/Scene/Entity.h"
#include "PrefabReferences.h"
#include "Kans3D/Scene/Serialization/SceneSnapshot.h"

namespace Kans
{
    namespace
    {
        // Snapshot each batch before processing it. Registry callbacks can queue more work
        // or start a nested batch, so keep offsets that survive scratch reallocation.
        class PrefabUpdateBatch
        {
        public:
            PrefabUpdateBatch(std::unordered_set<entt::entity>& pending, std::vector<entt::entity>& scratch) :
                m_Scratch(scratch), m_Begin(scratch.size())
            {
                scratch.insert(scratch.end(), pending.begin(), pending.end());
                m_End = scratch.size();
                pending.clear();
            }
            ~PrefabUpdateBatch() { m_Scratch.resize(m_Begin); }

            PrefabUpdateBatch(const PrefabUpdateBatch&)            = delete;
            PrefabUpdateBatch& operator=(const PrefabUpdateBatch&) = delete;

            size_t       Begin() const { return m_Begin; }
            size_t       End() const { return m_End; }
            entt::entity operator[](size_t index) const { return m_Scratch[index]; }

        private:
            std::vector<entt::entity>& m_Scratch;
            size_t                     m_Begin, m_End;
        };

        bool Same(const TransformComponent& a, const TransformComponent& b)
        {
            return a.RenderLayers == b.RenderLayers && a.CastWhenHidden == b.CastWhenHidden &&
                   a.SortingLayer == b.SortingLayer && a.SortingOrder == b.SortingOrder &&
                   a.SortingGroup == b.SortingGroup && a.SortByCentre == b.SortByCentre &&
                   a.SortingOverride == b.SortingOverride && a.MaskInteraction == b.MaskInteraction &&
                   a.SortingAxis == b.SortingAxis && a.RenderMobility == b.RenderMobility &&
                   a.GetTransform() == b.GetTransform();
        }

        void PruneEmptyOverrides(std::map<std::string, PrefabNodeOverride>& changes)
        {
            for (auto it = changes.begin(); it != changes.end();)
                if (it->second.Empty())
                    it = changes.erase(it);
                else
                    ++it;
        }
    } // namespace

    bool SameOverrides(const std::map<std::string, PrefabNodeOverride>& a,
                       const std::map<std::string, PrefabNodeOverride>& b)
    {
        if (a.size() != b.size())
            return false;
        auto x = a.begin(), y = b.begin();
        for (; x != a.end(); ++x, ++y)
            if (x->first != y->first || x->second.Fields != y->second.Fields || x->second.Removed != y->second.Removed ||
                x->second.RemovedScripts != y->second.RemovedScripts ||
                x->second.RemovedComponents != y->second.RemovedComponents ||
                bool(x->second.Components) != bool(y->second.Components) ||
                (x->second.Components && !(*x->second.Components == *y->second.Components)) ||
                !SameOverrides(x->second.Nested, y->second.Nested) ||
                x->second.Materials != y->second.Materials || x->second.UIScreen != y->second.UIScreen ||
                x->second.UIWorld != y->second.UIWorld || x->second.RigidBody != y->second.RigidBody ||
                x->second.BoxCollider != y->second.BoxCollider ||
                x->second.SphereCollider != y->second.SphereCollider ||
                x->second.CapsuleCollider != y->second.CapsuleCollider ||
                x->second.MeshCollider != y->second.MeshCollider || x->second.Volume != y->second.Volume ||
                x->second.IrradianceVolume != y->second.IrradianceVolume ||
                x->second.ReflectionProbe != y->second.ReflectionProbe ||
                x->second.GlobalWind != y->second.GlobalWind || !(x->second.AudioSource == y->second.AudioSource) ||
                x->second.Scripts != y->second.Scripts ||
                x->second.MusicSet != y->second.MusicSet ||
                x->second.AudioReverbZone != y->second.AudioReverbZone ||
                x->second.ForceField != y->second.ForceField || x->second.Ragdoll != y->second.Ragdoll ||
                x->second.Particles != y->second.Particles || x->second.Vehicle != y->second.Vehicle ||
                x->second.CharacterController != y->second.CharacterController ||
                x->second.MultiParentConstraint != y->second.MultiParentConstraint ||
                x->second.SurfaceAnchor != y->second.SurfaceAnchor ||
                x->second.AimConstraint != y->second.AimConstraint || x->second.Joint != y->second.Joint ||
                !(x->second.IK == y->second.IK) || !(x->second.PoseDrivers == y->second.PoseDrivers) ||
                x->second.SpringBone != y->second.SpringBone ||
                x->second.GeometryCache != y->second.GeometryCache || x->second.Cloth != y->second.Cloth ||
                x->second.MotionCollider != y->second.MotionCollider ||

                x->second.RenderCustomDepth != y->second.RenderCustomDepth ||
                x->second.CustomStencil != y->second.CustomStencil ||
                x->second.Deformation != y->second.Deformation ||
                x->second.CullScreenSize != y->second.CullScreenSize ||
                x->second.LocalTransform.has_value() != y->second.LocalTransform.has_value() ||
                (x->second.LocalTransform && !Same(*x->second.LocalTransform, *y->second.LocalTransform)))
                return false;
        return true;
    }

    namespace
    {
        TransformComponent Transform(const std::array<float, 16>& values)
        {
            TransformComponent result;
            const auto         matrix = glm::transpose(glm::make_mat4(values.data()));
            Math::DecomposeTransform(matrix, result.Position, result.Rotation, result.Scale);
            result.ImportedMatrix   = matrix;
            result.ImportedPosition = result.Position;
            result.ImportedRotation = result.Rotation;
            result.ImportedScale    = result.Scale;
            return result;
        }
        std::optional<ScriptComponent> ScriptOverrides(const ScriptComponent& base, const ScriptComponent& current)
        {
            if (current == base)
                return {};
            ScriptComponent result;
            for (const auto& entry : current.Entries)
            {
                auto it = std::find_if(base.Entries.begin(), base.Entries.end(), [&](const ScriptEntry& original) {
                    return original.InstanceID == entry.InstanceID && original.ClassName == entry.ClassName;
                });
                if (it == base.Entries.end())
                {
                    result.Entries.push_back(entry);
                    continue;
                }
                ScriptEntry patch {entry.ClassName, entry.Enabled, entry.InstanceID};
                patch.Patch = true;
                patch.OverrideEnabled = entry.Enabled != it->Enabled;
                for (const auto& [name, value] : entry.Fields)
                {
                    auto old = it->Fields.find(name);
                    if (old == it->Fields.end() || old->second != value)
                        patch.Fields[name] = value;
                }
                for (const auto& [name, value] : it->Fields)
                    if (!entry.Fields.count(name))
                        patch.Fields[name] = {};
                result.Entries.push_back(std::move(patch));
            }
            return result;
        }

        ScriptComponent ResolveScripts(const ScriptComponent& base, const ScriptComponent& changes,
                                       const std::optional<std::vector<uint64_t>>& removed)
        {
            ScriptComponent result;
            for (const auto& entry : changes.Entries)
            {
                if (!entry.Patch)
                {
                    result.Entries.push_back(entry);
                    continue;
                }
                auto it = std::find_if(base.Entries.begin(), base.Entries.end(), [&](const ScriptEntry& original) {
                    return original.InstanceID == entry.InstanceID && original.ClassName == entry.ClassName;
                });
                if (it == base.Entries.end())
                    continue;
                result.Entries.push_back(*it);
                auto& merged = result.Entries.back();
                if (entry.OverrideEnabled)
                    merged.Enabled = entry.Enabled;
                for (const auto& [name, value] : entry.Fields)
                    if (value.empty())
                        merged.Fields.erase(name);
                    else
                        merged.Fields[name] = value;
            }
            // Older files store a complete slot list. New files distinguish deleted
            // inherited slots from slots introduced by a later import.
            if (removed)
                for (const auto& entry : base.Entries)
                    if (std::find(removed->begin(), removed->end(), entry.InstanceID) == removed->end() &&
                        std::none_of(changes.Entries.begin(), changes.Entries.end(), [&](const ScriptEntry& patch) {
                            return patch.InstanceID == entry.InstanceID;
                        }))
                        result.Entries.push_back(entry);
            return result;
        }

        AssetID Material(const std::vector<AssetID>& materials, size_t slot)
        {
            return slot < materials.size() ? materials[slot] : AssetID {};
        }
    } // namespace

    UUID Scene::PrefabEntityUUID(UUID instance, const std::string& key)
    {
        // FNV-1a, with explicit little-endian root bytes and a domain separator.
        uint64_t value = 14695981039346656037ull;
        auto     byte  = [&](uint8_t b) { value = (value ^ b) * 1099511628211ull; };
        for (auto c : std::string("Kans.PrefabEntity.v1"))
            byte(uint8_t(c));
        for (unsigned shift = 0; shift < 64; shift += 8)
            byte(uint8_t(uint64_t(instance) >> shift));
        for (unsigned char c : key)
            byte(c);
        return UUID(value ? value : 1);
    }

    std::optional<AssetError> PreparePrefab(AssetManager& assets, AssetID id)
    {
        auto              registry = assets.GetRegistry();
        std::set<AssetID> loading, ready, meshes;
        auto              prepare = [&](auto&& self, AssetID asset) -> std::optional<AssetError> {
            if (ready.count(asset))
                return {};
            if (!loading.insert(asset).second)
                return AssetError {AssetErrorCode::InvalidData, "Nested prefab cycle at " + asset.ToString()};
            auto product = registry->Find(asset, assets.GetTarget());
            if (!product)
                return AssetError {AssetErrorCode::NotFound, "Missing prefab or model " + asset.ToString()};
            Ref<const ModelAsset> hierarchy;
            if (product->Metadata.Type == AssetType::Prefab)
            {
                auto loaded = assets.Load<AuthoredPrefabAsset>(asset);
                if (auto error = std::get_if<AssetError>(&loaded))
                    return *error;
                hierarchy = std::get<Ref<const AuthoredPrefabAsset>>(loaded)->GetData().Hierarchy;
            }
            else if (product->Metadata.Type == AssetType::Model)
            {
                auto loaded = assets.Load<ModelAsset>(asset);
                if (auto error = std::get_if<AssetError>(&loaded))
                    return *error;
                hierarchy = std::get<Ref<const ModelAsset>>(loaded);
            }
            else
                return AssetError {AssetErrorCode::InvalidArgument, "Expected a prefab or model " + asset.ToString()};
            for (const auto& node : hierarchy->GetEntities())
            {
                if (node.Prefab.IsValid())
                    if (auto error = self(self, node.Prefab))
                        return error;
                if (node.Mesh.IsValid() && meshes.insert(node.Mesh).second)
                {
                    auto loaded = assets.Load<MeshAsset>(node.Mesh);
                    if (auto error = std::get_if<AssetError>(&loaded))
                        return *error;
                }
            }
            loading.erase(asset);
            ready.insert(asset);
            return {};
        };
        return prepare(prepare, id);
    }

    std::variant<Entity, AssetError> InstantiatePrefabChecked(Scene& scene, AssetID id, uint64_t parent)
    {
        auto* assets = scene.GetAssetManager();
        if (!assets || !id.IsValid())
            return AssetError {AssetErrorCode::InvalidArgument, "Expected a prefab or model"};
        if (parent && (!scene.GetEntityByUUID(parent) || scene.PendingDestroy(parent)))
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid prefab parent"};
        if (auto error = PreparePrefab(*assets, id))
            return *error;

        auto root = scene.InstantiatePrefab(id, {}, parent);
        try
        {
            scene.UpdatePrefabs();
            const bool bind  = ScriptEngine::GetSceneContext() == &scene;
            auto       check = [&](auto&& self, Entity item) -> std::optional<AssetError> {
                if (item.HasComponent<PrefabInstanceComponent>() &&
                    !item.GetComponent<PrefabInstanceComponent>().Expanded)
                    return AssetError {AssetErrorCode::InvalidData,
                                       "Could not expand " + id.ToString() + scene.GetLoadState().Describe()};
                if (bind && item.HasComponent<ScriptComponent>())
                    for (const auto& entry : item.GetComponent<ScriptComponent>().Entries)
                        if (!ScriptEngine::EntityClassExists(entry.ClassName))
                            return AssetError {AssetErrorCode::NotFound,
                                               "Missing script " + entry.ClassName + " on " +
                                                   item.GetComponent<TagComponent>().Tag};
                for (auto child : scene.GetChildren(item))
                    if (auto error = self(self, child))
                        return error;
                return {};
            };
            if (auto error = check(check, root))
            {
                scene.DestroyEntity(root);
                return *error;
            }
            return root;
        }
        catch (...)
        {
            scene.DestroyEntity(root);
            throw;
        }
    }

    Entity Scene::InstantiatePrefab(AssetID prefab, const glm::vec3& position, UUID parent)
    {
        Entity root = CreateEntity("Prefab");
        root.PatchComponent<TransformComponent>([&](auto& transform) { transform.Position = position; });
        SetParent(root, GetEntityByUUID(parent), {}, false);
        root.AddComponent<PrefabInstanceComponent>().Prefab = prefab;
        return root;
    }

    Entity Scene::GetPrefabInstanceRoot(Entity entity) const
    {
        if (!entity)
            return {};
        if (entity.HasComponent<PrefabOwnedComponent>())
            return GetEntityByUUID(entity.GetComponent<PrefabOwnedComponent>().Instance);
        for (Entity current = entity; current; current = GetParent(current))
            if (current.HasComponent<PrefabInstanceComponent>())
                return current;
        return {};
    }

    void Scene::PublishNestedOverrides(Entity root)
    {
        while (root.HasComponent<PrefabOwnedComponent>())
        {
            const auto& owned = root.GetComponent<PrefabOwnedComponent>();
            auto parent = GetEntityByUUID(owned.Instance);
            if (!parent || !parent.HasComponent<PrefabInstanceComponent>())
                return;
            auto& outer = parent.GetComponent<PrefabInstanceComponent>();
            auto& change = outer.Overrides[owned.NodeKey];
            change.Nested = root.GetComponent<PrefabInstanceComponent>().Overrides;
            if (change.Empty())
            {
                outer.Overrides.erase(owned.NodeKey);
                outer.AppliedOverrides.erase(owned.NodeKey);
            }
            else
                outer.AppliedOverrides[owned.NodeKey] = change;
            root = parent;
        }
    }

    void Scene::CapturePrefabOverrides()
    {
        m_CapturePrefabNodes.merge(m_DeferredPrefabNodes);
        m_DeferredPrefabNodes.clear();
        CapturePendingPrefabEdits();
    }

    void Scene::CapturePendingPrefabEdits()
    {
        const PrefabUpdateBatch dirty(m_CapturePrefabNodes, m_PrefabUpdateScratch);
        for (size_t i = dirty.Begin(); i < dirty.End(); ++i)
        {
            const auto handle = dirty[i];
            if (m_Registry.valid(handle))
                if (auto* link = m_Registry.try_get<PrefabInstanceComponent>(handle);
                    link && link->Definition && link->Expanded)
                {
                    Entity root {handle, this};
                    CapturePrefabRow(root, root, "@");
                    if (!root.HasComponent<PrefabOwnedComponent>())
                        continue;
                }
            if (!m_Registry.valid(handle) || !m_Registry.all_of<PrefabOwnedComponent, TransformComponent>(handle))
                continue;
            ++m_RenderWorld->m_PendingStats.PrefabNodesVisited;
            Entity      part {handle, this};
            const auto& owned = part.GetComponent<PrefabOwnedComponent>();
            auto        root  = GetEntityByUUID(owned.Instance);
            if (!root || !root.HasComponent<PrefabInstanceComponent>())
                continue;
            auto& instance = root.GetComponent<PrefabInstanceComponent>();
            if (instance.Definition)
            {
                CapturePrefabRow(root, part, owned.NodeKey);
                continue;
            }
            auto  found    = instance.Nodes.find(owned.NodeKey);
            if (found == instance.Nodes.end())
                continue;
            auto&       state     = found->second;
            const auto& transform = part.GetComponent<TransformComponent>();
            auto&       change    = instance.Overrides[owned.NodeKey];
            if (!Same(transform, state.AppliedTransform))
            {
                if (Same(transform, state.BaseTransform))
                    change.LocalTransform.reset();
                else
                    change.LocalTransform = transform;
                state.AppliedTransform = transform;
            }
            if (part.HasComponent<MeshComponent>())
            {
                const auto& mesh  = part.GetComponent<MeshComponent>();
                const auto  count = std::max(mesh.Materials.size(), state.AppliedMesh.Materials.size());
                for (size_t slot = 0; slot < count; ++slot)
                {
                    const auto value = Material(mesh.Materials, slot);
                    if (value == Material(state.AppliedMesh.Materials, slot))
                        continue;
                    if (!value.IsValid() || value == Material(state.BaseMesh.Materials, slot))
                        change.Materials.erase(uint32_t(slot));
                    else
                        change.Materials[uint32_t(slot)] = value;
                }
                if (mesh.RenderCustomDepth != state.AppliedMesh.RenderCustomDepth)
                    change.RenderCustomDepth = mesh.RenderCustomDepth == state.BaseMesh.RenderCustomDepth ?
                                                   std::optional<bool>() :
                                                   mesh.RenderCustomDepth;
                if (mesh.CustomStencil != state.AppliedMesh.CustomStencil)
                    change.CustomStencil = mesh.CustomStencil == state.BaseMesh.CustomStencil ?
                                               std::optional<uint8_t>() :
                                               mesh.CustomStencil;
                if (mesh.Deformation != state.AppliedMesh.Deformation)
                    change.Deformation = mesh.Deformation == state.BaseMesh.Deformation ?
                                             std::optional<MeshDeformation> {} :
                                             mesh.Deformation;
                if (mesh.CullScreenSize != state.AppliedMesh.CullScreenSize)
                    change.CullScreenSize = mesh.CullScreenSize == state.BaseMesh.CullScreenSize ?
                                                std::optional<float>() :
                                                mesh.CullScreenSize;
                state.AppliedMesh = mesh;
            }
            change.RigidBody   = part.HasComponent<RigidBodyComponent>() ?
                                     std::optional<RigidBodyComponent>(part.GetComponent<RigidBodyComponent>()) :
                                     std::nullopt;
            change.BoxCollider = part.HasComponent<BoxColliderComponent>() ?
                                     std::optional<BoxColliderComponent>(part.GetComponent<BoxColliderComponent>()) :
                                     std::nullopt;
            change.SphereCollider =
                part.HasComponent<SphereColliderComponent>() ?
                    std::optional<SphereColliderComponent>(part.GetComponent<SphereColliderComponent>()) :
                    std::nullopt;
            change.CapsuleCollider =
                part.HasComponent<CapsuleColliderComponent>() ?
                    std::optional<CapsuleColliderComponent>(part.GetComponent<CapsuleColliderComponent>()) :
                    std::nullopt;
            change.MeshCollider = part.HasComponent<MeshColliderComponent>() ?
                                      std::optional<MeshColliderComponent>(part.GetComponent<MeshColliderComponent>()) :
                                      std::nullopt;
            change.CharacterController =
                part.HasComponent<CharacterControllerComponent>() ?
                    std::optional<CharacterControllerComponent>(part.GetComponent<CharacterControllerComponent>()) :
                    std::nullopt;
            change.Joint      = part.HasComponent<JointComponent>() ?
                                    std::optional<JointComponent>(part.GetComponent<JointComponent>()) :
                                    std::nullopt;
            change.ReflectionProbe = part.HasComponent<ReflectionProbeComponent>() ?
                std::optional(part.GetComponent<ReflectionProbeComponent>()) : std::nullopt;
            change.Volume = part.HasComponent<VolumeComponent>() ?
                std::optional(part.GetComponent<VolumeComponent>()) : std::nullopt;
            change.IrradianceVolume = part.HasComponent<IrradianceVolumeComponent>() ?
                std::optional(part.GetComponent<IrradianceVolumeComponent>()) : std::nullopt;
            change.GlobalWind = part.HasComponent<WindZoneComponent>() ?
                                    std::optional<WindZoneComponent>(part.GetComponent<WindZoneComponent>()) :
                                    std::nullopt;
            change.AudioSource = part.HasComponent<AudioSourceComponent>() ?
                                     std::optional<AudioSourceComponent>(part.GetComponent<AudioSourceComponent>()) :
                                     std::nullopt;
            CapturePartComponents(part, state.BaseComponents.get(), change);
            const ScriptComponent empty;
            const auto& scripts = part.HasComponent<ScriptComponent>() ? part.GetComponent<ScriptComponent>() : empty;
            change.Scripts = ScriptOverrides(state.BaseScripts, scripts);
            change.RemovedScripts.reset();
            if (change.Scripts)
            {
                auto& removed = change.RemovedScripts.emplace();
                for (const auto& entry : state.BaseScripts.Entries)
                    if (std::none_of(scripts.Entries.begin(), scripts.Entries.end(), [&](const ScriptEntry& current) {
                            return current.InstanceID == entry.InstanceID;
                        }))
                        removed.push_back(entry.InstanceID);
            }
            change.MusicSet        = part.HasComponent<MusicSetPlayerComponent>() ?
                                         std::optional(part.GetComponent<MusicSetPlayerComponent>()) :
                                         std::nullopt;
            change.AudioReverbZone = part.HasComponent<AudioReverbZoneComponent>() ?
                                         std::optional(part.GetComponent<AudioReverbZoneComponent>()) :
                                         std::nullopt;
            change.ForceField = part.HasComponent<ForceFieldComponent>() ?
                                    std::optional<ForceFieldComponent>(part.GetComponent<ForceFieldComponent>()) :
                                    std::nullopt;
            change.Ragdoll    = part.HasComponent<RagdollComponent>() ?
                                    std::optional<RagdollComponent>(part.GetComponent<RagdollComponent>()) :
                                    std::nullopt;
            change.Particles =
                part.HasComponent<ParticleSystemComponent>() ?
                    std::optional<ParticleSystemComponent>(part.GetComponent<ParticleSystemComponent>()) :
                    std::nullopt;
            change.Vehicle    = part.HasComponent<VehicleComponent>() ?
                                    std::optional<VehicleComponent>(part.GetComponent<VehicleComponent>()) :
                                    std::nullopt;
            change.MotionCollider =
                part.HasComponent<MotionColliderComponent>() ?
                    std::optional<MotionColliderComponent>(part.GetComponent<MotionColliderComponent>()) :
                    std::nullopt;
            change.AimConstraint =
                part.HasComponent<AimConstraintComponent>() ?
                    std::optional<AimConstraintComponent>(part.GetComponent<AimConstraintComponent>()) :
                    std::nullopt;
            change.MultiParentConstraint =
                part.HasComponent<MultiParentConstraintComponent>() ?
                    std::optional<MultiParentConstraintComponent>(part.GetComponent<MultiParentConstraintComponent>()) :
                    std::nullopt;
            change.SurfaceAnchor =
                part.HasComponent<SurfaceAnchorComponent>() ?
                    std::optional<SurfaceAnchorComponent>(part.GetComponent<SurfaceAnchorComponent>()) :
                    std::nullopt;
            change.IK = part.HasComponent<IKComponent>() ? std::optional<IKComponent>(part.GetComponent<IKComponent>()) :
                                                         std::nullopt;
            change.PoseDrivers = part.HasComponent<PoseDriverComponent>() ?
                                     std::optional<PoseDriverComponent>(part.GetComponent<PoseDriverComponent>()) :
                                     std::nullopt;
            change.SpringBone = part.HasComponent<SpringBoneComponent>() ?
                                    std::optional<SpringBoneComponent>(part.GetComponent<SpringBoneComponent>()) :
                                    std::nullopt;
            change.GeometryCache =
                part.HasComponent<GeometryCacheComponent>() ?
                    std::optional<GeometryCacheComponent>(part.GetComponent<GeometryCacheComponent>()) :
                    std::nullopt;
            change.Cloth      = part.HasComponent<ClothComponent>() ?
                                    std::optional<ClothComponent>(part.GetComponent<ClothComponent>()) :
                                    std::nullopt;
            change.UIScreen   = part.HasComponent<UIScreenComponent>() ?
                                    std::optional<UIScreenComponent>(part.GetComponent<UIScreenComponent>()) :
                                    std::nullopt;
            change.UIWorld    = part.HasComponent<UIWorldComponent>() ?
                                    std::optional<UIWorldComponent>(part.GetComponent<UIWorldComponent>()) :
                                    std::nullopt;
            if (change.Empty())
            {
                instance.Overrides.erase(owned.NodeKey);
                instance.AppliedOverrides.erase(owned.NodeKey);
            }
            else
                instance.AppliedOverrides[owned.NodeKey] = change;
            PublishNestedOverrides(root);
        }
    }

    static void RefreshGeneratedAnimator(Entity root)
    {
        auto& instance = root.GetComponent<PrefabInstanceComponent>();
        if (!instance.Source)
            return;
        const auto skeleton = instance.Source->GetMeshData().Skeleton;
        if (root.HasComponent<AnimatorComponent>())
        {
            if (instance.GeneratedAnimatorSkeleton == skeleton ||
                !instance.IsGeneratedAnimator(root.GetComponent<AnimatorComponent>()))
                return;
            root.RemoveComponent<AnimatorComponent>();
            instance.GeneratedAnimatorSkeleton = {};
        }
        if (skeleton.IsValid() && !root.HasComponent<IKComponent>() && !root.HasComponent<ShapeKeysComponent>())
        {
            root.AddComponent<AnimatorComponent>().Skeleton = skeleton;
            instance.GeneratedAnimatorSkeleton = skeleton;
        }
    }

    bool Scene::ExpandPrefab(Entity root)
    {
        KANS_PROFILE_SCOPE("Expand prefab");
        auto& instance = root.GetComponent<PrefabInstanceComponent>();
        if (!instance.Source)
            return false;
        RefreshGeneratedAnimator(root);
        const auto& nodes = instance.Source->GetEntities();
        // Require all CPU meshes before migration: a missing material table must not
        // silently discard a pending old-part override.
        std::optional<decltype(instance.MeshSources)> meshSources;
        std::unordered_set<AssetID>                   requestedMeshes;
        bool                                          meshesReady = true;
        for (const auto& node : nodes)
            if (node.Mesh.IsValid() && requestedMeshes.insert(node.Mesh).second)
            {
                if (m_PrefabAssets)
                {
                    auto status = m_PrefabAssets->Request<MeshAsset>(node.Mesh);
                    if (!status.IsReady())
                    {
                        if (status.Error)
                        {
                            instance.Missing = true;
                            if (m_PrefabAssets->HandlesDamage(status.Error))
                                m_PendingPrefabs.erase(root);
                            else
                                m_PrefabLoadErrors.insert_or_assign(entt::entity(root), *status.Error);
                        }
                        meshesReady = false;
                        continue;
                    }
                    auto previous = instance.MeshSources.find(node.Mesh);
                    if (!meshSources && (previous == instance.MeshSources.end() || previous->second != status.Asset))
                        meshSources.emplace(instance.MeshSources);
                    if (meshSources)
                        (*meshSources)[node.Mesh] = status.Asset;
                }
                else if (!instance.MeshSources.count(node.Mesh))
                    return false;
            }
        if (!meshesReady)
            return false;
        instance.Missing = false;
        const bool meshChanged = meshSources.has_value();
        if (meshChanged)
            instance.MeshSources.swap(*meshSources);
        PruneEmptyOverrides(instance.Overrides);
        if (instance.Expanded && instance.Source == instance.ExpandedSource && !meshChanged &&
            !instance.LegacyPending && instance.SceneryMobility == instance.AppliedSceneryMobility &&
            SameOverrides(instance.Overrides, instance.AppliedOverrides))
            return true;
        std::unordered_set<UUID> desired;
        desired.reserve(nodes.size());
        const UUID        rootID = root.GetUUID();
        std::vector<UUID> ids(nodes.size(), UUID(0));
        std::vector<bool> removed(nodes.size());
        for (size_t i = 0; i < nodes.size(); ++i)
        {
            const auto& node   = nodes[i];
            auto        change = instance.Overrides.find(node.Key);
            removed[i] = (change != instance.Overrides.end() && change->second.Removed) ||
                         (root.HasComponent<PrefabOwnedComponent>() && InheritedPrefabRemoval(*this, root, node.Key)) ||
                         (node.Parent >= 0 && removed.at(node.Parent));
            if (!removed[i])
            {
                ids[i] = PrefabEntityUUID(rootID, node.Key);
                desired.insert(ids[i]);
            }
        }
        std::map<uint64_t, uint64_t> scriptTargets;
        for (size_t i = 0; i < nodes.size(); ++i)
            if (nodes[i].SourceEntity)
                scriptTargets[nodes[i].SourceEntity] = ids[i];
        // Check collisions before mutating anything. Never adopt an ordinary entity.
        for (auto id : desired)
            if (auto existing = GetEntityByUUID(id))
                if (!existing.HasComponent<PrefabOwnedComponent>() ||
                    existing.GetComponent<PrefabOwnedComponent>().Instance != root.GetUUID())
                {
                    const auto message = fmt::format("Cannot load this part. Another entity uses its ID ({}).", uint64_t(id));
                    m_PrefabLoadErrors.insert_or_assign(entt::entity(root),
                                                        AssetError {AssetErrorCode::InvalidData, message});
                    CORE_ERROR("{}", message);
                    return false;
                }
        m_ReconcilingPrefab = true;
        std::vector<Entity> stale;
        if (!instance.Nodes.empty())
            for (auto handle : m_Registry.view<PrefabOwnedComponent>())
            {
                Entity entity {handle, this};
                if (entity.GetComponent<PrefabOwnedComponent>().Instance == rootID && !desired.count(entity.GetUUID()))
                    stale.push_back(entity);
            }
        // A nested instance is destroyed together with its generated descendants.
        // Move each ordinary branch out before teardown, retaining its attachment.
        auto preserveAdditions = [&](auto&& self, Entity parent) -> void {
            for (auto child : GetChildren(parent))
            {
                if (child.HasComponent<PrefabOwnedComponent>())
                    self(self, child);
                else
                {
                    if (!child.HasComponent<PrefabAttachmentComponent>())
                        child.AddComponent<PrefabAttachmentComponent>(PrefabAttachment(parent));
                    SetParent(child, root, {}, false);
                }
            }
        };
        // Detach all stale nodes first so destruction cannot take retained nodes or
        // ordinary user additions with it. Attachments retain their original key.
        for (Entity entity : stale)
        {
            for (Entity child : GetChildren(entity))
            {
                if (entity.HasComponent<PrefabInstanceComponent>() && child.HasComponent<PrefabOwnedComponent>() &&
                    child.GetComponent<PrefabOwnedComponent>().Instance == entity.GetUUID())
                {
                    preserveAdditions(preserveAdditions, child);
                    continue;
                }
                if (!child.HasComponent<PrefabOwnedComponent>() && !child.HasComponent<PrefabAttachmentComponent>())
                    child.AddComponent<PrefabAttachmentComponent>(PrefabAttachment(entity));
                SetParent(child, root, {}, false);
            }
            SetParent(entity, root, {}, false);
        }
        for (Entity entity : stale)
            DestroyEntity(entity);
        // Keep user children in place and append generated siblings in Product order.
        // Each old sibling list is filtered once, even for a very wide prefab.
        std::unordered_set<entt::entity> parents;
        for (auto id : desired)
            if (auto entity = GetEntityByUUID(id))
                if (auto parent = GetParent(entity))
                    parents.insert(parent);
        std::unordered_map<entt::entity, std::vector<size_t>> positions;
        for (auto handle : parents)
        {
            auto& siblings = m_Registry.get<RelationshipComponent>(handle).Children;
            if (instance.Definition)
                for (size_t i = 0; i < siblings.size(); ++i)
                    if (!desired.count(siblings[i]))
                        positions[handle].push_back(i);
            siblings.erase(std::remove_if(siblings.begin(), siblings.end(), [&](UUID id) { return desired.count(id); }),
                           siblings.end());
        }
        std::unordered_map<AssetID, std::vector<AssetID>> oldParts;
        if (instance.LegacyPending)
            for (const auto& part : instance.Source->GetMeshData().SectionIdentities)
            {
                auto& parts = oldParts[part.Mesh];
                parts.resize((std::max)(parts.size(), size_t(part.Section) + 1));
                parts[part.Section] = part.OldMesh;
            }
        m_BatchingPrefabNodes = true;
        std::vector<Entity>                    entities(nodes.size());
        std::map<std::string, PrefabNodeState> states;
        for (size_t i = 0; i < nodes.size(); ++i)
        {
            ++m_RenderWorld->m_PendingStats.PrefabNodesVisited;
            const auto& node = nodes[i];
            if (removed[i])
                continue;
            const auto id     = ids[i];
            Entity     parent = node.Parent < 0 ? root : entities[node.Parent];
            Entity     entity = GetEntityByUUID(id);
            if (!entity)
            {
                entity = CreateEntityInHierarchy(id, node.Name, parent);
                entity.AddComponent<PrefabOwnedComponent>(rootID, node.Key, i);
            }
            else
            {
                auto& relationship = entity.GetComponent<RelationshipComponent>();
                if (auto old = GetParent(entity); old && old != parent)
                    m_ChildBounds[entt::entity(old)].Set(entity, {});
                relationship.Parent = parent.GetUUID();
                parent.GetComponent<RelationshipComponent>().Children.push_back(id);
                entity.GetComponent<PrefabOwnedComponent>().Order = i;
            }
            entity.GetComponent<TagComponent>().Tag = node.Name;
            entities[i]                             = entity;
            if (node.Prefab.IsValid())
            {
                if (!entity.HasComponent<PrefabInstanceComponent>())
                    entity.AddComponent<PrefabInstanceComponent>().GeneratedInstance = true;
                auto&                                           nested = entity.GetComponent<PrefabInstanceComponent>();
                const auto                                      saved  = instance.Overrides.find(node.Key);
                const std::map<std::string, PrefabNodeOverride> empty;
                const auto& edits = saved == instance.Overrides.end() ? empty : saved->second.Nested;
                if (instance.Definition || nested.Prefab != node.Prefab ||
                    nested.SceneryMobility != instance.SceneryMobility || !SameOverrides(nested.Overrides, edits))
                    entity.PatchComponent<PrefabInstanceComponent>([&](auto& prefab) {
                        if (instance.Definition)
                        {
                            auto placement =
                                instance.Definition->GetData().Defaults->GetEntityByUUID(node.SourceEntity);
                            const auto& link = placement.GetComponent<PrefabInstanceComponent>();
                            prefab.Authored  = link.Authored;
                            prefab.Expanded  = false;
                            if (!link.Authored)
                                prefab.Overrides = link.Overrides;
                            else
                                prefab.Overrides.clear();
                            for (const auto& entry : edits)
                                prefab.Overrides[entry.first] = entry.second;
                        }
                        else
                            prefab.Overrides = edits;
                        prefab.Prefab          = node.Prefab;
                        prefab.SceneryMobility = instance.SceneryMobility;
                    });
            }
            else if (entity.HasComponent<PrefabInstanceComponent>() &&
                     entity.GetComponent<PrefabInstanceComponent>().GeneratedInstance)
            {
                for (auto child : GetChildren(entity))
                    if (child.HasComponent<PrefabOwnedComponent>() &&
                        child.GetComponent<PrefabOwnedComponent>().Instance == id)
                    {
                        preserveAdditions(preserveAdditions, child);
                        DestroyEntity(child);
                    }
                entity.RemoveComponent<PrefabInstanceComponent>();
            }
            if (instance.Definition)
                continue;
            auto& state         = states[node.Key];
            state.BaseTransform = Transform(node.LocalTransform);
            state.BaseTransform.RenderMobility = instance.SceneryMobility;
            MeshComponent mesh {node.Mesh, node.Materials, node.Section};
            if (node.Mesh.IsValid())
            {
                const auto& source = instance.MeshSources.at(node.Mesh);
                const auto& data   = source->GetGeometry();
                const auto& slots  = source->GetMaterialSlots();
                mesh.Materials.resize((std::max)(mesh.Materials.size(), slots.size()));
                for (size_t slot = 0; slot < slots.size(); ++slot)
                    if (!mesh.Materials[slot].IsValid())
                        mesh.Materials[slot] = slots[slot].DefaultMaterial;
                // Old precedence: part -> mesh -> authored slot -> bound material.
                if (instance.LegacyPending)
                    for (size_t section = 0; section < data.Sections.size(); ++section)
                    {
                        if (node.Section && *node.Section != section)
                            continue;
                        const auto  slot     = data.Sections[section].MaterialSlot;
                        const auto& material = slots.at(slot);
                        AssetID     oldPart;
                        if (const auto parts = oldParts.find(node.Mesh);
                            parts != oldParts.end() && section < parts->second.size())
                            oldPart = parts->second[section];
                        const auto chosen = instance.LegacyPending->ResolveMaterial(
                            node.Mesh, material.DefaultMaterial, material.AuthoredMaterial, oldPart);
                        if (chosen != mesh.Materials[slot])
                            instance.Overrides[node.Key].Materials[slot] = chosen;
                        else
                            instance.Overrides[node.Key].Materials.erase(slot);
                    }
            }
            state.BaseMesh = mesh;
            auto transform = state.BaseTransform;
            auto change    = instance.Overrides.find(node.Key);
            if (change != instance.Overrides.end())
            {
                if (change->second.RenderCustomDepth)
                    mesh.RenderCustomDepth = *change->second.RenderCustomDepth;
                if (change->second.CustomStencil)
                    mesh.CustomStencil = *change->second.CustomStencil;
                if (change->second.Deformation)
                    mesh.Deformation = *change->second.Deformation;
                if (change->second.CullScreenSize)
                    mesh.CullScreenSize = *change->second.CullScreenSize;
                if (change->second.LocalTransform)
                    transform = *change->second.LocalTransform;
                for (const auto& [slot, material] : change->second.Materials)
                {
                    if (slot >= mesh.Materials.size())
                        mesh.Materials.resize(slot + 1);
                    mesh.Materials[slot] = material;
                }
            }
            if (change != instance.Overrides.end() && change->second.RigidBody)
            {
                if (!entity.HasComponent<RigidBodyComponent>())
                    entity.AddComponent<RigidBodyComponent>(*change->second.RigidBody);
                else if (entity.GetComponent<RigidBodyComponent>() != *change->second.RigidBody)
                    entity.SetComponent<RigidBodyComponent>(*change->second.RigidBody);
            }
            else if (entity.HasComponent<RigidBodyComponent>())
                entity.RemoveComponent<RigidBodyComponent>();
            if (change != instance.Overrides.end() && change->second.BoxCollider)
            {
                if (!entity.HasComponent<BoxColliderComponent>())
                    entity.AddComponent<BoxColliderComponent>(*change->second.BoxCollider);
                else if (entity.GetComponent<BoxColliderComponent>() != *change->second.BoxCollider)
                    entity.SetComponent<BoxColliderComponent>(*change->second.BoxCollider);
            }
            else if (entity.HasComponent<BoxColliderComponent>())
                entity.RemoveComponent<BoxColliderComponent>();
            if (change != instance.Overrides.end() && change->second.SphereCollider)
            {
                if (!entity.HasComponent<SphereColliderComponent>())
                    entity.AddComponent<SphereColliderComponent>(*change->second.SphereCollider);
                else if (entity.GetComponent<SphereColliderComponent>() != *change->second.SphereCollider)
                    entity.SetComponent<SphereColliderComponent>(*change->second.SphereCollider);
            }
            else if (entity.HasComponent<SphereColliderComponent>())
                entity.RemoveComponent<SphereColliderComponent>();
            if (change != instance.Overrides.end() && change->second.CapsuleCollider)
            {
                if (!entity.HasComponent<CapsuleColliderComponent>())
                    entity.AddComponent<CapsuleColliderComponent>(*change->second.CapsuleCollider);
                else if (entity.GetComponent<CapsuleColliderComponent>() != *change->second.CapsuleCollider)
                    entity.SetComponent<CapsuleColliderComponent>(*change->second.CapsuleCollider);
            }
            else if (entity.HasComponent<CapsuleColliderComponent>())
                entity.RemoveComponent<CapsuleColliderComponent>();
            if (change != instance.Overrides.end() && change->second.MeshCollider)
            {
                if (!entity.HasComponent<MeshColliderComponent>())
                    entity.AddComponent<MeshColliderComponent>(*change->second.MeshCollider);
                else if (entity.GetComponent<MeshColliderComponent>() != *change->second.MeshCollider)
                    entity.SetComponent<MeshColliderComponent>(*change->second.MeshCollider);
            }
            else if (entity.HasComponent<MeshColliderComponent>())
                entity.RemoveComponent<MeshColliderComponent>();
            if (change != instance.Overrides.end() && change->second.CharacterController)
            {
                if (!entity.HasComponent<CharacterControllerComponent>())
                    entity.AddComponent<CharacterControllerComponent>(*change->second.CharacterController);
                else if (entity.GetComponent<CharacterControllerComponent>() != *change->second.CharacterController)
                    entity.SetComponent<CharacterControllerComponent>(*change->second.CharacterController);
            }
            else if (entity.HasComponent<CharacterControllerComponent>())
                entity.RemoveComponent<CharacterControllerComponent>();
            if (change != instance.Overrides.end() && change->second.Joint)
            {
                if (!entity.HasComponent<JointComponent>())
                    entity.AddComponent<JointComponent>(*change->second.Joint);
                else if (entity.GetComponent<JointComponent>() != *change->second.Joint)
                    entity.SetComponent<JointComponent>(*change->second.Joint);
            }
            else if (entity.HasComponent<JointComponent>())
                entity.RemoveComponent<JointComponent>();
            if (change != instance.Overrides.end() && change->second.ReflectionProbe)
            {
                if (!entity.HasComponent<ReflectionProbeComponent>())
                    entity.AddComponent<ReflectionProbeComponent>(*change->second.ReflectionProbe);
                else if (entity.GetComponent<ReflectionProbeComponent>() != *change->second.ReflectionProbe)
                    entity.SetComponent<ReflectionProbeComponent>(*change->second.ReflectionProbe);
            }
            else if (entity.HasComponent<ReflectionProbeComponent>())
                entity.RemoveComponent<ReflectionProbeComponent>();
            if (change != instance.Overrides.end() && change->second.Volume)
            {
                if (!entity.HasComponent<VolumeComponent>())
                    entity.AddComponent<VolumeComponent>(*change->second.Volume);
                else if (entity.GetComponent<VolumeComponent>() != *change->second.Volume)
                    entity.SetComponent<VolumeComponent>(*change->second.Volume);
            }
            else if (entity.HasComponent<VolumeComponent>())
                entity.RemoveComponent<VolumeComponent>();
            if (change != instance.Overrides.end() && change->second.IrradianceVolume)
            {
                if (!entity.HasComponent<IrradianceVolumeComponent>())
                    entity.AddComponent<IrradianceVolumeComponent>(*change->second.IrradianceVolume);
                else if (entity.GetComponent<IrradianceVolumeComponent>() != *change->second.IrradianceVolume)
                    entity.SetComponent<IrradianceVolumeComponent>(*change->second.IrradianceVolume);
            }
            else if (entity.HasComponent<IrradianceVolumeComponent>())
                entity.RemoveComponent<IrradianceVolumeComponent>();
            if (change != instance.Overrides.end() && change->second.GlobalWind)
            {
                if (!entity.HasComponent<WindZoneComponent>())
                    entity.AddComponent<WindZoneComponent>(*change->second.GlobalWind);
                else if (entity.GetComponent<WindZoneComponent>() != *change->second.GlobalWind)
                    entity.SetComponent<WindZoneComponent>(*change->second.GlobalWind);
            }
            else if (entity.HasComponent<WindZoneComponent>())
                entity.RemoveComponent<WindZoneComponent>();
            if (change != instance.Overrides.end() && change->second.AudioSource)
            {
                if (!entity.HasComponent<AudioSourceComponent>())
                    entity.AddComponent<AudioSourceComponent>(*change->second.AudioSource);
                else if (!(entity.GetComponent<AudioSourceComponent>() == *change->second.AudioSource))
                    entity.SetComponent<AudioSourceComponent>(*change->second.AudioSource);
            }
            else if (entity.HasComponent<AudioSourceComponent>())
                entity.RemoveComponent<AudioSourceComponent>();
            state.BaseScripts.Entries = node.Scripts;
            state.BaseScripts.RemapEntities([&](uint64_t target) {
                auto found = scriptTargets.find(target);
                return found == scriptTargets.end() ? target : found->second;
            });
            auto scripts = change != instance.Overrides.end() && change->second.Scripts ?
                ResolveScripts(state.BaseScripts, *change->second.Scripts, change->second.RemovedScripts) :
                state.BaseScripts;
            if (!scripts.Entries.empty())
            {
                if (!entity.HasComponent<ScriptComponent>())
                    entity.AddComponent<ScriptComponent>(scripts);
                else if (entity.GetComponent<ScriptComponent>() != scripts)
                    entity.SetComponent<ScriptComponent>(scripts);
            }
            else if (entity.HasComponent<ScriptComponent>())
                entity.RemoveComponent<ScriptComponent>();
            if (change != instance.Overrides.end() && change->second.MusicSet)
            {
                if (!entity.HasComponent<MusicSetPlayerComponent>())
                    entity.AddComponent<MusicSetPlayerComponent>(*change->second.MusicSet);
                else if (entity.GetComponent<MusicSetPlayerComponent>() != *change->second.MusicSet)
                    entity.SetComponent<MusicSetPlayerComponent>(*change->second.MusicSet);
            }
            else if (entity.HasComponent<MusicSetPlayerComponent>())
                entity.RemoveComponent<MusicSetPlayerComponent>();
            if (change != instance.Overrides.end() && change->second.AudioReverbZone)
            {
                if (!entity.HasComponent<AudioReverbZoneComponent>())
                    entity.AddComponent<AudioReverbZoneComponent>(*change->second.AudioReverbZone);
                else if (entity.GetComponent<AudioReverbZoneComponent>() != *change->second.AudioReverbZone)
                    entity.SetComponent<AudioReverbZoneComponent>(*change->second.AudioReverbZone);
            }
            else if (entity.HasComponent<AudioReverbZoneComponent>())
                entity.RemoveComponent<AudioReverbZoneComponent>();
            if (change != instance.Overrides.end() && change->second.ForceField)
            {
                if (!entity.HasComponent<ForceFieldComponent>())
                    entity.AddComponent<ForceFieldComponent>(*change->second.ForceField);
                else if (entity.GetComponent<ForceFieldComponent>() != *change->second.ForceField)
                    entity.SetComponent<ForceFieldComponent>(*change->second.ForceField);
            }
            else if (entity.HasComponent<ForceFieldComponent>())
                entity.RemoveComponent<ForceFieldComponent>();
            if (change != instance.Overrides.end() && change->second.Ragdoll)
            {
                if (!entity.HasComponent<RagdollComponent>())
                    entity.AddComponent<RagdollComponent>(*change->second.Ragdoll);
                else if (entity.GetComponent<RagdollComponent>() != *change->second.Ragdoll)
                    entity.SetComponent<RagdollComponent>(*change->second.Ragdoll);
            }
            else if (entity.HasComponent<RagdollComponent>())
                entity.RemoveComponent<RagdollComponent>();
            if (change != instance.Overrides.end() && change->second.Particles)
            {
                if (!entity.HasComponent<ParticleSystemComponent>())
                    entity.AddComponent<ParticleSystemComponent>(*change->second.Particles);
                else if (entity.GetComponent<ParticleSystemComponent>() != *change->second.Particles)
                    entity.SetComponent<ParticleSystemComponent>(*change->second.Particles);
            }
            else if (entity.HasComponent<ParticleSystemComponent>())
                entity.RemoveComponent<ParticleSystemComponent>();
            if (change != instance.Overrides.end() && change->second.Vehicle)
            {
                if (!entity.HasComponent<VehicleComponent>())
                    entity.AddComponent<VehicleComponent>(*change->second.Vehicle);
                else if (entity.GetComponent<VehicleComponent>() != *change->second.Vehicle)
                    entity.SetComponent<VehicleComponent>(*change->second.Vehicle);
            }
            else if (entity.HasComponent<VehicleComponent>())
                entity.RemoveComponent<VehicleComponent>();
            if (change != instance.Overrides.end() && change->second.AimConstraint)
            {
                if (!entity.HasComponent<AimConstraintComponent>())
                    entity.AddComponent<AimConstraintComponent>(*change->second.AimConstraint);
                else if (entity.GetComponent<AimConstraintComponent>() != *change->second.AimConstraint)
                    entity.SetComponent<AimConstraintComponent>(*change->second.AimConstraint);
            }
            else if (entity.HasComponent<AimConstraintComponent>())
                entity.RemoveComponent<AimConstraintComponent>();
            if (change != instance.Overrides.end() && change->second.MultiParentConstraint)
            {
                if (!entity.HasComponent<MultiParentConstraintComponent>())
                    entity.AddComponent<MultiParentConstraintComponent>(*change->second.MultiParentConstraint);
                else if (entity.GetComponent<MultiParentConstraintComponent>() != *change->second.MultiParentConstraint)
                    entity.SetComponent<MultiParentConstraintComponent>(*change->second.MultiParentConstraint);
            }
            else if (entity.HasComponent<MultiParentConstraintComponent>())
                entity.RemoveComponent<MultiParentConstraintComponent>();
            if (change != instance.Overrides.end() && change->second.SurfaceAnchor)
            {
                if (!entity.HasComponent<SurfaceAnchorComponent>())
                    entity.AddComponent<SurfaceAnchorComponent>(*change->second.SurfaceAnchor);
                else if (entity.GetComponent<SurfaceAnchorComponent>() != *change->second.SurfaceAnchor)
                    entity.SetComponent<SurfaceAnchorComponent>(*change->second.SurfaceAnchor);
            }
            else if (entity.HasComponent<SurfaceAnchorComponent>())
                entity.RemoveComponent<SurfaceAnchorComponent>();
            if (change != instance.Overrides.end() && change->second.IK)
            {
                if (!entity.HasComponent<IKComponent>())
                    entity.AddComponent<IKComponent>(*change->second.IK);
                else if (!(entity.GetComponent<IKComponent>() == *change->second.IK))
                    entity.SetComponent<IKComponent>(*change->second.IK);
            }
            else if (entity.HasComponent<IKComponent>())
                entity.RemoveComponent<IKComponent>();
            if (change != instance.Overrides.end() && change->second.PoseDrivers)
            {
                if (!entity.HasComponent<PoseDriverComponent>())
                    entity.AddComponent<PoseDriverComponent>(*change->second.PoseDrivers);
                else if (!(entity.GetComponent<PoseDriverComponent>() == *change->second.PoseDrivers))
                    entity.SetComponent<PoseDriverComponent>(*change->second.PoseDrivers);
            }
            else if (entity.HasComponent<PoseDriverComponent>())
                entity.RemoveComponent<PoseDriverComponent>();
            if (change != instance.Overrides.end() && change->second.SpringBone)
            {
                if (!entity.HasComponent<SpringBoneComponent>())
                    entity.AddComponent<SpringBoneComponent>(*change->second.SpringBone);
                else if (entity.GetComponent<SpringBoneComponent>() != *change->second.SpringBone)
                    entity.SetComponent<SpringBoneComponent>(*change->second.SpringBone);
            }
            else if (entity.HasComponent<SpringBoneComponent>())
                entity.RemoveComponent<SpringBoneComponent>();
            if (change != instance.Overrides.end() && change->second.GeometryCache)
            {
                if (!entity.HasComponent<GeometryCacheComponent>())
                    entity.AddComponent<GeometryCacheComponent>(*change->second.GeometryCache);
                else if (entity.GetComponent<GeometryCacheComponent>() != *change->second.GeometryCache)
                    entity.SetComponent<GeometryCacheComponent>(*change->second.GeometryCache);
            }
            else if (entity.HasComponent<GeometryCacheComponent>())
                entity.RemoveComponent<GeometryCacheComponent>();
            if (change != instance.Overrides.end() && change->second.Cloth)
            {
                if (!entity.HasComponent<ClothComponent>())
                    entity.AddComponent<ClothComponent>(*change->second.Cloth);
                else if (entity.GetComponent<ClothComponent>() != *change->second.Cloth)
                    entity.SetComponent<ClothComponent>(*change->second.Cloth);
            }
            else if (entity.HasComponent<ClothComponent>())
                entity.RemoveComponent<ClothComponent>();
            if (change != instance.Overrides.end() && change->second.MotionCollider)
            {
                if (!entity.HasComponent<MotionColliderComponent>())
                    entity.AddComponent<MotionColliderComponent>(*change->second.MotionCollider);
                else if (entity.GetComponent<MotionColliderComponent>() != *change->second.MotionCollider)
                    entity.SetComponent<MotionColliderComponent>(*change->second.MotionCollider);
            }
            else if (entity.HasComponent<MotionColliderComponent>())
                entity.RemoveComponent<MotionColliderComponent>();
            if (change != instance.Overrides.end() && change->second.UIScreen)
            {
                if (!entity.HasComponent<UIScreenComponent>())
                    entity.AddComponent<UIScreenComponent>();
                entity.SetComponent<UIScreenComponent>(*change->second.UIScreen);
            }
            else if (entity.HasComponent<UIScreenComponent>())
                entity.RemoveComponent<UIScreenComponent>();
            if (change != instance.Overrides.end() && change->second.UIWorld)
            {
                if (!entity.HasComponent<UIWorldComponent>())
                    entity.AddComponent<UIWorldComponent>();
                entity.SetComponent<UIWorldComponent>(*change->second.UIWorld);
            }
            else if (entity.HasComponent<UIWorldComponent>())
                entity.RemoveComponent<UIWorldComponent>();
            entity.SetComponent<TransformComponent>(transform);
            if (node.Mesh.IsValid())
            {
                if (!entity.HasComponent<MeshComponent>())
                    entity.AddComponent<MeshComponent>(mesh);
                else
                    entity.SetComponent<MeshComponent>(mesh);
            }
            else if (entity.HasComponent<MeshComponent>())
                entity.RemoveComponent<MeshComponent>();
            if (node.Component)
            {
                const auto& c     = *node.Component;
                auto base = std::make_shared<EntitySnapshot>();
                auto light = [&](auto value) {
                    value.Intensity = (std::max)({0.f, c.Radiance[0], c.Radiance[1], c.Radiance[2]});
                    if (value.Intensity > 0)
                        value.Color = glm::vec3(c.Radiance[0], c.Radiance[1], c.Radiance[2]) / value.Intensity;
                    return value;
                };
                switch (c.Type)
                {
                    case ModelComponent::Kind::Point:
                        base->PointLight = light(PointLightComponent {});
                        break;
                    case ModelComponent::Kind::Directional: {
                        DirLightComponent sun;
                        sun.Shadows.Enabled = c.DirectionalShadows;
                        base->DirLight = light(sun);
                        break;
                    }
                    case ModelComponent::Kind::Spot: {
                        SpotLightComponent spot;
                        spot.InnerConeAngle = c.InnerDegrees;
                        spot.OuterConeAngle = c.OuterDegrees;
                        base->SpotLight = light(spot);
                        break;
                    }
                    case ModelComponent::Kind::Camera: {
                        CameraComponent camera;
                        camera.Primary = false;
                        camera.SceneCamera.SetPerspectiveVerticalFOV(c.VerticalDegrees);
                        camera.SceneCamera.SetPerspectiveNearClip(c.NearClip);
                        camera.SceneCamera.SetPerspectiveFarClip(c.FarClip);
                        base->Camera = camera;
                        break;
                    }
                }
                state.BaseComponents = std::move(base);
            }
            if (node.Component || change != instance.Overrides.end() || instance.Nodes.count(node.Key))
                ApplyPartComponents(entity, state.BaseComponents.get(),
                                    change == instance.Overrides.end() ? nullptr : &change->second);
            // Reverting an authored Animator can leave an already expanded nested root bare.
            if (node.Prefab.IsValid() && !entity.HasComponent<AnimatorComponent>())
                RefreshGeneratedAnimator(entity);
            state.AppliedTransform = transform;
            state.AppliedMesh      = mesh;
        }
        m_BatchingPrefabNodes = false;
        // A scene addition keeps its sibling index while the inherited siblings reorder.
        for (const auto& [handle, slots] : positions)
        {
            auto& children = m_Registry.get<RelationshipComponent>(handle).Children;
            std::vector<UUID> ordered;
            ordered.reserve(children.size());
            size_t user = 0, inherited = slots.size();
            while (ordered.size() < children.size())
                if (user < slots.size() && (ordered.size() >= slots[user] || inherited == children.size()))
                    ordered.push_back(children[user++]);
                else
                    ordered.push_back(children[inherited++]);
            children.swap(ordered);
        }
        if (instance.Definition && !ApplyPrefabRows(root))
        {
            m_ReconcilingPrefab = false;
            return false;
        }
        DirtyBounds(root);
        for (auto entity : entities)
            if (entity)
            {
                m_RenderWorld->Dirty(entity);
                m_DirtyBounds.insert(entity);
                if (m_PhysicsWorld || m_IKPreviewPhysics)
                    OnPhysicsHierarchyChanged(m_Registry, entity);
                for (auto id : entity.GetComponent<RelationshipComponent>().Children)
                    if (!desired.count(id))
                        DirtySubtree(GetEntityByUUID(id));
            }
        if (!instance.Definition)
            instance.Nodes = std::move(states);
        instance.LegacyPending.reset();
        PruneEmptyOverrides(instance.Overrides);
        instance.AppliedOverrides = instance.Overrides;
        instance.ExpandedSource   = instance.Source;
        instance.AppliedSceneryMobility = instance.SceneryMobility;
        instance.Expanded         = true;
        ++m_PrefabExpansion;
        m_ReconcilingPrefab       = false;
        // Reattach ordinary children only when their owning instance reconciles.
        for (auto child : GetChildren(root))
            if (child.HasComponent<PrefabAttachmentComponent>())
            {
                const auto attachment = child.GetComponent<PrefabAttachmentComponent>();
                if (Entity parent = GetEntityByUUID(PrefabEntityUUID(attachment.Instance, attachment.NodeKey)))
                {
                    if (GetParent(child) != parent)
                    {
                        m_ReconcilingPrefab = child.HasComponent<PrefabOwnedComponent>();
                        SetParent(child, parent, {}, false);
                        m_ReconcilingPrefab = false;
                    }
                }
                else if (auto pending = PendingPrefabParent(attachment); pending && pending != root)
                {
                    m_ReconcilingPrefab = true;
                    SetParent(child, pending, {}, false);
                    m_ReconcilingPrefab = false;
                }
            }
        return true;
    }

    void Scene::UpdatePrefabs(std::chrono::steady_clock::time_point deadline, bool queueDependencies)
    {
        KANS_PROFILE_SCOPE("Scene prefab synchronization");
        auto loadRequests = TrackLoadRequests();
        PollAssetChanges();
        // An expansion may replace the edited rows. Leave unrelated instances alone,
        // especially while spawning new objects in a running scene.
        if (!m_DirtyPrefabs.empty())
            for (auto it = m_DeferredPrefabNodes.begin(); it != m_DeferredPrefabNodes.end();)
            {
                Entity part {*it, this};
                while (part && !m_DirtyPrefabs.count(part) && part.HasComponent<PrefabOwnedComponent>())
                    part = GetEntityByUUID(part.GetComponent<PrefabOwnedComponent>().Instance);
                if (part && m_DirtyPrefabs.count(part))
                {
                    m_CapturePrefabNodes.insert(*it);
                    it = m_DeferredPrefabNodes.erase(it);
                }
                else
                    ++it;
            }
        CapturePendingPrefabEdits();
        while (!m_DirtyPrefabs.empty())
        {
            const PrefabUpdateBatch dirty(m_DirtyPrefabs, m_PrefabUpdateScratch);
            if (m_PrefabAssets && queueDependencies)
            {
                std::vector<AssetID> products;
                for (size_t i = dirty.Begin(); i < dirty.End(); ++i)
                {
                    const auto handle = dirty[i];
                    if (!m_Registry.valid(handle))
                        continue; // Prefab removal can leave its destroyed handle in the current batch.
                    if (const auto* instance = m_Registry.try_get<PrefabInstanceComponent>(handle);
                        instance && instance->Prefab.IsValid() &&
                        m_QueuedPrefabProducts.insert(instance->Prefab).second)
                        products.push_back(instance->Prefab);
                }
                if (!products.empty())
                    m_PrefabAssets->RequestProducts(products);
            }
            for (size_t i = dirty.Begin(); i < dirty.End(); ++i)
            {
                if (deadline != std::chrono::steady_clock::time_point::max() &&
                    std::chrono::steady_clock::now() >= deadline)
                {
                    for (; i < dirty.End(); ++i)
                        m_DirtyPrefabs.insert(dirty[i]);
                    return;
                }
                const auto handle = dirty[i];
                if (!m_Registry.valid(handle) || !m_Registry.all_of<PrefabInstanceComponent>(handle))
                {
                    m_PendingPrefabs.erase(handle);
                    m_PrefabLoadErrors.erase(handle);
                    continue;
                }
                ++m_RenderWorld->m_PendingStats.PrefabsVisited;
                Entity root {handle, this};
                auto&  instance = root.GetComponent<PrefabInstanceComponent>();
                m_PendingPrefabs.insert(handle);
                m_PrefabLoadErrors.erase(handle);
                if (instance.GeneratedInstance)
                {
                    bool cycle = false;
                    for (auto parent = GetParent(root); parent && !cycle; parent = GetParent(parent))
                        cycle = parent.HasComponent<PrefabInstanceComponent>() &&
                                parent.GetComponent<PrefabInstanceComponent>().Prefab == instance.Prefab;
                    if (cycle)
                    {
                        m_PrefabLoadErrors.insert_or_assign(
                            handle, AssetError {AssetErrorCode::InvalidData, "Nested prefab cycle"});
                        continue;
                    }
                }
                if (m_PrefabAssets && instance.Prefab.IsValid())
                {
                    if (!instance.Source && !instance.Authored)
                    {
                        auto registry = m_PrefabAssets->GetRegistry();
                        if (auto record = registry->Find(instance.Prefab, m_PrefabAssets->GetTarget()))
                            instance.Authored = record->Metadata.Type == AssetType::Prefab;
                    }
                    if (instance.Authored)
                    {
                        auto status = m_PrefabAssets->Request<AuthoredPrefabAsset>(instance.Prefab);
                        if (!status.IsReady())
                        {
                            TrackPrefabAssets(root);
                            if (status.Error)
                            {
                                if (!instance.Missing && Log::GetCoreLogger())
                                    CORE_WARN("Could not load prefab {}: {}",
                                              instance.Prefab.ToString(),
                                              status.Error->Message);
                                instance.Missing = true;
                                m_PrefabLoadErrors.insert_or_assign(handle, *status.Error);
                            }
                            continue;
                        }
                        instance.Missing    = false;
                        instance.Definition = status.Asset;
                        instance.Source     = status.Asset->GetData().Hierarchy;
                    }
                    else
                    {
                        auto status = m_PrefabAssets->Request<PrefabAsset>(instance.Prefab);
                        if (!status.IsReady())
                        {
                            TrackPrefabAssets(root);
                            if (status.Error)
                                instance.Missing = true;
                            if (m_PrefabAssets->HandlesDamage(status.Error))
                                m_PendingPrefabs.erase(handle);
                            else if (status.Error)
                                m_PrefabLoadErrors.insert_or_assign(handle, *status.Error);
                            continue;
                        }
                        instance.Definition.reset();
                        instance.Source = status.Asset;
                    }
                }
                TrackPrefabAssets(root);
                if (ExpandPrefab(root))
                    m_PendingPrefabs.erase(handle);
            }
        }
        for (auto handle : m_Registry.view<AnimatorComponent>())
            PrepareAnimator({handle, this});
        UpdateModelPoses();
        UpdateBounds();
    }

    MeshSubmissionKey MeshSubmissionKey::From(Entity entity, Entity root)
    {
        return {root ? root.GetComponent<PrefabInstanceComponent>().SubmissionOrder : uint64_t(uint32_t(entity)),
                root ? root.GetUUID() : UUID(0),
                entity.HasComponent<PrefabOwnedComponent>() ? entity.GetComponent<PrefabOwnedComponent>().Order : SIZE_MAX,
                entity.GetUUID()};
    }

    bool MeshSubmissionKey::operator<(const MeshSubmissionKey& other) const
    {
        if (Submission != other.Submission)
            return Submission > other.Submission;
        if (Root != other.Root)
            return Root < other.Root;
        return Part != other.Part ? Part < other.Part : EntityID < other.EntityID;
    }
    std::vector<Entity> Scene::GetMeshEntities() const { return GetMeshEntities({}); }
    std::vector<Entity> Scene::GetMeshEntities(Entity subtree) const
    {
        std::vector<Entity> result;
        for (auto handle : m_Registry.view<TransformComponent>())
        {
            if (!m_Registry.any_of<MeshComponent, EditableMeshComponent>(handle))
                continue;
            Entity entity {handle, const_cast<Scene*>(this)};
            if (!subtree || entity == subtree || IsDescendantOf(entity, subtree))
                result.push_back(entity);
        }
        std::sort(result.begin(), result.end(), [&](Entity a, Entity b) {
            return MeshSubmissionKey::From(a, GetPrefabInstanceRoot(a)) <
                   MeshSubmissionKey::From(b, GetPrefabInstanceRoot(b));
        });
        return result;
    }

    void Scene::SetPrefabTransformOverride(Entity root, const std::string& key, const TransformComponent& transform)
    {
        CapturePrefabOverrides();
        auto&      instance = root.GetComponent<PrefabInstanceComponent>();
        const auto state    = instance.Nodes.find(key);
        if (instance.Definition && state != instance.Nodes.end())
        {
            auto part = key == "@" ? root : GetEntityByUUID(PrefabEntityUUID(root.GetUUID(), key));
            if (part)
                part.SetComponent(transform);
            CapturePrefabOverrides();
            return;
        }
        if (state != instance.Nodes.end() && Same(state->second.BaseTransform, transform))
            instance.Overrides[key].LocalTransform.reset();
        else
            instance.Overrides[key].LocalTransform = transform;
        if (auto part = GetEntityByUUID(PrefabEntityUUID(root.GetUUID(), key)); part && state != instance.Nodes.end())
        {
            part.SetComponent<TransformComponent>(transform);
            CapturePrefabOverrides();
        }
        else
            ExpandPrefab(root);
    }
    void Scene::SetPrefabMaterialOverride(Entity root, const std::string& key, uint32_t slot, AssetID material)
    {
        CapturePrefabOverrides();
        auto&      instance = root.GetComponent<PrefabInstanceComponent>();
        const auto state    = instance.Nodes.find(key);
        const bool reset    = !material.IsValid() || (state != instance.Nodes.end() &&
                                                      material == Material(state->second.BaseMesh.Materials, slot));
        if (instance.Definition && state != instance.Nodes.end())
        {
            auto part = key == "@" ? root : GetEntityByUUID(PrefabEntityUUID(root.GetUUID(), key));
            if (part && part.HasComponent<MeshComponent>() && slot < 65536)
                part.PatchComponent<MeshComponent>([&](auto& mesh) {
                    if (mesh.Materials.size() <= slot)
                        mesh.Materials.resize(slot + 1);
                    mesh.Materials[slot] = reset ? Material(state->second.BaseMesh.Materials, slot) : material;
                });
            CapturePrefabOverrides();
            return;
        }
        if (reset)
            instance.Overrides[key].Materials.erase(slot);
        else
            instance.Overrides[key].Materials[slot] = material;
        if (auto part = GetEntityByUUID(PrefabEntityUUID(root.GetUUID(), key));
            part && part.HasComponent<MeshComponent>() && state != instance.Nodes.end())
        {
            const auto value = reset ? Material(state->second.BaseMesh.Materials, slot) : material;
            part.PatchComponent<MeshComponent>([&](auto& mesh) {
                if (mesh.Materials.size() <= slot)
                    mesh.Materials.resize(slot + 1);
                mesh.Materials[slot] = value;
            });
            CapturePrefabOverrides();
        }
        else
            ExpandPrefab(root);
    }
    template<class Edit>
    void Scene::EditPrefabOverrides(Entity root, Edit edit)
    {
        CapturePrefabOverrides();
        auto& changes = root.GetComponent<PrefabInstanceComponent>().Overrides;
        auto previous = changes;
        edit(changes);
        // Unloaded assets can keep pending edits. A rejected expansion must
        // leave both the instance and its ancestors as they were.
        const auto handle = entt::entity(root);
        auto priorError = m_PrefabLoadErrors.extract(handle);
        if (!ExpandPrefab(root))
        {
            const bool refused = m_PrefabLoadErrors.erase(handle) != 0;
            if (priorError)
                m_PrefabLoadErrors.insert(std::move(priorError));
            if (refused)
            {
                changes.swap(previous);
                return;
            }
            PruneEmptyOverrides(changes);
        }
        PublishNestedOverrides(root);
    }
    void Scene::SetPrefabNodeRemoved(Entity root, const std::string& key, bool removed)
    {
        EditPrefabOverrides(root, [&](auto& changes) { changes[key].Removed = removed; });
    }
    void Scene::ClearPrefabOverride(Entity root, const std::string& key)
    {
        EditPrefabOverrides(root, [&](auto& changes) { changes.erase(key); });
    }
    void Scene::RestorePrefabNodes(Entity root)
    {
        EditPrefabOverrides(root, [](auto& changes) {
            for (auto& [key, change] : changes)
                change.Removed = false;
        });
    }
    void Scene::ClearPrefabOverrides(Entity root)
    {
        EditPrefabOverrides(root, [](auto& changes) { changes.clear(); });
    }

    void Scene::ChildBounds::Set(entt::entity child, const Bounds& bounds)
    {
        if (auto found = Values.find(child); found != Values.end())
        {
            if (bounds.IsValid())
            {
                // Animation changes values, not topology. Reuse the six tree nodes and map entry.
                for (int axis = 0; axis < 3; ++axis)
                {
                    auto lo    = Min[axis].extract(Min[axis].find(found->second.Min[axis]));
                    auto hi    = Max[axis].extract(Max[axis].find(found->second.Max[axis]));
                    lo.value() = bounds.Min[axis];
                    hi.value() = bounds.Max[axis];
                    Min[axis].insert(std::move(lo));
                    Max[axis].insert(std::move(hi));
                }
                found->second = bounds;
                return;
            }
            for (int axis = 0; axis < 3; ++axis)
            {
                Min[axis].erase(Min[axis].find(found->second.Min[axis]));
                Max[axis].erase(Max[axis].find(found->second.Max[axis]));
            }
            Values.erase(found);
        }
        if (bounds.IsValid())
        {
            Values.emplace(child, bounds);
            for (int axis = 0; axis < 3; ++axis)
            {
                Min[axis].insert(bounds.Min[axis]);
                Max[axis].insert(bounds.Max[axis]);
            }
        }
    }
    Bounds Scene::ChildBounds::Aggregate() const
    {
        Bounds result;
        if (!Values.empty())
            for (int axis = 0; axis < 3; ++axis)
            {
                result.Min[axis] = *Min[axis].begin();
                result.Max[axis] = *Max[axis].rbegin();
            }
        return result;
    }
    void Scene::UpdateBounds()
    {
        KANS_PROFILE_SCOPE("Scene transform hierarchy and bounds");
        if (m_DirtyBounds.empty())
            return;
        // Process dirty leaves before their parents. Avoid repeatedly walking
        // ancestor chains in a sort comparator when a prefab dirties the whole tree.
        std::unordered_map<entt::entity, size_t> dirtyChildren;
        dirtyChildren.reserve(m_DirtyBounds.size());
        for (auto handle : m_DirtyBounds)
            if (m_Registry.valid(handle) && m_Registry.all_of<RelationshipComponent, BoundsComponent>(handle))
                dirtyChildren.emplace(handle, 0);
        m_DirtyBounds.clear();
        for (const auto& [handle, count] : dirtyChildren)
            if (auto parent = GetParent({handle, this}))
                if (auto found = dirtyChildren.find(parent); found != dirtyChildren.end())
                    ++found->second;
        std::vector<Entity> dirty;
        dirty.reserve(dirtyChildren.size());
        for (const auto& [handle, count] : dirtyChildren)
            if (count == 0)
                dirty.push_back({handle, this});
        for (size_t index = 0; index < dirty.size(); ++index)
        {
            auto entity = dirty[index];
            ++m_RenderWorld->m_PendingStats.BoundsUpdated;
            Bounds bounds;
            if (auto mesh = ResolveMesh(entity))
            {
                const auto selected = entity.HasComponent<MeshComponent>() ?
                                          entity.GetComponent<MeshComponent>().Section :
                                          std::optional<uint32_t>();
                auto       world    = GetWorldTransform(entity);
                Bounds     animated;
                if (!mesh->GetGeometry().MorphTargets.empty())
                    animated = DeformedBounds(mesh->GetGeometry());
                const auto root = GetDeformationRoot(entity);
                if ((!mesh->GetGeometry().Skin.empty() || !mesh->GetGeometry().MorphTargets.empty()) && root)
                {
                    const auto skin = GetSkinningPose(entity);
                    if (skin)
                    {
                        animated = DeformedBounds(mesh->GetGeometry(), skin.get());
                        if (!mesh->GetGeometry().Skin.empty())
                            world = GetWorldTransform(root);
                    }
                }
                const auto& sections = mesh->GetGeometry().Sections;
                for (size_t i = 0; i < sections.size(); ++i)
                    if (!selected || *selected == i)
                    {
                        if (entity.HasComponent<GeometryCacheComponent>())
                        {
                            auto& playback = entity.GetComponent<GeometryCacheComponent>().Runtime;
                            if (playback && playback->Stream && playback->Mesh == mesh)
                            {
                                bounds.Expand(playback->Stream->Data.LocalBounds.Transformed(world));
                                continue;
                            }
                        }
                        const auto runtime = entity.HasComponent<ClothComponent>() ?
                                                 entity.GetComponent<ClothComponent>().Runtime :
                                                 Ref<ClothRuntime>();
                        if (runtime && runtime->Active && runtime->BindingValid && runtime->Stream &&
                            entity.GetComponent<ClothComponent>().Enabled &&
                            entity.GetComponent<ClothComponent>().Section == i)
                            bounds.Expand(runtime->Stream->Data.LocalBounds.Transformed(runtime->Root));
                        else
                            bounds.Expand((animated.IsValid() ? animated : sections[i].LocalBounds).Transformed(world));
                    }
            }
            if (entity.HasComponent<TextComponent>())
            {
                auto layout = m_RenderWorld->GetTextLayout(entity);
                bounds.Expand(TextWorldBounds(
                    entity.GetComponent<TextComponent>(), layout->LocalBounds(), GetWorldTransform(entity)));
            }
            if (auto children = m_ChildBounds.find(entt::entity(entity)); children != m_ChildBounds.end())
                bounds.Expand(children->second.Aggregate());
            entity.GetComponent<BoundsComponent>().World = bounds;
            if (auto parent = GetParent(entity))
            {
                m_ChildBounds[entt::entity(parent)].Set(entity, bounds);
                if (auto found = dirtyChildren.find(parent); found != dirtyChildren.end() && --found->second == 0)
                    dirty.push_back(parent);
            }
        }
    }
    Bounds Scene::GetPrefabBounds(AssetID prefab, const glm::mat4& transform)
    {
        Bounds bounds;
        if (!m_PrefabAssets)
            return bounds;
        const auto source = m_PrefabAssets->Request<PrefabAsset>(prefab);
        if (!source.IsReady())
            return bounds;
        const auto&            nodes = source.Asset->GetEntities();
        std::vector<glm::mat4> world(nodes.size());
        for (size_t i = 0; i < nodes.size(); ++i)
        {
            const auto& node  = nodes[i];
            const auto  local = glm::transpose(glm::make_mat4(node.LocalTransform.data()));
            world[i]          = node.Parent < 0 ? local : world.at(node.Parent) * local;
            if (!node.Mesh.IsValid())
                continue;
            auto mesh = m_PrefabAssets->Request<MeshAsset>(node.Mesh);
            if (!mesh.IsReady())
                return {};
            const auto& sections = mesh.Asset->GetGeometry().Sections;
            for (size_t section = 0; section < sections.size(); ++section)
                if (!node.Section || *node.Section == section)
                    bounds.Expand(sections[section].LocalBounds.Transformed(
                        transform * (mesh.Asset->GetGeometry().Skin.empty() ?
                                         world[i] :
                                         mesh.Asset->GetGeometry().SkinBindTransform)));
        }
        return bounds;
    }
    std::vector<MeshMaterialSlot> Scene::GetMeshSlots(Entity entity) const
    {
        const auto named = [](std::vector<MeshMaterialSlot> slots) {
            for (size_t i = 0; i < slots.size(); ++i)
                if (slots[i].Name.empty())
                    slots[i].Name = "Slot " + std::to_string(i);
            return slots;
        };
        if (entity && entity.HasComponent<EditableMeshComponent>())
            return named(ResolveMesh(entity)->GetMaterialSlots());
        if (entity && !entity.HasComponent<MeshComponent>() && entity.HasComponent<SpriteRendererComponent>())
            return {{"Sprite", {}, entity.GetComponent<SpriteRendererComponent>().Material, {}}};
        if (!entity || !entity.HasComponent<MeshComponent>())
            return {};
        const auto id = entity.GetComponent<MeshComponent>().Mesh;
        if (m_PrefabAssets)
        {
            const auto mesh = m_PrefabAssets->Request<MeshAsset>(id);
            if (mesh.IsReady())
                return named(mesh.Asset->GetMaterialSlots());
        }
        if (auto root = GetPrefabInstanceRoot(entity))
        {
            const auto& sources = root.GetComponent<PrefabInstanceComponent>().MeshSources;
            auto        mesh    = sources.find(id);
            if (mesh != sources.end())
                return named(mesh->second->GetMaterialSlots());
        }
        return {};
    }
    Bounds Scene::GetWorldBounds(Entity entity) const
    {
        Bounds result;
        if (entity && entity.HasComponent<BoundsComponent>())
            result = entity.GetComponent<BoundsComponent>().World;
        // Frame changes do not dirty hierarchy caches. Include their current sizes on demand,
        // also when focusing a parent or a prefab root.
        if (!entity || !m_PrefabAssets || m_Registry.view<const SpriteRendererComponent>().empty())
            return result;
        std::vector<Entity> pending {entity};
        while (!pending.empty())
        {
            auto node = pending.back();
            pending.pop_back();
            if (node.HasComponent<RelationshipComponent>())
                for (auto id : node.GetComponent<RelationshipComponent>().Children)
                    if (auto child = GetEntityByUUID(id))
                        pending.push_back(child);
            if (!node.HasComponent<SpriteRendererComponent>())
                continue;
            const auto& c = node.GetComponent<SpriteRendererComponent>();
            auto        current = node.HasComponent<SpriteAnimatorComponent>() ?
                                      node.GetComponent<SpriteAnimatorComponent>().Current(c.Sprite) :
                                      c.Sprite;
            if (!current.IsValid())
            {
                if (c.Material.IsValid() || c.Texture.IsValid())
                    result.Expand(Bounds {{-.5f, -.5f, 0}, {.5f, .5f, 0}}.Transformed(
                        c.PictureTransform(GetWorldTransform(node))));
                continue;
            }
            auto status = m_PrefabAssets->Request<SpriteAsset>(current);
            if (status.IsReady())
            {
                if (status.Asset->Geometry && c.DrawMode == SpriteDrawMode::Simple)
                    if (auto skin = BindSprite(*this, node, *status.Asset))
                    {
                        result.Expand(skin->WorldBounds(
                            SpriteRigTransform(c.PictureTransform(GetWorldTransform(node)), c.FlipX, c.FlipY)));
                        continue;
                    }
                Bounds local {{-0.5f, -0.5f, 0}, {0.5f, 0.5f, 0}};
                result.Expand(local.Transformed(
                    status.Asset->Transform(c.PictureTransform(GetWorldTransform(node)),
                                            c.FlipX,
                                            c.FlipY,
                                            c.DrawMode == SpriteDrawMode::Simple ? status.Asset->Size() : c.Size)));
            }
        }
        return result;
    }
} // namespace Kans
