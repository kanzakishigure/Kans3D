#pragma once
#include <cstdint>
#include <ostream>
#include "Kans3D/Core/Input/KeyCodes.h"

namespace Kans
{
    struct ViewportInput
    {
        enum class Action { Game, Editor, Stop, Pause, Release };
        struct Context
        {
            bool Playing, Simulating, OwnWindow, SceneCamera, Paused;
            bool Focused, Popup, Prompt, Text;

            bool ShowsGame() const { return Playing && !Simulating && !OwnWindow && SceneCamera; }
        };

        bool Owned = false;

        void Update(Context view, bool startOrResume, bool clicked)
        {
            Owned = view.ShowsGame() && !view.Paused && view.Focused && !view.Popup && !view.Prompt &&
                    !view.Text && (Owned || startOrResume || clicked);
        }

        Action Press(KeyCode key, bool control, bool shift) const
        {
            if (!Owned)
                return Action::Editor;
            if (key == KeyCode::P && control)
                return shift ? Action::Pause : Action::Stop;
            if (key == KeyCode::F1 && shift)
                return Action::Release;
            return Action::Game;
        }
    };
}
