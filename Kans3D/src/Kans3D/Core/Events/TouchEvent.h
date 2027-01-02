#pragma once
#include "MouseEvent.h"

namespace Kans
{
    // UI and world picking share one pointer. Windows designates one primary contact
    // for its lifetime, including when another finger touches the screen.
    struct TouchEvent
    {
        enum class Phase
        {
            Press,
            Move,
            Release
        };
        Phase Action;
        float X, Y;
        bool  Primary;

        template<typename Dispatch>
        bool Send(Dispatch&& dispatch) const
        {
            if (!Primary)
                return false;
            MouseMoveEvent move(X, Y);
            dispatch(move);
            if (Action == Phase::Move)
                return move.Handled;
            if (Action == Phase::Press)
            {
                MouseButtonPressedEvent down(MouseButton(0));
                dispatch(down);
                return down.Handled;
            }
            MouseButtonReleasedEvent up(MouseButton(0));
            dispatch(up);
            return up.Handled;
        }
    };
} // namespace Kans
