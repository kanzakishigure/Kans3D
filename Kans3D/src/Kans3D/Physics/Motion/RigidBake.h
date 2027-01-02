#pragma once
#include <cstdio>
#include <map>
#include <set>
#include "Kans3D/Core/Log/Log.h"
#include <cmath>
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Serialization/SceneSnapshot.h"
#include "Kans3D/Physics/PhysicsWorld.h"
namespace Kans
{
    // Reconstruct a private scene once. PhysX does not expose the contact
    // manifold/solver history through GetBodyState. Playback uses local keys.
    class RigidBake
    {
        struct Diagnostic
        {
            UUID        Source, Body;
            std::string Message;
        };

        Scene                   Copy;
        Scope<PhysicsWorld>     World;
        PhysicsSubscription     Contacts;
        std::set<UUID>          Dependencies;
        std::vector<Diagnostic> Errors;
        size_t                  Checked = 0;
        std::optional<size_t>   SupportError;
        UUID                    Target;
        double                  FPS;
        uint64_t                Steps = 0;

        void FindDependencies()
        {
            // An invalid joint might never reach the solver. Follow its authored endpoints,
            // including the implicit first body, and never connect through the world anchor.
            std::map<UUID, std::vector<UUID>> links;
            for (auto h : Copy.m_Registry.view<JointComponent>())
            {
                Entity joint {h, &Copy};
                if (!Copy.IsEntityActive(joint))
                    continue;
                const auto& settings = joint.GetComponent<JointComponent>();
                UUID        a        = settings.BodyA;
                if (!uint64_t(a))
                    for (auto e = joint; e; e = Copy.GetParent(e))
                        if (e.HasComponent<RigidBodyComponent>())
                        {
                            a = e.GetUUID();
                            break;
                        }
                for (UUID body : {a, settings.BodyB})
                    if (uint64_t(body))
                    {
                        links[body].push_back(joint.GetUUID());
                        links[joint.GetUUID()].push_back(body);
                    }
            }
            std::vector<UUID> pending {Target};
            while (!pending.empty())
            {
                const auto id = pending.back();
                pending.pop_back();
                if (!Dependencies.insert(id).second)
                    continue;
                if (auto found = links.find(id); found != links.end())
                    pending.insert(pending.end(), found->second.begin(), found->second.end());
                if (auto e = Copy.GetEntityByUUID(id))
                    if (auto parent = Copy.GetParent(e))
                        pending.push_back(parent.GetUUID());
            }
        }

        Entity BodyOf(Entity source) const
        {
            if (source &&
                (source.HasComponent<BoxColliderComponent>() || source.HasComponent<SphereColliderComponent>() ||
                 source.HasComponent<CapsuleColliderComponent>() || source.HasComponent<MeshColliderComponent>()))
                for (auto e = source; e; e = Copy.GetParent(e))
                    if (e.HasComponent<RigidBodyComponent>() || e.HasComponent<CharacterControllerComponent>())
                        return e;
            return source;
        }

        void WatchSupports()
        {
            // A body can start carrying the load long after its diagnostic was issued.
            Contacts = World->OnCollision([this](const PhysicsPairEvent& pair) {
                const bool loadA = Dependencies.count(pair.BodyA) != 0;
                const bool loadB = Dependencies.count(pair.BodyB) != 0;
                if (loadA == loadB || pair.Phase == PhysicsEventPhase::Exit)
                    return;
                const UUID support = loadA ? pair.BodyB : pair.BodyA;
                const auto load    = Copy.GetEntityByUUID(loadA ? pair.BodyA : pair.BodyB);
                if (!load || !load.HasComponent<RigidBodyComponent>())
                    return;
                const auto gravity =
                    World->GetSettings().Gravity * load.GetComponent<RigidBodyComponent>().GravityScale;
                const auto impulse = loadA ? pair.TotalImpulse : -pair.TotalImpulse;
                if (glm::dot(impulse, gravity) < 0)
                    for (size_t i = 0; i < Errors.size(); ++i)
                        if (Errors[i].Body == support)
                        {
                            SupportError = i;
                            break;
                        }
            });
        }

        bool MissingFloor(const Diagnostic& error) const
        {
            // A missing triangle mesh cannot produce contacts. Only infer support if the
            // load actually touches its authored origin on a colliding layer.
            auto source = Copy.GetEntityByUUID(error.Source);
            if (!source || !source.HasComponent<MeshColliderComponent>())
                return false;
            auto owner  = Copy.GetEntityByUUID(error.Body);
            auto target = Copy.GetEntityByUUID(Target);
            if (!owner || !target || !target.HasComponent<RigidBodyComponent>() ||
                (owner.HasComponent<RigidBodyComponent>() &&
                 owner.GetComponent<RigidBodyComponent>().Type == RigidBodyType::Dynamic))
                return false;
            const auto& mesh  = source.GetComponent<MeshColliderComponent>();
            const auto& body  = target.GetComponent<RigidBodyComponent>();
            const auto  state = World->GetBodyState(error.Body);
            const auto  layer = mesh.Layer.value_or(
                owner.HasComponent<RigidBodyComponent>() ? owner.GetComponent<RigidBodyComponent>().Layer : 0);
            if (mesh.IsTrigger || mesh.Convex || !state || state->ShapeCount ||
                !World->GetSettings().LayersCollide(body.Layer, layer))
                return false;
            QueryFilter filter;
            filter.Triggers     = QueryTriggerInteraction::Ignore;
            filter.IgnoreEntity = error.Body;
            filter.LayerMask    = World->GetSettings().CollisionMatrix[layer];
            const auto origin   = Physics::TransformShape(mesh.Shape.Offset, Copy.GetWorldTransform(source)).Position;
            const auto gravity  = World->GetSettings().Gravity * body.GravityScale;
            BoundedRaycastHit hit;
            if (!World->RaycastBounded(origin, -gravity, .001f, filter, &hit, 1))
                return false;
            const auto load = BodyOf(Copy.GetEntityByUUID(hit.ColliderEntity));
            return load && Dependencies.count(load.GetUUID());
        }

