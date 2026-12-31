#include "kspch.h"
#include "Kans3D/Tiles/TileCollision.h"
#include <list>
#include <map>
#include <set>
#include <box2d/box2d.h>
#include <box2d/constants.h>
#include <box2d/math_functions.h>
#include "Kans3D/Asset/Importer/Build/ImportWorkers.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Asset/Runtime/TextureBlocks.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Renderer/Drawing/DebugDraw.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "PhysicsComponents2D.h"
#include "PhysicsWorld2D.h"
#include "ShapeGeometry2D.h"

namespace Kans
{
    namespace
    {
        using V = glm::vec2;
        V      Vec(b2Vec2 v) { return {v.x, v.y}; }
        b2Vec2 B(V v) { return {v.x, v.y}; }
        bool   Finite(V v) { return std::isfinite(v.x) && std::isfinite(v.y); }
        float  Cross(V a, V b) { return a.x * b.y - a.y * b.x; }
        float  Angle(b2Rot q) { return std::atan2(q.s, q.c); }
        float  Difference(float a, float b) { return std::remainder(a - b, 6.28318530718f); }

        // Box2D allows completion on enqueue or finish. Group outstanding independent
        // jobs at the first fence, keeping contexts alive until their caller returns.
        struct Jobs
        {
            struct Job
            {
                b2TaskCallbackFcn* Run;
                void*              Context;
            };
            Job          Pending[B2_MAX_TASKS];
            size_t       Count = 0;
            static void* Enqueue(b2TaskCallbackFcn* task, void* context, void* user)
            {
                auto& self = *static_cast<Jobs*>(user);
                if (self.Count == B2_MAX_TASKS)
                    Finish(user, user);
                self.Pending[self.Count++] = {task, context};
                return user;
            }
            static void Finish(void*, void* user)
            {
                auto& self = *static_cast<Jobs*>(user);
                if (!self.Count)
                    return;
                // Use the engine's existing pool. Its try-lock fallback also handles nested work.
                RunImportJobs(self.Count, self.Pending, [](void* list, size_t index) {
                    auto job = static_cast<Job*>(list)[index];
                    job.Run(job.Context);
                });
                self.Count = 0;
            }
        };
        float Mix(float a, uint64_t x, float b, uint64_t y)
        {
            switch (PhysicsCombineMode(x > y ? x : y))
            {
                case PhysicsCombineMode::Minimum:
                    return a < b ? a : b;
                case PhysicsCombineMode::Maximum:
                    return a > b ? a : b;
                case PhysicsCombineMode::Multiply:
                    return a * b;
                default:
                    return (a + b) * .5f;
            }
        }
    } // namespace
    struct PhysicsWorld2D::Impl
    {
        Scene&            Owner;
        PhysicsSettings2D Settings;
        Jobs              Tasks;
        b2WorldId         World {};
        bool              Dirty = true;
        explicit Impl(Scene& scene) : Owner(scene), Settings(KansFileSystem::Physics2D())
        {
            auto def                = b2DefaultWorldDef();
            def.gravity             = B(Settings.Gravity);
            def.frictionCallback    = [](float a, uint64_t x, float b, uint64_t y) { return Mix(a, x & 3, b, y & 3); };
            def.restitutionCallback = [](float a, uint64_t x, float b, uint64_t y) {
                return Mix(a, x >> 2, b, y >> 2);
            };
            def.workerCount     = 1 + int(std::clamp(scene.GetPhysicsSettings().WorkerThreads, 0u, ImportWorkerCount));
            def.enqueueTask     = Jobs::Enqueue;
            def.finishTask      = Jobs::Finish;
            def.userTaskContext = &Tasks;
            World               = b2CreateWorld(&def);
            if (B2_IS_NULL(World))
            {
                CORE_ERROR("Cannot start Box2D. All {} scene slots are in use", B2_MAX_WORLDS);
                return;
            }
            b2World_SetPreSolveCallback(World, PreSolve, Continuous, this);
            Observe(true);
        }
        ~Impl()
        {
            if (B2_IS_NON_NULL(World))
            {
                Observe(false);
                b2DestroyWorld(World);
            }
        }
        void Changed(entt::registry& registry, entt::entity handle)
        {
            Dirty = true;
            if (auto* id = registry.try_get<IDComponent>(handle))
                ChangedEntities.insert(id->ID);
        }
        void TopologyChanged() { Dirty = true; }
        void SpriteChanged(entt::registry& registry, entt::entity handle)
        {
            const auto* box     = registry.try_get<BoxCollider2DComponent>(handle);
            const auto* polygon = registry.try_get<PolygonCollider2DComponent>(handle);
            if ((box && box->PerFrame) || (polygon && polygon->PerFrame))
                Changed(registry, handle);
        }
        void Observe(bool connect)
        {
            auto& r     = Owner.m_Registry;
            auto  watch = [&](auto signal, bool topology) {
                if (topology)
                {
                    if (connect)
                        signal.template connect<&Impl::TopologyChanged>(this);
                    else
                        signal.template disconnect<&Impl::TopologyChanged>(this);
                    return;
                }
                if (connect)
                    signal.template connect<&Impl::Changed>(this);
                else
                    signal.template disconnect<&Impl::Changed>(this);
            };
            auto component = [&](auto* type) {
                using T                 = std::remove_pointer_t<decltype(type)>;
                constexpr bool topology = std::is_same_v<T, RelationshipComponent> ||
                                          std::is_same_v<T, ActiveComponent> || std::is_same_v<T, Joint2DComponent>;
                watch(r.on_construct<T>(), topology);
                watch(r.on_update<T>(), topology);
                watch(r.on_destroy<T>(), topology);
            };
            auto sprite = [&](auto signal) {
                if (connect)
                    signal.template connect<&Impl::SpriteChanged>(this);
                else
                    signal.template disconnect<&Impl::SpriteChanged>(this);
            };
            sprite(r.on_construct<SpriteRendererComponent>());
            sprite(r.on_destroy<SpriteRendererComponent>());
            ForPhysics2D(component);
            watch(r.on_construct<TilemapComponent>(), false);
            watch(r.on_destroy<TilemapComponent>(), false);
            component(static_cast<ActiveComponent*>(nullptr));
            component(static_cast<RelationshipComponent*>(nullptr));
        }
        int       Y() const { return Settings.XZ ? 2 : 1; }
        V         Project(glm::vec4 point) const { return {point.x, point[Y()]}; }
        V         Position(const glm::mat4& matrix) const { return Project(matrix[3]); }
        float     Rotation(const glm::mat4& matrix) const { return std::atan2(matrix[0][Y()], matrix[0][0]); }
        glm::mat4 Plane(V p, float angle) const
        {
            glm::vec3 shift(0);
            shift.x    = p.x;
            shift[Y()] = p.y;
            return glm::rotate(
                glm::translate(glm::mat4(1), shift), angle, Settings.XZ ? glm::vec3(0, -1, 0) : glm::vec3(0, 0, 1));
        }
#include "Bodies.inl"
#include "Character.inl"
#include "Contacts.inl"
#include "Effects.inl"
    };
    void Scene::SynchronizePhysics2D()
    {
        bool        needed   = !m_Registry.view<TilemapComponent>().empty();
        const auto& registry = m_Registry;
        ForPhysics2D([&](auto* type) {
            using T = std::remove_pointer_t<decltype(type)>;
            if (!needed)
            {
                needed = !registry.storage<T>().empty();
            }
        });
        if (!needed)
        {
            m_PhysicsWorld2D.reset();
            return;
        }
        if (!m_PhysicsWorld2D)
            m_PhysicsWorld2D = std::make_unique<PhysicsWorld2D>(*this);
        m_PhysicsWorld2D->Synchronize();
    }
    PhysicsWorld2D* PhysicsWorld2D::For(Scene& scene, bool syncTiles)
    {
        if (!scene.GetPhysicsWorld())
            return nullptr;
        auto* world = scene.GetPhysicsWorld2D();
        if (!world)
            scene.SynchronizePhysics2D();
        else if (syncTiles || world->m->Dirty)
            world->Synchronize();
        return scene.GetPhysicsWorld2D();
    }
    PhysicsWorld2D::PhysicsWorld2D(Scene& owner) : m(std::make_unique<Impl>(owner)) {}
    PhysicsWorld2D::~PhysicsWorld2D() = default;
    float    PhysicsWorld2D::SolverMilliseconds() const { return b2World_GetProfile(m->World).step; }
    size_t   PhysicsWorld2D::Bytes() const { return b2World_GetCounters(m->World).byteCount; }
    size_t   PhysicsWorld2D::ShapeCount() const { return m->Fixtures.size(); }
    bool     PhysicsWorld2D::IsAwake(uint64_t id) const
    {
        auto* body = m->Find(id);
        return body && b2Body_IsAwake(body->Handle);
    }
    uint64_t PhysicsWorld2D::MassUpdates() const { return m->MassUpdates; }
    uint64_t PhysicsWorld2D::StateHash() const { return b2World_GetStateHash(m->World); }
    void     PhysicsWorld2D::Synchronize()
    {
        if (B2_IS_NULL(m->World))
            return;
        if (m->Dirty)
            m->Rebuild();
        else
            m->SyncTiles();
    }
    void PhysicsWorld2D::RetireSceneEntities()
    {
        auto& pairs = m->Previous;
        pairs.erase(std::remove_if(pairs.begin(),
                                   pairs.end(),
                                   [&](const Contact2D& pair) {
                                       if (!m->Find(pair.A) || !m->Find(pair.B))
                                           return true;
                                       for (int i = 0; i < pair.Points; ++i)
                                           if (!m->Owner.GetEntityByUUID(pair.Contacts[i].ColliderA) ||
                                               !m->Owner.GetEntityByUUID(pair.Contacts[i].ColliderB))
                                               return true;
                                       return false;
                                   }),
                    pairs.end());
        for (auto* body : m->Order)
            if (body->State.Platform && !m->Find(body->State.Platform))
                body->State = {};
    }
    void PhysicsWorld2D::Step(float dt)
    {
        if (B2_IS_NULL(m->World) || !(dt > 0))
            return;
        Synchronize();
        m->Prepare(dt);
        m->ApplyAreas();
        b2World_Step(m->World, dt, 4);
        m->AdvanceCharacters(dt);
        m->Finish(dt);
        m->Events(OnEvent);
    }
    void PhysicsWorld2D::WriteTransforms(float alpha) { m->Write(alpha); }
#include "Queries.inl"
    void PhysicsWorld2D::Draw() { m->Debug(); }
} // namespace Kans
