#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <array>
#include <cmath>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>
#include <glm/glm.hpp>
#include "Kans3D/Core/Input/KeyCodes.h"
namespace Kans
{
    class Event;
    struct UICompositionEvent
    {
        enum class Kind
        {
            Start,
            Update,
            Commit,
            End
        };
        Kind           Action;
        std::u32string Text;
        size_t         Cursor = 0;
    };
    // Each focused field receives a fresh queue. A retired window cannot feed its successor.
    struct UIInputMethod
    {
        virtual ~UIInputMethod()                                                     = default;
        virtual void                    Position(glm::vec2 bottom, glm::vec4 bounds) = 0;
        std::vector<UICompositionEvent> Events;
        std::string                     Preedit;
        uint32_t                        Cursor = 0;
        bool                            Active = false;
        void*                           Window = nullptr;
    };
    std::shared_ptr<UIInputMethod> OpenInputMethod(void* window, bool desktop);
    std::u32string                 UIFromUTF16(std::u16string_view text);
    inline glm::vec4               UISafeBounds(glm::vec2 pixels, glm::vec4 insets)
    {
        for (int i = 0; i < 4; ++i)
            insets[i] = std::isfinite(insets[i]) ? glm::clamp(insets[i], 0.f, pixels[i % 2]) : 0.f;
        auto start = glm::vec2(insets);
        return {start, glm::max(start, pixels - glm::vec2(insets.z, insets.w))};
    }
    // Application coordinates are Y-down. Scale converts viewport units to rendered pixels (e.g. DPI).
    struct UIViewport
    {
        glm::vec2 Origin {0}, Size {1}, Scale {1};
        void*     Window  = nullptr; // GLFWwindow, absent for tools and simulation.
        bool      Desktop = false;
        glm::vec4 SafeInsets {0}; // Left, top, right, bottom in rendered pixels.
        glm::vec2 Pixels() const { return Size * Scale; }
        glm::vec2 Map(glm::vec2 point) const { return (point - Origin) * Scale; }
        bool      Contains(glm::vec2 point) const
        {
            auto p = Map(point);
            return p.x >= 0 && p.y >= 0 && p.x < Pixels().x && p.y < Pixels().y;
        }
    };
    struct UIPad
    {
        bool      Connected = false;
        uint16_t  Buttons   = 0;
        glm::vec2 Left {}, Right {}, Triggers {};
        uint16_t  Down = 0, Up = 0;
    };
    struct UIInputState
    {
        glm::vec2 Pointer {0}, Scroll {0}; // Pointer is already in game-view pixels unless Process gets a viewport.
        bool      PointerInside = true;
        bool      GameFocused = true;
        std::array<bool, 8> ButtonDown {}, ButtonUp {}, Buttons {};
        std::set<KeyCode>   KeyDown, KeyUp, Keys;
        std::u32string      Typed;
        bool                Shift = false, Control = false, Alt = false, Super = false;
        // Applications can fill these from a gamepad. Keyboard maps to the same intents in UIContext.
        bool Up = false, Down = false, Left = false, Right = false, Submit = false, Cancel = false;
        std::array<UIPad, 4> Pads {};
        bool                 Sampled = false, Baseline = false;
        void                 Modifiers();
        KANS_API void        Feed(Event&);
        // Keep held state and modifiers while clearing per-frame edges/deltas/intents.
        KANS_API void NextFrame();
    };
} // namespace Kans