        std::string Name(UUID id) const
        {
            auto e = Copy.GetEntityByUUID(id);
            if (e && e.HasComponent<TagComponent>() && !e.GetComponent<TagComponent>().Tag.empty())
                return e.GetComponent<TagComponent>().Tag;
            return std::to_string(uint64_t(id));
        }

        [[noreturn]] void Refuse(const Diagnostic& error) const
        {
            auto reason = "Cannot bake '" + Name(Target) + "'";
            if (error.Source != Target)
                reason += " due to an error on '" + Name(error.Source) + "'";
            throw std::runtime_error(reason + " (" + error.Message + ")");
        }

        void RecordError(UUID id, const std::string& message)
        {
            if (Errors.empty())
            {
                FindDependencies();
                if (World)
                    WatchSupports();
            }
            const auto owner = BodyOf(Copy.GetEntityByUUID(id));
            Errors.push_back({id, owner ? owner.GetUUID() : id, message});
        }

        void CheckSimulation()
        {
            if (SupportError)
                Refuse(Errors[*SupportError]);
            while (Checked < Errors.size())
            {
                const auto& error = Errors[Checked];
                if (!uint64_t(error.Source) || Dependencies.count(error.Source) || Dependencies.count(error.Body) ||
                    MissingFloor(error))
                    Refuse(error);
                const auto& logger = Log::GetCoreLogger();
                if (logger && logger->should_log(spdlog::level::warn))
                    CORE_WARN("Baking '{}' despite an unrelated physics error on '{}' ({})",
                              Name(Target),
                              Name(error.Source),
                              error.Message);
                else if (!logger)
                    std::fprintf(stderr,
                                 "Warning while baking '%s' about an unrelated physics error on '%s' (%s)\n",
                                 Name(Target).c_str(),
                                 Name(error.Source).c_str(),
                                 error.Message.c_str());
                ++Checked;
            }
        }

    public:
        TimelineTransformTrack Track;
        RigidBake(Scene& source, UUID target, std::string binding, double fps) : Target(target), FPS(fps)
        {
            Copy.SetPrefabAssetManager(source.GetAssetManager());
            Copy.Restore(source.Capture());
            Copy.m_EditorPhysicsStatistics = source.m_EditorPhysicsStatistics;
            World                          = CreateScope<PhysicsWorld>(
                Copy, source.GetPhysicsSettings(), [this](UUID id, const auto& message) { RecordError(id, message); });
            if (!Errors.empty())
                WatchSupports();
            CheckSimulation();
            Track.Binding        = std::move(binding);
            Track.Relative       = false;
            Track.SimulationBake = true;
        }
        void Next()
        {
            const double time = Track.Position.Keys.size() / FPS;
            const double dt   = World->GetSettings().FixedTimeStep;
            // Absolute time avoids accumulating editor jitter or dropping steps on a hitch.
            while ((Steps + 1) * dt <= time + dt * 1e-6)
            {
                World->Step(dt);
                CheckSimulation();
                ++Steps;
            }
            World->WriteTransforms(1);
            auto e = Copy.GetEntityByUUID(Target);
            if (!e || !World->GetBodyState(Target))
                throw std::runtime_error("Missing rigid body in simulation copy");
            auto& tr = e.GetComponent<TransformComponent>();
            AppendPose(Track, time, tr);
        }
        static glm::vec3 ClosestRotation(glm::vec3 angles, glm::vec3 previous)
        {
            auto unwrap = [&](glm::vec3 candidate) {
                for (int axis = 0; axis < 3; ++axis)
                    candidate[axis] =
                        previous[axis] + std::remainder(candidate[axis] - previous[axis], glm::two_pi<float>());
                return candidate;
            };
            const float pi      = glm::pi<float>();
            const auto  direct  = unwrap(angles);
            const auto  flipped = unwrap({angles.x + pi, pi - angles.y, angles.z + pi});
            return glm::distance(flipped, previous) < glm::distance(direct, previous) ? flipped : direct;
        }
        static void AppendPose(TimelineTransformTrack& track, double time, const TransformComponent& tr)
        {
            track.Position.Keys.push_back({time, glm::vec4(tr.Position, 0)});
            auto rotation = tr.Rotation;
            if (!track.Rotation.Keys.empty())
                rotation = ClosestRotation(rotation, glm::vec3(track.Rotation.Keys.back().Value));
            track.Rotation.Keys.push_back({time, glm::vec4(rotation, 0)});
        }
    };
} // namespace Kans
