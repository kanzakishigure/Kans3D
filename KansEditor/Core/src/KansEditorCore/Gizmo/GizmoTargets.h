#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <vector>
#include "KansEditorCore/Gizmo/TransformGizmo.h"
#include "Kans3D/Scene/Components/Components.h"
#include "Kans3D/Scene/Entity.h"

namespace Kans
{
    class Scene;
}

namespace Kans::Gizmo
{
    enum class PivotMode : uint8_t
    {
        Median, // The mean of the targets' world positions.
        Active  // The active (primary) entity.
    };

    // The pivot for a selection: its position by `mode`, oriented by `orientation` from the
    // active entity (or the first target).
    KANS_EDITOR_API Pivot SelectionPivot(const Scene&               scene,
                                         const std::vector<Entity>& targets,
                                         Entity                     active,
                                         PivotMode                  mode,
                                         Orientation                orientation,
                                         const View&                view);

    // Applies a gizmo delta to entities from the transforms they had when the drag began.
    // Translation moves every target; rotation and scale turn and scale their positions about
    // the pivot, and rotate or scale each target in its own frame, written back to its local
    // transform under its parent. Targets should not include each other's ancestors (children
    // follow their parents); see HierarchyPanel::TopMostSelected.
    class GizmoTargets
    {
    public:
        KANS_EDITOR_API void Begin(Scene& scene, const std::vector<Entity>& targets);
        KANS_EDITOR_API void Apply(const Delta& delta, bool scaleInFrame = false);
        // Every target back to its start transform, bit for bit.
        KANS_EDITOR_API void Restore();
        void Clear()
        {
            m_Targets.clear();
            m_Scene = nullptr;
        }
        KANS_EDITOR_API bool IsActive() const;

    private:
        struct Target
        {
            UUID               ID;
            TransformComponent Start;
            glm::mat4          World {1}, Parent {1};
        };
        Entity Resolve(const Target& target) const;
        Scene*              m_Scene = nullptr; // The viewport clears the drag before releasing its scene.
        std::vector<Target> m_Targets;
    };

    // Euler angles (TransformComponent's convention) of `rotation`, picked from the two
    // equivalent solutions and 2*pi turns to be nearest `reference`, so editing never jumps.
    glm::vec3 ContinuousEuler(const glm::quat& rotation, const glm::vec3& reference);
} // namespace Kans::Gizmo
