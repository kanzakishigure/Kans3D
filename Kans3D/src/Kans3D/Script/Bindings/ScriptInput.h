#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <array>
#include <optional>
#include <string>
#include <glm/glm.hpp>
#include "Kans3D/UI/UIInput.h"
#include "Kans3D/Script/Interop/ScriptInterop.h"

namespace Kans
{
    class Event;
    class Scene;
    class UIContext;
    struct UIInputState;
    // The mouse as scripts see it this frame. Positions are game-view pixels (Y down, origin at the
    // view's top-left); Delta is the change since the previous frame; Scroll is this frame's wheel
    // (Y: vertical, X: horizontal); Buttons follow MouseButton (0 left, 1 right, 2 middle).
    struct ScriptMouseFrame
    {
        glm::vec2           Position {0}, Delta {0}, Scroll {0};
        std::array<bool, 8> Buttons {};
    };

    // Script input and requests that wait for the end of the frame. The play session (or a host)
    // feeds one mouse frame per update before scripts run.
    namespace ScriptInput
    {
        using Pad = UIPad;
        void Prepare(UIInputState&, const Pad* simulated = nullptr);
        void Suspend();
        void Route(const UIContext&);
        using Provider = Pad (*)(int);
        void                    SetProvider(Provider);
        void                    WindowEvent(Event&);
        KANS_API void           EditorCursor(bool escape);
        KANS_API bool           CursorLocked();
        KANS_API void           AllowCursorCapture(bool allow);
        void                    BeginUpdate(Scene&, float seconds);
        KANS_API void           Frame(const UIInputState&, ScriptMouseFrame, bool overUI);
        void                    GameFrame(const UIInputState&, ScriptMouseFrame, bool overUI, const Pad&);
        bool                    Held(int key);
        void                    Fixed(bool active);
        void                    SetMouse(const ScriptMouseFrame&);
        const ScriptMouseFrame& Mouse();
        // Clears the mouse frame and a pending scene load (play starts and stops).
        void Reset();
        void RequestQuit();
        KANS_API bool TakeQuit();
        // SceneManager.Load: the scene to switch to once this frame ends. A later request in the same
        // frame replaces an earlier one (the last call wins).
        void                       RequestSceneLoad(std::string path);
        KANS_API std::optional<std::string> TakeSceneLoad();
        int                        QueueAsync(const char* path, uint64_t ticket, bool activate);
        uint64_t                   Ticket();
        void                       Control(uint64_t ticket, bool activate);
        bool                       Activated();
        void                       Install(Scripting::NativeApi&);
    } // namespace ScriptInput
} // namespace Kans
