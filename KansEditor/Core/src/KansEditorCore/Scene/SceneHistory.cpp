#include "KansEditorCore/Scene/SceneHistory.h"
#include <algorithm>
#include <atomic>
#include <set>
#include "Kans3D/Scene/Entity.h"
#include "KansEditorCore/Scene/EditStamp.h"

namespace Kans
{
    uint64_t NextEditStamp()
    {
        static std::atomic<uint64_t> clock {0};
        return ++clock;
    }

    namespace
    {
        template<class Light>
        struct EditIntensity
        {
            template<class Edit>
            void operator()(Entity entity, Edit edit) const
            {
                if (!entity.HasComponent<Light>())
                    throw std::invalid_argument("Light removed");
                entity.PatchComponent<Light>([&](auto& light) { edit(light.Intensity); });
            }
        };
    }

    void SceneHistory::Reset(const Scene& scene)
    {
        m_Baseline = std::make_shared<Baseline>();
        m_TrackSnapshot = true;
        m_Undo.clear();
        m_Redo.clear();
        m_Baseline->Current = scene.Capture();
        m_Baseline->CaptureOrder(scene);
        m_Version      = m_NextVersion++;
        m_SavedVersion = m_Version;
    }

    // The serializer walks through generated parts but writes only ordinary entities.
    // A scratch scene may expand cached parts or park branches under the nearest loaded instance.
    void SceneHistory::Baseline::CaptureOrder(const Scene& scene)
    {
        AttachmentOrder.clear();
        auto remember = [&](const EntitySnapshot& item) {
            if (!item.PrefabParent)
                return;
            const auto& link = *item.PrefabParent;
            const auto id = link.Ancestors.empty() ? link.Instance : link.Ancestors.front();
            auto [it, inserted] = AttachmentOrder.try_emplace(id);
            if (!inserted)
                return;
            auto& order = it->second;
            auto visit = [&](auto&& self, Entity parent) -> void {
                for (Entity child : scene.GetChildren(parent))
                {
                    order.push_back(child.GetUUID());
                    if (child.HasComponent<PrefabOwnedComponent>())
                        self(self, child);
                }
            };
            if (auto root = scene.GetEntityByUUID(id))
                visit(visit, root);
        };
        for (const auto& item : Current.Entities)
            if (item.PrefabParent && !Patches.count(item.ID))
                remember(item);
        for (const auto& [id, item] : Patches)
            if (item)
                remember(*item);
    }

    // Merge insertions and removals only when a mouse edit needs a sorted baseline.
    void SceneHistory::Baseline::Materialize()
    {
        if (Patches.empty())
            return;
        auto& entities = Current.Entities;
        entities.erase(std::remove_if(entities.begin(),
                                      entities.end(),
                                      [&](const auto& item) { return Patches.count(item.ID) != 0; }),
                       entities.end());
        for (auto& [id, value] : Patches)
            if (value)
                entities.push_back(std::move(*value));
        std::sort(entities.begin(), entities.end(), [](auto& left, auto& right) { return left.ID < right.ID; });
        Patches.clear();
    }

    SceneHistory::Baseline& SceneHistory::Writable()
    {
        if (!m_Baseline.unique())
            m_Baseline = std::make_shared<Baseline>(*m_Baseline);
        return *m_Baseline;
    }

    std::function<void(Scene&)> SceneHistory::EditedScene() const
    {
        return [base = std::shared_ptr<const Baseline>(m_Baseline)](Scene& scene) {
            if (base->Patches.empty())
                scene.Restore(base->Current);
            else
            {
                auto merged = *base;
                merged.Materialize();
                scene.Restore(merged.Current);
            }
            for (const auto& [id, order] : base->AttachmentOrder)
                if (auto root = scene.GetEntityByUUID(id))
                {
                    std::map<UUID, size_t> rank;
                    for (size_t i = 0; i < order.size(); ++i)
                        rank.emplace(order[i], i);
                    const size_t count = order.size();
                    auto index = [&](UUID child) {
                        const auto found = rank.find(child);
                        return found == rank.end() ? count : found->second;
                    };
                    auto arrange = [&](auto&& self, Entity parent) -> void {
                        auto& children = parent.GetComponent<RelationshipComponent>().Children;
                        std::stable_sort(children.begin(), children.end(), [&](UUID a, UUID b) {
                            return index(a) < index(b);
                        });
                        for (UUID child : children)
                            if (auto part = scene.GetEntityByUUID(child); part && part.HasComponent<PrefabOwnedComponent>())
                                self(self, part);
                    };
                    arrange(arrange, root);
                }
        };
    }

