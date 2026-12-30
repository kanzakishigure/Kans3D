#pragma once
#include "Kans3D/Animation/Scene/SpriteFigure.h"
#include "Kans3D/Animation/SpriteRig.h"

namespace Kans
{
    struct SpriteBones
    {
        enum class Drag
        {
            None,
            Start,
            End,
            Part
        };
        Drag                         Handle    = Drag::None;
        uint32_t                     DragJoint = 0;
        bool                         Open  = false;
        uint64_t                     Frame = 0;
        uint32_t                     Joint = 0, Point = 0;
        int                          Spacing = 16, Tool = 0;
        float                        Radius = 24, Weight = 1, Zoom = 0;
        glm::vec2                    Pan {};
        std::map<std::string, float> Turns;
        std::string                  Shape;
    };
} // namespace Kans
