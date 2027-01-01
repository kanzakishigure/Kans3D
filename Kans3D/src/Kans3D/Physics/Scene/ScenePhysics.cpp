#include "kspch.h"
#include <cmath>
#include "Kans3D/Core/Debug/ApplicationFrameProfile.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Physics/PhysicsWorld.h"
#include "Kans3D/Physics/TwoD/PhysicsWorld2D.h"
#include "Kans3D/Renderer/Drawing/DebugDraw.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Script/ScriptEngine.h"
namespace Kans
{
    const PhysicsSettings& Scene::GetPhysicsSettings() const
    {
        return m_PhysicsWorld ? m_PhysicsWorld->GetSettings() : KansFileSystem::GetProjectPhysicsSettings();
    }
    const PhysicsStatistics& Scene::GetPhysicsStatistics() const
    {
        return m_PhysicsWorld ? m_PhysicsWorld->GetStatistics() : *m_EditorPhysicsStatistics;
    }
    void Scene::ReportSecondaryDrop(Entity owner, double seconds, float rate)
    {
        const bool first = GetPhysicsStatistics().SecondaryDroppedTime == 0;
        if (m_PhysicsWorld)
            m_PhysicsWorld->CountSecondaryDroppedTime(seconds);
        else
            m_EditorPhysicsStatistics->SecondaryDroppedTime += seconds;
        if (!first || !Log::GetCoreLogger() || !Log::GetCoreLogger()->should_log(spdlog::level::warn))
            return;
        std::string_view name = "Entity";
        if (owner.HasComponent<TagComponent>())
            name = owner.GetComponent<TagComponent>().Tag;
        CORE_WARN("Secondary motion dropped {} steps ({} seconds) for '{}' ({}). More components may exceed the "
                  "substep limit.",
                  std::round(seconds * std::clamp(rate, 1.f, 1000.f)),
                  seconds,
                  name,
                  uint64_t(owner.GetUUID()));
    }
    DebugDraw& Scene::GetDebugDraw() const { return m_RenderWorld->Debug; }
    double     Scene::GetPhysicsInterpolationAlpha() const
    {
        return m_PhysicsAccumulator / GetPhysicsSettings().FixedTimeStep;
    }
    void Scene::OnPhysicsPrefabChanged(entt::registry&, entt::entity handle)
    {
        if (m_SuppressNotifications || m_PhysicsWritingTransforms || m_ReconcilingPrefab)
            return;
        const auto* owned = m_Registry.try_get<PrefabOwnedComponent>(handle);
        const auto* link  = m_Registry.try_get<PrefabInstanceComponent>(handle);
        if (!owned && !(link && link->Authored))
            return;
        if (m_DeferredPrefabNodes.count(handle))
            return;
        auto owner = owned ? GetEntityByUUID(owned->Instance) : Entity {};
        if ((link && link->Authored) || (owner && owner.HasComponent<PrefabInstanceComponent>() &&
                                         owner.GetComponent<PrefabInstanceComponent>().Authored))
            m_DeferredPrefabNodes.insert(handle);
        else
            m_CapturePrefabNodes.insert(handle);
    }
    void Scene::OnPhysicsJointRemoved(entt::registry&, entt::entity handle)
    {
        if (m_Registry.all_of<IDComponent>(handle))
        {
            if (m_PhysicsWorld)
                m_PhysicsWorld->NotifyJointRemoved(m_Registry.get<IDComponent>(handle).ID);
            if (m_IKPreviewPhysics)
                m_IKPreviewPhysics->NotifyJointRemoved(m_Registry.get<IDComponent>(handle).ID);
        }
    }
    void Scene::OnPhysicsComponentChanged(entt::registry& registry, entt::entity handle)
    {
        if (m_SuppressNotifications || m_PhysicsWritingTransforms)
            return;
        if (m_PhysicsWorld)
            m_PhysicsWorld->NotifyTopologyChanged({handle, this});
        if (m_IKPreviewPhysics)
            m_IKPreviewPhysics->NotifyTopologyChanged({handle, this});
        OnPhysicsPrefabChanged(registry, handle);
    }
    void Scene::OnPhysicsHierarchyChanged(entt::registry& registry, entt::entity handle)
    {
        if (m_SuppressNotifications || m_PhysicsWritingTransforms)
            return;
        if (m_PhysicsWorld)
            m_PhysicsWorld->NotifyTopologyChanged({handle, this}, true);
        if (m_IKPreviewPhysics)
            m_IKPreviewPhysics->NotifyTopologyChanged({handle, this}, true);
        OnPhysicsPrefabChanged(registry, handle);
    }
    void Scene::OnPhysicsBodyOwnershipChanged(entt::registry& registry, entt::entity handle)
    {
        if (m_SuppressNotifications || m_PhysicsWritingTransforms)
            return;
        if (m_PhysicsWorld)
            m_PhysicsWorld->NotifyBodyOwnershipChanged({handle, this});
        if (m_IKPreviewPhysics)
            m_IKPreviewPhysics->NotifyBodyOwnershipChanged({handle, this});
        OnPhysicsPrefabChanged(registry, handle);
    }
    void Scene::OnPhysicsMeshChanged(entt::registry& registry, entt::entity handle)
    {
        if (m_SuppressNotifications || m_PhysicsWritingTransforms)
            return;
        if (m_PhysicsWorld)
            m_PhysicsWorld->NotifyMeshSourceChanged({handle, this});
        if (m_IKPreviewPhysics)
            m_IKPreviewPhysics->NotifyMeshSourceChanged({handle, this});
        OnPhysicsPrefabChanged(registry, handle);
    }
    void Scene::OnPhysicsTransformChanged(entt::registry&, entt::entity handle)
    {
        if (!m_SuppressNotifications && !m_PhysicsWritingTransforms)
        {
            if (m_PhysicsWorld)
                m_PhysicsWorld->NotifyTransformChanged({handle, this});
            if (m_IKPreviewPhysics)
                m_IKPreviewPhysics->NotifyTransformChanged({handle, this});
        }
    }
    void Scene::DispatchFixedUpdate(double dt) { ScriptEngine::OnFixedUpdate(*this, float(dt)); }
    void Scene::OnRuntimeSingleStep()
    {
        if (!m_PhysicsWorld)
            return;
        m_PhysicsSingleStep = true;
        OnUpdate(TimeStep(float(GetPhysicsSettings().FixedTimeStep)));
        m_PhysicsSingleStep = false;
    }
    void Scene::UpdatePhysics(double seconds)
    {
        KANS_PROFILE_SCOPE("Scene fixed-step loop");
        if (!m_PhysicsWorld)
            return;
        GetDebugDraw().BeginFrame();
        m_PhysicsWorld->SynchronizeChanges();
        SynchronizePhysics2D();
        const auto&  settings = GetPhysicsSettings();
        const double step     = settings.FixedTimeStep;
        if (m_PhysicsSingleStep)
        {
            DispatchFixedUpdate(step);
            m_PhysicsWorld->Step(step);
            if (m_PhysicsWorld2D)
                m_PhysicsWorld2D->Step(float(step));
            KANS_FRAME_STAT(++ProfileFixedSteps();)
            m_PhysicsWorld->WriteTransforms(1);
            if (m_PhysicsWorld2D)
                m_PhysicsWorld2D->WriteTransforms(1);
        }
        else if (!m_PhysicsPaused)
        {
            if (std::isfinite(seconds) && seconds > 0)
                m_PhysicsAccumulator += seconds;
            uint32_t count = 0;
            // Render dt enters as float. Bound rounding at the step boundary without
            // changing the duration passed to PhysX or accumulating an extra step.
            const double epsilon = step * 1e-5;
            while (m_PhysicsAccumulator + epsilon >= step && count < settings.MaxSubStepsPerFrame)
            {
                DispatchFixedUpdate(step);
                m_PhysicsWorld->Step(step);
                if (m_PhysicsWorld2D)
                    m_PhysicsWorld2D->Step(float(step));
                m_PhysicsAccumulator = std::max(0., m_PhysicsAccumulator - step);
                ++count;
            }
            KANS_FRAME_STAT(ProfileFixedSteps() += count;)
            if (m_PhysicsAccumulator + epsilon >= step)
            {
                const auto dropped   = std::floor((m_PhysicsAccumulator + epsilon) / step) * step;
                m_PhysicsAccumulator = std::max(0., m_PhysicsAccumulator - dropped);
                m_PhysicsWorld->CountDroppedTime(dropped);
            }
            m_PhysicsWorld->WriteTransforms(float(GetPhysicsInterpolationAlpha()));
            if (m_PhysicsWorld2D)
                m_PhysicsWorld2D->WriteTransforms(float(GetPhysicsInterpolationAlpha()));
        }
        if (m_PhysicsWorld2D)
            m_PhysicsWorld2D->Draw();
        m_PhysicsWorld->Draw(GetDebugDraw(), settings.DebugDraw | m_PhysicsDebugView);
    }
} // namespace Kans