    bool SceneHistory::Record(const Scene& scene)
    {
        if (!m_Baseline->Patches.empty())
            Writable().Materialize();
        auto& current = m_Baseline->Current;
        auto state = scene.Capture();
        if (state == current)
            return false;
        Step step;
        step.Label         = DescribeChange(current, state);
        step.Stamp         = NextEditStamp();
        step.BeforeVersion = m_Version;
        step.AfterVersion  = m_NextVersion++;
        bool local = state.Entities.size() == current.Entities.size() && state.RootOrder == current.RootOrder &&
                     state.PictureOverride == current.PictureOverride && state.Environment == current.Environment &&
                     state.PostProcess == current.PostProcess && state.Name == current.Name &&
                     state.MaterialParameterCollections == current.MaterialParameterCollections;
        auto field = [&](const std::string& path) {
            if (step.Fields.size() < 16)
                step.Fields.push_back(path.substr(0, 128));
        };
        if (state.PictureOverride != current.PictureOverride)
            field("Picture");
        if (state.Environment != current.Environment)
            field("Environment");
        if (!(state.PostProcess == current.PostProcess))
            field("PostProcess");
        if (state.RootOrder != current.RootOrder)
            field("RootOrder");
        for (const auto& item : state.Entities)
        {
            auto* old = current.Find(item.ID);
            if (!old)
            {
                field("Create " + item.Tag);
                local = false;
                continue;
            }
            if (*old == item)
                continue;
            auto id    = item.ID;
            auto track = [&](const char* path, auto before, auto after, auto access) {
                if (before == after)
                    return;
                field(path);
                step.Changes.emplace_back(FieldChange {[id, before, after, access, path](Scene& current) mutable {
                    auto entity = current.GetEntityByUUID(id);
                    if (!entity)
                        throw std::invalid_argument("Entity deleted");
                    access(entity, [&](auto& value) {
                        if (value != after)
                            throw std::invalid_argument(std::string(path) + " changed");
                        value = before;
                        std::swap(before, after);
                    });
                }});
            };
            track("TagComponent.Tag", old->Tag, item.Tag, [](Entity e, auto edit) {
                e.PatchComponent<TagComponent>([&](auto& tag) { edit(tag.Tag); });
            });
            auto transform = [&](const char* name, auto member) {
                track(name, old->Transform.*member, item.Transform.*member, [member](Entity e, auto edit) {
                    e.PatchComponent<TransformComponent>([&](auto& t) { edit(t.*member); });
                });
            };
            transform("TransformComponent.Position", &TransformComponent::Position);
            transform("TransformComponent.Rotation", &TransformComponent::Rotation);
            transform("TransformComponent.Scale", &TransformComponent::Scale);
            transform("TransformComponent.RenderLayers", &TransformComponent::RenderLayers);
            transform("TransformComponent.CastWhenHidden", &TransformComponent::CastWhenHidden);
            transform("TransformComponent.SortingLayer", &TransformComponent::SortingLayer);
            transform("TransformComponent.SortingOrder", &TransformComponent::SortingOrder);
            transform("TransformComponent.SortingGroup", &TransformComponent::SortingGroup);
            transform("TransformComponent.SortByCentre", &TransformComponent::SortByCentre);
            transform("TransformComponent.SortingOverride", &TransformComponent::SortingOverride);
            transform("TransformComponent.MaskInteraction", &TransformComponent::MaskInteraction);
            transform("TransformComponent.SortingAxis", &TransformComponent::SortingAxis);
            transform("TransformComponent.Mobility", &TransformComponent::RenderMobility);
            EntitySnapshot patched = *old;
            if (patched.Sprite && item.Sprite)
            {
                // Recreating the scene can change submission order for sprites without sorting keys.
                track("SpriteRendererComponent.SortingOrder",
                      patched.Sprite->SortingOrder,
                      item.Sprite->SortingOrder,
                      [](Entity e, auto edit) {
                          if (!e.HasComponent<SpriteRendererComponent>())
                              throw std::invalid_argument("Sprite removed");
                          e.PatchComponent<SpriteRendererComponent>([&](auto& sprite) { edit(sprite.SortingOrder); });
                      });
                patched.Sprite->SortingOrder = item.Sprite->SortingOrder;
            }
            auto           light   = [&](auto member, const char* name) {
                auto& before = patched.*member;
                auto& after  = item.*member;
                if (!before || !after)
                    return;
                using Light = typename std::decay_t<decltype(before)>::value_type;
                track(name, before->Intensity, after->Intensity, EditIntensity<Light>{});
                before->Intensity = after->Intensity;
            };
            light(&EntitySnapshot::PointLight, "PointLightComponent.Intensity");
            light(&EntitySnapshot::SpotLight, "SpotLightComponent.Intensity");
            light(&EntitySnapshot::DirLight, "DirLightComponent.Intensity");
            light(&EntitySnapshot::AreaLight, "AreaLightComponent.Intensity");
            patched.Tag                      = item.Tag;
            patched.Transform.Position       = item.Transform.Position;
            patched.Transform.Rotation       = item.Transform.Rotation;
            patched.Transform.Scale          = item.Transform.Scale;
            patched.Transform.RenderMobility = item.Transform.RenderMobility;
            patched.Transform.RenderLayers   = item.Transform.RenderLayers;
            patched.Transform.CastWhenHidden = item.Transform.CastWhenHidden;
            patched.Transform.SortingLayer    = item.Transform.SortingLayer;
            patched.Transform.SortingOrder    = item.Transform.SortingOrder;
            patched.Transform.SortingGroup    = item.Transform.SortingGroup;
            patched.Transform.SortByCentre    = item.Transform.SortByCentre;
            patched.Transform.SortingOverride = item.Transform.SortingOverride;
            patched.Transform.MaskInteraction = item.Transform.MaskInteraction;
            patched.Transform.SortingAxis     = item.Transform.SortingAxis;
            if (!(patched == item))
            {
                field("Components of " + item.Tag);
                local = false;
            }
            step.Expected[id] = item;
        }
        if (!local || step.Changes.empty())
        {
            step.Changes.clear();
            step.Expected.clear();
            step.Before = m_Baseline.unique() ? std::move(current) : current;
            step.After  = state;
        }
        m_Baseline = std::make_shared<Baseline>();
        m_Baseline->Current = std::move(state);
        m_Baseline->CaptureOrder(scene);
        m_Version = step.AfterVersion;
        m_Undo.push_back(std::move(step));
        if (m_Undo.size() > Limit)
            m_Undo.pop_front();
        m_Redo.clear();
        return true;
    }

