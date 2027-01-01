#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <unordered_set>
#include "Kans3D/Renderer/View/RenderView.h"
#include "KansEditorCore/Gizmo/GizmoTargets.h"

namespace Kans::Gizmo
{
    // Coordinates increase to the right and up. In a top view up points towards -Z.
    struct Plane
    {
        bool                XZ  = false;
        const RenderCamera* Eye = nullptr;
        glm::vec2           Project(glm::vec3 p) const { return {p.x, XZ ? -p.z : p.y}; }
        glm::vec3           World(glm::vec2 p, float depth = 0) const
        {
            return XZ ? glm::vec3(p.x, depth, -p.y) : glm::vec3(p, depth);
        }
        glm::vec3 Normal() const { return World({}, 1); }
        float     Depth(glm::vec3 p) const { return XZ ? p.y : p.z; }
    };

    struct Frame2D
    {
        glm::vec2 Center {}, Pivot {};
        glm::mat2 Axes {1}; // Full width and height vectors. Parents can shear the result.
        glm::vec2 Extent() const { return .5f * (glm::abs(Axes[0]) + glm::abs(Axes[1])); }
        glm::vec2 At(glm::vec2 handle) const { return Center + Axes * handle; }
        KANS_EDITOR_API bool Touches(glm::vec2 a, glm::vec2 b, bool enclose) const;
    };

    KANS_EDITOR_API bool     HasFrame(Scene& scene, Entity entity);
    KANS_EDITOR_API Frame2D  ObjectFrame(Scene& scene, Entity entity, Plane plane, bool placing = false);
    void     IsolateLayer(Scene& scene, RenderView& view, uint32_t layer);
    KANS_EDITOR_API uint32_t OuterLayer(Scene& scene, Entity entity);
    KANS_EDITOR_API bool     CanTransform(Scene& scene, Entity entity);

    KANS_EDITOR_API Frame2D SelectionFrame(Scene& scene, const std::vector<Entity>& selection, Plane plane);
    KANS_EDITOR_API std::vector<Entity> PlanarObjects(Scene& scene, const std::unordered_set<UUID>& hidden);

    struct Snap2D
    {
        bool  PixelCells = false, Pixels = false, Neighbours = true, Grid = true, Enclose = false;
        float Cell(float step, float units) const { return PixelCells ? step / units : step; }
        float Step(float step, float units) const { return Pixels ? 1 / units : Grid ? Cell(step, units) : 0; }
    };

    struct SnapIndex
    {
        std::vector<float>   Lines[2];
        std::optional<float> Guide[2];
        KANS_EDITOR_API void
        Build(Scene& scene, const std::vector<Entity>& selection, Plane plane, const std::unordered_set<UUID>& hidden);
        KANS_EDITOR_API glm::vec2
        Move(const Frame2D& frame, glm::vec2 delta, float step, float tolerance, glm::bvec2 axes = {true, true});
        glm::vec2 Point(glm::vec2 point, float step, float tolerance);
    };

    enum class OrderChange
    {
        Back,
        Backward,
        Forward,
        Front
    };
    KANS_EDITOR_API void ChangeOrder(Scene&                          scene,
                                     const std::vector<Entity>&      selection,
                                     const std::unordered_set<UUID>& hidden,
                                     const RenderView&               view,
                                     OrderChange                     change);
    KANS_EDITOR_API void
    Arrange(Scene& scene, const std::vector<Entity>& selection, Plane plane, int axis, float anchor, bool distribute);

    enum class RectAction
    {
        None,
        Move,
        Rotate,
        Resize,
        Pivot
    };
    struct RectHit
    {
        RectAction Action = RectAction::None;
        glm::vec2  Handle {};
    };
    constexpr glm::vec2 RectHandles[] =
        {{-.5f, -.5f}, {0, -.5f}, {.5f, -.5f}, {.5f, 0}, {.5f, .5f}, {0, .5f}, {-.5f, .5f}, {-.5f, 0}};
    KANS_EDITOR_API RectHit HitRect(const Frame2D& frame, glm::vec2 point, float radius);

    class RectDrag
    {
    public:
        KANS_EDITOR_API void Begin(Scene&                     scene,
                                   const std::vector<Entity>& selection,
                                   Plane                      plane,
                                   Frame2D                    frame,
                                   RectHit                    hit,
                                   glm::vec2                  mouse);
        bool Active() const { return m_Hit.Action != RectAction::None; }
        KANS_EDITOR_API      std::string
        Update(glm::vec2 mouse, bool shift, bool alt, SnapIndex* snap, float step, float tolerance, float degrees);
        KANS_EDITOR_API void End(bool cancel);
        glm::vec2 PivotPosition() const { return m_Pivot; }

    private:
        struct Item
        {
            UUID                                   ID;
            TransformComponent                     Start;
            glm::mat4                              World, InverseParent;
            std::optional<SpriteRendererComponent> Sprite;
        };
        std::vector<Item> m_Items;
        GizmoTargets      m_Targets;
        Scene*            m_Scene = nullptr;
        Plane             m_Plane;
        Frame2D           m_Frame;
        RectHit           m_Hit;
        glm::vec2         m_Mouse {}, m_Pivot {};
    };
} // namespace Kans::Gizmo
