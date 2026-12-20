#pragma once
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/SceneSnapshot.h"
#include "PhysicsWorld.h"
namespace Kans
{
    // Reconstruct a private scene once. PhysX does not expose the contact
    // manifold/solver history through GetBodyState. Playback uses local keys.
    class RigidBake
    {
        Scene               Copy;
        Scope<PhysicsWorld> World;
        UUID                Target;
        double              FPS;
        uint64_t            Steps = 0;

    public:
        TimelineTransformTrack Track;
        RigidBake(Scene& source, UUID target, std::string binding, double fps) : Target(target), FPS(fps)
        {
            Copy.Restore(source.Capture());
            World                = CreateScope<PhysicsWorld>(Copy, source.GetPhysicsSettings());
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
                ++Steps;
            }
            World->WriteTransforms(1);
            auto e = Copy.GetEntityByUUID(Target);
            if (!e || !World->GetBodyState(Target))
                throw std::runtime_error("Missing rigid body in simulation copy");
            auto& tr = e.GetComponent<TransformComponent>();
            Track.Position.Keys.push_back({time, glm::vec4(tr.Position, 0)});
            Track.Rotation.Keys.push_back({time, glm::vec4(tr.Rotation, 0)});
        }
    };
} // namespace Kans