    void SceneHistory::Refresh(Scene& scene, Step& step)
    {
        auto& baseline = Writable();
        auto& current = baseline.Current;
        std::set<UUID> owners;
        bool attachments = !baseline.AttachmentOrder.empty();
        for (auto& [id, item] : step.Expected)
        {
            auto entity = scene.GetEntityByUUID(id);
            if (entity)
                item = CaptureEntity(scene, id);
            else
                item.reset();
            if (!m_TrackSnapshot)
                continue;
            if (entity && entity.HasComponent<PrefabOwnedComponent>())
            {
                do
                    entity = scene.GetPrefabInstanceRoot(entity);
                while (entity && entity.HasComponent<PrefabOwnedComponent>());
                if (entity)
                    owners.insert(entity.GetUUID());
                continue;
            }
            attachments |= item && item->PrefabParent.has_value();
            if (item && current.Find(id) && !baseline.Patches.count(id))
                *const_cast<EntitySnapshot*>(current.Find(id)) = *item;
            else
                baseline.Patches[id] = item;
        }
        if (!owners.empty())
            scene.CapturePrefabOverrides();
        for (auto id : owners)
            baseline.Patches[id] = CaptureEntity(scene, id);
        if (m_TrackSnapshot && step.Structural)
        {
            current.RootOrder = scene.RootOrder();
            if (attachments)
                baseline.CaptureOrder(scene);
        }
        if (step.Settings)
        {
            step.After.Environment.reset();
            if (scene.HasEnvironmentSettings())
                step.After.Environment = scene.GetEnvironmentSettings();
            step.After.PostProcess = scene.GetPostProcessSettings();
            if (m_TrackSnapshot)
            {
                current.Environment = step.After.Environment;
                current.PostProcess = step.After.PostProcess;
            }
        }
    }

