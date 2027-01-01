#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <utility>
#include <glm/glm.hpp>
#include "Kans3D/Renderer/Camera/Camera.h"

namespace Kans
{
    // Scene view camera orbiting a focus point. Navigation functions take mouse
    // deltas in pixels and times in seconds; the input mapping lives in the
    // editor's viewport. Rotation is yaw (around +Y) then pitch.
    struct Bounds;
    class SceneCamera;
    class EditorCamera : public Camera
    {
    public:
        enum class View
        {
            Perspective,
            Top,
            Bottom,
            Front,
            Back,
            Right,
            Left,
        };

        static constexpr float MinFlySpeed = 0.1f, MaxFlySpeed = 500.0f;

        // What navigation changes: enough to put the camera back exactly (the editor keeps it per scene).
        struct State
        {
            glm::vec3 Focus {0.0f};
            float     Distance = 10.0f, Yaw = 0.0f, Pitch = 0.0f; // Yaw and pitch in radians.
            float     FlySpeed     = 5.0f;
            bool      Orthographic = false;
        };

        explicit KANS_EDITOR_API
        EditorCamera(float verticalFovDegrees = 45.0f, float nearClip = 0.05f, float farClip = 5000.0f);

        KANS_EDITOR_API void SetViewportSize(uint32_t width, uint32_t height);

        // Rotates around the focus point.
        KANS_EDITOR_API void Orbit(glm::vec2 delta);
        // Rotates in place; the focus point moves with the view.
        KANS_EDITOR_API void Look(glm::vec2 delta);
        // Slides the view so the point under the cursor follows it.
        KANS_EDITOR_API void Pan(glm::vec2 delta);
        // Moves toward (positive) or away from the focus; pushes the focus forward
        // when it gets too close.
        KANS_EDITOR_API void  Dolly(float steps);
        KANS_EDITOR_API void  SetPlane(bool xz);
        KANS_EDITOR_API void  ZoomAt(glm::vec2 pixel, float steps, float pixelsPerUnit);
        KANS_EDITOR_API float UnitsPerPixel() const;
        // Moves by `direction` (x right, y up, z forward) at the fly speed.
        KANS_EDITOR_API void Fly(const glm::vec3& direction, float seconds);
        // Frames a sphere.
        KANS_EDITOR_API void Focus(const glm::vec3& center, float radius);
        // Axis views are orthographic; Perspective returns to a perspective three-quarter view.
        KANS_EDITOR_API void SetView(View view);
        KANS_EDITOR_API void SetOrthographic(bool orthographic);
        // Adopts an externally edited view matrix, keeping the focus distance.
        KANS_EDITOR_API void SetViewMatrix(const glm::mat4& view);
        KANS_EDITOR_API void AlignPose(const glm::mat4& world, const Bounds& bounds, SceneCamera* projection);
        // Turns around the focus to a yaw and pitch (radians; pitch is clamped short of straight up/down).
        KANS_EDITOR_API void SetRotation(float yaw, float pitch);
        float GetYaw() const { return m_Yaw; }
        float GetPitch() const { return m_Pitch; }
        // The yaw and pitch SetView uses for a view.
        static KANS_EDITOR_API std::pair<float, float> ViewAngles(View view);

        bool             IsOrthographic() const { return m_Orthographic; }
        const glm::mat4& GetViewMatrix() const { return m_View; }
        glm::mat4        GetViewProjection() const { return m_ProjectionMatrix * m_View; }
        KANS_EDITOR_API glm::vec3 GetPosition() const;
        glm::vec3        GetFocus() const { return m_Focus; }
        float            GetDistance() const { return m_Distance; }
        KANS_EDITOR_API glm::vec3 Forward() const;
        KANS_EDITOR_API glm::vec3 Right() const;
        KANS_EDITOR_API glm::vec3 Up() const;
        float            GetFlySpeed() const { return m_FlySpeed; }
        KANS_EDITOR_API void      SetFlySpeed(float speed);
        float            GetVerticalFov() const { return m_Fov; }
        State            GetState() const { return {m_Focus, m_Distance, m_Yaw, m_Pitch, m_FlySpeed, m_Orthographic}; }
        // Distance, pitch and fly speed are clamped as navigation clamps them; a state with a
        // non-finite value changes nothing and returns false.
        KANS_EDITOR_API bool SetState(const State& state);
        // World-space origin and unit direction of the ray through a viewport
        // pixel (top-left origin).
        KANS_EDITOR_API std::pair<glm::vec3, glm::vec3> ScreenRay(glm::vec2 pixel) const;

    private:
        KANS_EDITOR_API void UpdateView();
        KANS_EDITOR_API void UpdateProjection();

        float     m_Fov, m_Near, m_Far; // Vertical field of view in radians.
        uint32_t  m_Width = 1280, m_Height = 720;
        bool      m_Orthographic = false;
        glm::vec3 m_Focus {0.0f};
        float     m_Distance = 10.0f;
        float     m_Yaw = 0.0f, m_Pitch = 0.0f; // Radians.
        float     m_FlySpeed = 5.0f;           // Units per second.
        glm::mat4 m_View {1.0f};
    };
} // namespace Kans
