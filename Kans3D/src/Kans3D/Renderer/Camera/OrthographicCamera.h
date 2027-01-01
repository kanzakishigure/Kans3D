#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <glm/glm.hpp>
namespace Kans
{
    struct OrthographicCameraBounds
    {
        float Left, Right;
        float Bottom, Top;
        float GetWidth() { return Right - Left; }
        float GetHeight() { return Top - Bottom; }
    };

    class OrthographicCamera
    {
    public:
        KANS_API OrthographicCamera(float left, float right, float bottom, float top);

        KANS_API void SetProjection(float left, float right, float bottom, float top);

        const glm::vec3& GetPosition() { return m_Position; }
        void             SetPosition(glm::vec3 position)
        {
            m_Position = position;
            RecalculateViewMatrix();
        }

        float GetRotation() const { return m_Rotation; }
        void  SetRotation(float rotation)
        {
            m_Rotation = rotation;
            RecalculateViewMatrix();
        }

        const glm::mat4& GetProjectionMatrix() const { return m_ProjectionMatrix; }
        const glm::mat4& GetViewMatrix() const { return m_ViewMatrix; }
        const glm::mat4& GetViewProjectionMatrtix() const { return m_ViewProjectionMatrtix; }

    private:
        KANS_API void RecalculateViewMatrix();

    private:
        glm::mat4 m_ProjectionMatrix;
        glm::mat4 m_ViewMatrix;
        glm::mat4 m_ViewProjectionMatrtix;

        glm::vec3 m_Position = {0.0f, 0.0f, 0.0f};
        float     m_Rotation = 0.0f;
    };
} // namespace Kans