    void SceneHistory::RecordTool(Scene&                            scene,
                                  std::string                       label,
                                  std::vector<std::string>          fields,
                                  Journal                           changes,
                                  std::vector<UUID>                 ids,
                                  SceneSnapshot&                    before,
                                  bool                              structural,
                                  std::function<void(Scene&, bool)> restoreFiles)
    {
        Step step;
        step.RestoreFiles = std::move(restoreFiles);
        step.Label   = std::move(label);
        step.Fields  = std::move(fields);
        step.Changes = std::move(changes);
        if (step.Changes.empty())
        {
            step.After  = scene.Capture();
            step.Before = std::move(before);
            m_Baseline = std::make_shared<Baseline>();
            if (m_TrackSnapshot)
            {
                m_Baseline->Current = step.After;
                m_Baseline->CaptureOrder(scene);
            }
        }
        else
        {
            std::sort(ids.begin(), ids.end());
            ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
            for (auto id : ids)
            {
                if (id == UUID(0))
                    step.Settings = true;
                else
                    step.Expected.try_emplace(id);
            }
            step.Structural = structural;
            Refresh(scene, step);
        }
        step.Stamp         = NextEditStamp();
        step.BeforeVersion = m_Version;
        step.AfterVersion  = step.RestoreFiles && step.Before == step.After ? m_Version : m_NextVersion++;
        m_Version          = step.AfterVersion;
        m_Undo.push_back(std::move(step));
        if (m_Undo.size() > Limit)
            m_Undo.pop_front();
        m_Redo.clear();
    }

    std::vector<std::string> SceneHistory::Fields(bool redo) const
    {
        const auto& step = redo ? m_Redo.back() : m_Undo.back();
        return step.Fields.empty() ? std::vector<std::string> {step.Label.substr(0, 128)} : step.Fields;
    }

    bool SceneHistory::ApplyStep(Scene& scene, Step& step, bool redo)
    {
        m_Refusal = "Scene changed since this step";
        if (step.Changes.empty())
        {
            if (scene.Capture() != (redo ? step.Before : step.After))
                return false;
            if (step.RestoreFiles)
            {
                try
                {
                    step.RestoreFiles(scene, redo);
                }
                catch (const std::exception& error)
                {
                    m_Refusal = error.what();
                    return false;
                }
                if (step.BeforeVersion == step.AfterVersion)
                {
                    m_Refusal.clear();
                    return true;
                }
            }
            const auto& state = redo ? step.After : step.Before;
            scene.Restore(state);
            m_Baseline = std::make_shared<Baseline>();
            if (m_TrackSnapshot)
            {
                m_Baseline->Current = state;
                m_Baseline->CaptureOrder(scene);
            }
        }
        else
        {
            bool fieldOnly = std::all_of(step.Changes.begin(), step.Changes.end(), [](const auto& change) {
                return change.template target<FieldChange>() != nullptr;
            });
            for (const auto& [id, item] : step.Expected)
            {
                if (bool(scene.GetEntityByUUID(id)) != item.has_value())
                {
                    m_Refusal = item ? "Entity deleted since this step" : "Entity ID already in use";
                    return false;
                }
                if (!fieldOnly && item && !(CaptureEntity(scene, id) == *item))
                {
                    m_Refusal = "Entity or component changed since this step";
                    return false;
                }
            }
            if (step.Settings &&
                (scene.HasEnvironmentSettings() != step.After.Environment.has_value() ||
                 (step.After.Environment && scene.GetEnvironmentSettings() != *step.After.Environment) ||
                 !(scene.GetPostProcessSettings() == step.After.PostProcess)))
                return false;
            auto it = step.Changes.rbegin();
            try
            {
                for (; it != step.Changes.rend(); ++it)
                    (*it)(scene);
            }
            catch (const std::exception& error)
            {
                while (it != step.Changes.rbegin())
                    (*--it)(scene);
                m_Refusal = error.what();
                return false;
            }
            std::reverse(step.Changes.begin(), step.Changes.end());
            scene.CapturePrefabOverrides();
            Refresh(scene, step);
        }
        m_Refusal.clear();
        return true;
    }

    bool SceneHistory::Undo(Scene& scene)
    {
        if (m_Undo.empty() || !ApplyStep(scene, m_Undo.back(), false))
            return false;
        Step step = std::move(m_Undo.back());
        m_Undo.pop_back();
        m_Version = step.BeforeVersion;
        m_Redo.push_back(std::move(step));
        return true;
    }

    bool SceneHistory::Redo(Scene& scene)
    {
        if (m_Redo.empty() || !ApplyStep(scene, m_Redo.back(), true))
            return false;
        Step step = std::move(m_Redo.back());
        m_Redo.pop_back();
        m_Version = step.AfterVersion;
        m_Undo.push_back(std::move(step));
        return true;
    }

    std::optional<uint64_t> SceneHistory::UndoStamp() const
    {
        return m_Undo.empty() ? std::nullopt : std::optional<uint64_t>(m_Undo.back().Stamp);
    }

