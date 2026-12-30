#pragma once
#include "Kans3D/Scene/Components/Components.h"

namespace Kans
{
    template<class Segment>
    void DrawVolumeShell(const VolumeComponent& p, glm::mat4 matrix, Segment segment)
    {
        if (p.Shape == VolumeShape::Global)
            return;
        for (bool outer : {false, true})
        {
            float fade = outer ? p.BlendDistance : 0;
            if (outer && fade <= 0)
                break;
            if (p.Shape == VolumeShape::Box)
            {
                // The outside distance is Euclidean. Offset the faces in world
                // metres and join their outlines with quarter circles at corners.
                for (int i = 0; i < 8; ++i)
                {
                    glm::vec3 corner(matrix[3]);
                    glm::vec3 axes[3], offsets[3];
                    for (int j = 0; j < 3; ++j)
                    {
                        const glm::vec3 axis = (i & (1 << j) ? 1.f : -1.f) * glm::vec3(matrix[j]);
                        float length = glm::length(axis);
                        if (length <= 0)
                            return;
                        axes[j] = axis * p.HalfExtents[j];
                        offsets[j] = axis * (fade / length);
                        corner += axes[j];
                    }
                    for (int j = 0; j < 3; ++j)
                    {
                        auto a = offsets[(j + 1) % 3];
                        auto b = offsets[(j + 2) % 3];
                        if (i & (1 << j))
                        {
                            auto adjacent = corner - 2.f * axes[j];
                            segment(corner + a, adjacent + a, outer);
                            if (outer)
                                segment(corner + b, adjacent + b, true);
                        }
                        if (!outer)
                            continue;
                        auto last = corner + a;
                        for (int step = 1; step <= 8; ++step)
                        {
                            float angle = step * 1.57079633f / 8;
                            auto next = corner + a * std::cos(angle) + b * std::sin(angle);
                            segment(last, next, true);
                            last = next;
                        }
                    }
                }
            }
            else
                for (int axis = 0; axis < 3; ++axis)
                {
                    glm::vec3 last {};
                    for (int i = 0; i <= 48; ++i)
                    {
                        float angle = i * 6.2831853f / 48;
                        glm::vec3 v(matrix[3]);
                        v[axis] += (p.Radius + fade) * std::cos(angle);
                        v[(axis + 1) % 3] += (p.Radius + fade) * std::sin(angle);
                        if (i)
                            segment(last, v, outer);
                        last = v;
                    }
                }
        }
    }
}
