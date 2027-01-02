#include "kspch.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Scene/Entity.h"
namespace Kans
{
    bool Scene::IsEntityActive(Entity e) const
    {
        for (auto current = e; current; current = GetParent(current))
            if (current.HasComponent<ActiveComponent>() && !current.GetComponent<ActiveComponent>().Active)
                return false;
        return bool(e);
    }
    void Scene::SetEntityActive(Entity e, bool active)
    {
        if (!e)
            return;
        if (e.HasComponent<ActiveComponent>())
        {
            if (e.GetComponent<ActiveComponent>().Active == active)
                return;
            e.PatchComponent<ActiveComponent>([&](auto& c) { c.Active = active; });
        }
        else
            e.AddComponent<ActiveComponent>(ActiveComponent {active});
        if (!active)
        {
            // A pool may disable and enable a whole hierarchy between two ticks.
            auto clear = [&](auto& self, Entity node) -> void {
                if (node.HasComponent<TrailComponent>())
                {
                    auto& trail = node.GetComponent<TrailComponent>();
                    trail.History.clear();
                    trail.Recording = false;
                }
                for (auto child : GetChildren(node))
                    self(self, child);
            };
            clear(clear, e);
        }
        ScriptEngine::HierarchyChanged(*this);
    }
    bool Scene::PrepareTimeline(Entity owner)
    {
        auto loadRequests = TrackLoadRequests();
        if (!owner || !owner.HasComponent<TimelinePlayerComponent>())
            return false;
        auto& c = owner.GetComponent<TimelinePlayerComponent>();
        if (c.Player)
            return true;
        std::map<AssetID, Ref<const TimelineAsset>> children;
        if (!c.Source && m_PrefabAssets && c.Timeline.IsValid())
        {
            auto loaded = m_PrefabAssets->Load<TimelineAsset>(c.Timeline);
            if (auto source = std::get_if<Ref<const TimelineAsset>>(&loaded))
            {
                auto valid = ValidateTimelineTree((*source)->GetData(), c.Timeline, [&](AssetID id) {
                    auto& asset = children[id];
                    if (!asset)
                    {
                        auto child = m_PrefabAssets->Load<TimelineAsset>(id);
                        if (auto value = std::get_if<Ref<const TimelineAsset>>(&child))
                            asset = *value;
                    }
                    return asset;
                });
                if (auto error = std::get_if<AssetError>(&valid))
                {
                    CORE_ERROR("{}", error->Message);
                    return false;
                }
                c.Source = *source;
            }
        }
        if (!c.Source)
            return false;
        c.Player = CreateRef<TimelinePlayer>(*this, owner.GetUUID(), c.Source);
        c.Player->Timelines = std::move(children);
        return true;
    }
    TimelineAudioStats Scene::GetTimelineAudioStats() const
    {
        TimelineAudioStats stats;
        for (auto h : m_Registry.view<TimelinePlayerComponent>())
            if (const auto& player = m_Registry.get<TimelinePlayerComponent>(h).Player)
            {
                const auto current = player->GetAudioStats();
                stats.ActiveVoices += current.ActiveVoices;
                if (std::abs(current.DriftSeconds) > std::abs(stats.DriftSeconds))
                    stats.DriftSeconds = current.DriftSeconds;
            }
        return stats;
    }

    glm::vec4 Scene::TimelineFade() const
    {
        for (auto it = m_TimelineFades.rbegin(); it != m_TimelineFades.rend(); ++it)
            if (auto fade = it->lock())
                return *fade;
        return glm::vec4(0);
    }
    void Scene::UpdateTimelines(double seconds)
    {
        auto loadRequests = TrackLoadRequests();
        KANS_PROFILE_SCOPE("Scene timeline");
        // Evaluation can instantiate prefabs and mutate ECS storage. Iterate stable UUIDs.
        std::vector<UUID> owners;
        for (auto h : m_Registry.view<TimelinePlayerComponent>())
            owners.push_back(m_Registry.get<IDComponent>(h).ID);
        for (auto id : owners)
            if (auto e = GetEntityByUUID(id); e && PrepareTimeline(e))
            {
                auto player = e.GetComponent<TimelinePlayerComponent>().Player;
                player->Advance(seconds);
            }
    }
} // namespace Kans