    std::optional<uint64_t> SceneHistory::RedoStamp() const
    {
        return m_Redo.empty() ? std::nullopt : std::optional<uint64_t>(m_Redo.back().Stamp);
    }

    std::vector<std::string> SceneHistory::UndoLabels() const
    {
        std::vector<std::string> labels;
        for (auto it = m_Undo.rbegin(); it != m_Undo.rend(); ++it)
            labels.push_back(it->Label);
        return labels;
    }

    std::vector<std::string> SceneHistory::RedoLabels() const
    {
        std::vector<std::string> labels;
        for (auto it = m_Redo.rbegin(); it != m_Redo.rend(); ++it)
            labels.push_back(it->Label);
        return labels;
    }

    std::string DescribeChange(const SceneSnapshot& before, const SceneSnapshot& after)
    {
        std::vector<const EntitySnapshot*> added, removed, changed;
        for (const auto& entity : after.Entities)
        {
            const auto* old = before.Find(entity.ID);
            if (!old)
                added.push_back(&entity);
            else if (!(*old == entity))
                changed.push_back(&entity);
        }
        for (const auto& entity : before.Entities)
            if (!after.Find(entity.ID))
                removed.push_back(&entity);

        const auto count = [](size_t n) { return std::to_string(n) + " entities"; };
        if (!added.empty() && removed.empty())
            return "Create " + (added.size() == 1 ? added[0]->Tag : count(added.size()));
        if (!removed.empty() && added.empty())
            return "Delete " + (removed.size() == 1 ? removed[0]->Tag : count(removed.size()));
        if (!added.empty())
            return "Replace entities";
        if (changed.empty() && before.Environment != after.Environment)
            return "Edit environment";
        // A reparent also changes the old and new parents' child lists.
        for (const auto* entity : changed)
            if (entity->Relationship.Parent != before.Find(entity->ID)->Relationship.Parent)
                return "Reparent " + entity->Tag;
        if (changed.empty() || std::all_of(changed.begin(), changed.end(), [&](const EntitySnapshot* entity) {
                const auto*    old  = before.Find(entity->ID);
                EntitySnapshot same = *old;
                same.Relationship   = entity->Relationship;
                return same == *entity;
            }))
            return "Reorder entities";
        if (changed.size() > 1)
            return "Edit " + count(changed.size());

        const auto& now = *changed[0];
        const auto& old = *before.Find(now.ID);
        if (old.Tag != now.Tag)
            return "Rename " + old.Tag + " to " + now.Tag;
        const bool components =
            old.Camera.has_value() != now.Camera.has_value() || old.Sprite.has_value() != now.Sprite.has_value() ||
            old.Model.has_value() != now.Model.has_value() || old.Editable.has_value() != now.Editable.has_value() ||
            old.DirLight.has_value() != now.DirLight.has_value() ||
            old.PointLight.has_value() != now.PointLight.has_value() ||
            old.AreaLight.has_value() != now.AreaLight.has_value() ||
            old.FogVolume.has_value() != now.FogVolume.has_value() ||
            old.SpotLight.has_value() != now.SpotLight.has_value() ||
            old.Script.has_value() != now.Script.has_value() ||
            old.AudioSource.has_value() != now.AudioSource.has_value() ||
            old.AudioListener.has_value() != now.AudioListener.has_value();
        if (components)
            return "Change components of " + now.Tag;
        EntitySnapshot onlyTransform = old;
        onlyTransform.Transform      = now.Transform;
        if (onlyTransform == now)
        {
            if (old.Transform.Position != now.Transform.Position && old.Transform.Rotation == now.Transform.Rotation &&
                old.Transform.Scale == now.Transform.Scale)
                return "Move " + now.Tag;
            if (old.Transform.Rotation != now.Transform.Rotation && old.Transform.Position == now.Transform.Position &&
                old.Transform.Scale == now.Transform.Scale)
                return "Rotate " + now.Tag;
            if (old.Transform.Scale != now.Transform.Scale && old.Transform.Position == now.Transform.Position &&
                old.Transform.Rotation == now.Transform.Rotation)
                return "Scale " + now.Tag;
            return "Transform " + now.Tag;
        }
        EntitySnapshot onlyMesh = old;
        onlyMesh.Editable       = now.Editable;
        if (onlyMesh == now && old.Editable && now.Editable && !(old.Editable->Mesh == now.Editable->Mesh))
            return "Edit mesh of " + now.Tag;
        return "Edit " + now.Tag;
    }
} // namespace Kans
