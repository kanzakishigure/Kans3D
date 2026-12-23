#include "KansEditorCore/SceneHistory.h"
#include <algorithm>
#include "Kans3D/Scene/Entity.h"
#include "KansEditorCore/EditStamp.h"

namespace Kans
{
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
        m_Patches.clear();
        m_TrackSnapshot = true;
        m_Undo.clear();
        m_Redo.clear();
        m_Current      = scene.Capture();
        m_Version      = m_NextVersion++;
        m_SavedVersion = m_Version;
    }

    // Merge insertions and removals only when a mouse edit needs a sorted baseline.
    void SceneHistory::Materialize()
    {
        if (m_Patches.empty())
            return;
        auto& entities = m_Current.Entities;
        entities.erase(std::remove_if(entities.begin(),
                                      entities.end(),
                                      [&](const auto& item) { return m_Patches.count(item.ID) != 0; }),
                       entities.end());
        for (auto& [id, value] : m_Patches)
            if (value)
                entities.push_back(std::move(*value));
        std::sort(entities.begin(), entities.end(), [](auto& left, auto& right) { return left.ID < right.ID; });
        m_Patches.clear();
    }

    bool SceneHistory::Record(const Scene& scene)
    {
        Materialize();
        auto state = scene.Capture();
        if (state == m_Current)
            return false;
        Step step;
        step.Label         = DescribeChange(m_Current, state);
        step.Stamp         = NextEditStamp();
        step.BeforeVersion = m_Version;
        step.AfterVersion  = m_NextVersion++;
        bool local = state.Entities.size() == m_Current.Entities.size() && state.RootOrder == m_Current.RootOrder &&
                     state.Environment == m_Current.Environment && state.PostProcess == m_Current.PostProcess &&
                     state.Name == m_Current.Name &&
                     state.MaterialParameterCollections == m_Current.MaterialParameterCollections;
        auto field = [&](const std::string& path) {
            if (step.Fields.size() < 16)
                step.Fields.push_back(path.substr(0, 128));
        };
        if (state.Environment != m_Current.Environment)
            field("Environment");
        if (!(state.PostProcess == m_Current.PostProcess))
            field("PostProcess");
        if (state.RootOrder != m_Current.RootOrder)
            field("RootOrder");
        for (const auto& item : state.Entities)
        {
            auto* old = m_Current.Find(item.ID);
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
            transform("TransformComponent.Mobility", &TransformComponent::RenderMobility);
            EntitySnapshot patched = *old;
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
            step.Before = std::move(m_Current);
            step.After  = state;
        }
        m_Current = std::move(state);
        m_Version = step.AfterVersion;
        m_Undo.push_back(std::move(step));
        if (m_Undo.size() > Limit)
            m_Undo.pop_front();
        m_Redo.clear();
        return true;
    }

    void SceneHistory::Refresh(Scene& scene, Step& step)
    {
        for (auto& [id, item] : step.Expected)
        {
            auto entity = scene.GetEntityByUUID(id);
            if (entity)
                item = CaptureEntity(scene, id);
            else
                item.reset();
            if (!m_TrackSnapshot || (entity && entity.HasComponent<PrefabOwnedComponent>()))
                continue;
            if (item && m_Current.Find(id) && !m_Patches.count(id))
                *const_cast<EntitySnapshot*>(m_Current.Find(id)) = *item;
            else
                m_Patches[id] = item;
        }
        if (m_TrackSnapshot && step.Structural)
            m_Current.RootOrder = scene.RootOrder();
        if (step.Settings)
        {
            step.After.Environment.reset();
            if (scene.HasEnvironmentSettings())
                step.After.Environment = scene.GetEnvironmentSettings();
            step.After.PostProcess = scene.GetPostProcessSettings();
            if (m_TrackSnapshot)
            {
                m_Current.Environment = step.After.Environment;
                m_Current.PostProcess = step.After.PostProcess;
            }
        }
    }

    void SceneHistory::RecordTool(Scene&                   scene,
                                  std::string              label,
                                  std::vector<std::string> fields,
                                  Journal                  changes,
                                  std::vector<UUID>        ids,
                                  SceneSnapshot&           before,
                                  bool                     structural)
    {
        Step step;
        step.Label   = std::move(label);
        step.Fields  = std::move(fields);
        step.Changes = std::move(changes);
        if (step.Changes.empty())
        {
            step.After  = scene.Capture();
            step.Before = std::move(before);
            m_Patches.clear();
            if (m_TrackSnapshot)
                m_Current = step.After;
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
        step.AfterVersion  = m_NextVersion++;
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
            const auto& state = redo ? step.After : step.Before;
            scene.Restore(state);
            m_Patches.clear();
            if (m_TrackSnapshot)
                m_Current = state;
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
