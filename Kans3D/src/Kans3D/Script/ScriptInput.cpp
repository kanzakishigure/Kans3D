#include "kspch.h"
#include "ScriptInput.h"
#include <bitset>
#include <GLFW/glfw3.h>
#include "Kans3D/Core/Input/Input.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/UI/UIInput.h"
#include "ScriptEngine.h"

namespace Kans::ScriptInput
{
    namespace
    {
        bool s_Quit = false;
        ScriptMouseFrame           s_Mouse;
        std::optional<std::string> s_SceneLoad;
        uint64_t                   s_Ticket   = 0;
        bool                       s_Activate = false;

        constexpr int MouseBase = 350, PadBase = 358, PadStride = 16;
        using Buttons = std::bitset<PadBase + 4 * PadStride>;
        struct Edges
        {
            Buttons        Down, Up;
            glm::vec2      Scroll {}, Delta {};
            std::u32string Text;
        };
        UIInputState             windowInput;
        bool                     supplied = false;
        std::optional<glm::vec2> previousPointer;
        Buttons                  held;
        Edges                    frame, pending;
        bool                     fixedStep = false, delivered = false, focused = true;
        uint32_t                 frameNumber = 0;
        int                      cursor = 0;
        bool                     allowCapture = true;
        glm::vec2                lastCursor {};
        std::array<Pad, 4>                 pads, previousPads;
        Buttons                            suppressed;
        std::array<std::array<bool, 4>, 4> blockedAxes {};
        bool                               baseline = false, simulatedLast = false, blocked = false;
        bool                               navigation = false, submit = false, back = false, stacked = false;
        GLFWwindow*                        previousWindow = nullptr;
        uint32_t                           ownership      = 0;
        GLFWwindow*              Window() { return static_cast<GLFWwindow*>(Input::GameNativeWindow()); }
        void                     Cursor(int mode)
        {
            if (mode == cursor || mode < 0 || mode > 2)
                return;
            cursor = mode;
            if (auto* window = Window())
            {
                glfwSetInputMode(window, GLFW_CURSOR, GLFW_CURSOR_NORMAL + mode);
                double x, y;
                glfwGetCursorPos(window, &x, &y);
                lastCursor = {float(x), float(y)};
            }
        }
        Pad Poll(int index)
        {
            Pad              pad;
            GLFWgamepadstate state {};
            if (!Window() || !glfwGetGamepadState(GLFW_JOYSTICK_1 + index, &state))
                return pad;
            pad.Connected = true;
            for (int i = 0; i <= GLFW_GAMEPAD_BUTTON_LAST; ++i)
                if (state.buttons[i])
                    pad.Buttons |= uint16_t(1u << i);
            pad.Left     = {state.axes[0], -state.axes[1]};
            pad.Right    = {state.axes[2], -state.axes[3]};
            pad.Triggers = {.5f * (1 + state.axes[4]), .5f * (1 + state.axes[5])};
            return pad;
        }
        Provider  provider = Poll;
        glm::vec2 Stick(glm::vec2 v)
        {
            float length = glm::length(v);
            return length <= .15f ? glm::vec2(0) : v * (glm::clamp((length - .15f) / .85f, 0.f, 1.f) / length);
        }
        int32_t KANS_SCRIPT_CALL MouseState(int32_t query, int32_t button, Scripting::Value* out) noexcept
        {
            if (!out)
                return -1;
            *out              = {};
            // Actions sample this frame even when the first callback is a fixed step.
            bool current = query >= 100;
            if (current)
                query -= 100;
            const auto& edges = fixedStep && !current ? pending : frame;
            glm::vec2   value {};
            switch (query)
            {
                case 16:
                    out->Integer = ownership;
                    break;
                case 14:
                    out->Integer = int32_t(frameNumber);
                    break;
                case 15:
                    out->Integer = fixedStep;
                    break;
                case 0:
                    value = s_Mouse.Position;
                    break;
                case 1:
                    value = edges.Delta;
                    break;
                case 2:
                    value = edges.Scroll;
                    break;
                case 3:
                case 4:
                case 5:
                    if (unsigned(button) >= 8)
                        return -1;
                    button += MouseBase;
                    [[fallthrough]];
                case 6:
                case 7:
                case 8:
                    if (unsigned(button) >= held.size())
                        return -1;
                    out->Integer = (query % 3 == 0 ? held : query % 3 == 1 ? edges.Down : edges.Up)[button];
                    break;
                case 9:
                    out->Integer = button < 0                         ? int64_t(edges.Text.size()) :
                                   size_t(button) < edges.Text.size() ? edges.Text[button] :
                                                                        0;
                    break;
                case 10:
                    if (allowCapture && focused && !frame.Down[size_t(KeyCode::Escape)])
                        Cursor(button);
                    out->Integer = cursor;
                    break;
                case 11:
                case 12:
                case 13:
                    if (unsigned(button) >= pads.size())
                        return -1;
                    value = query == 11 ? pads[button].Left : query == 12 ? pads[button].Right : pads[button].Triggers;
                    break;
                default:
                    return -1;
            }
            out->X = value.x;
            out->Y = value.y;
            return 1;
        }
        // 1: queued; 0: no scene is playing; -1: not a project-relative .kans path.
        int32_t KANS_SCRIPT_CALL LoadScene(const char* path) noexcept
        {
            try
            {
                if (!path)
                    return -1;
                const std::filesystem::path p = std::filesystem::u8path(path);
                if (p.empty() || p.is_absolute() || p.has_root_name() || p.has_root_directory() ||
                    p.extension() != ".kans")
                    return -1;
                for (const auto& part : p.lexically_normal())
                    if (part == "..")
                        return -1;
                if (!ScriptEngine::GetSceneContext())
                    return 0;
                RequestSceneLoad(path);
                return 1;
            }
            catch (...)
            {
                return -1;
            }
        }
    } // namespace

    bool CursorLocked() { return cursor == 2; }
    void AllowCursorCapture(bool allow)
    {
        allowCapture = allow;
        if (!allow)
            Cursor(0);
    }
    void EditorCursor(bool escape)
    {
        if (!cursor)
            return;
        if (escape)
            Cursor(0);
        // The editor's platform backend can restore its own cursor during a new frame.
        else if (auto* window = Window())
        {
            if (!glfwGetWindowAttrib(window, GLFW_FOCUSED))
                Cursor(0);
            else if (glfwGetInputMode(window, GLFW_CURSOR) != GLFW_CURSOR_NORMAL + cursor)
                glfwSetInputMode(window, GLFW_CURSOR, GLFW_CURSOR_NORMAL + cursor);
        }
    }
    void WindowEvent(Event& event) { windowInput.Feed(event); }

    void BeginUpdate(Scene& scene, float seconds)
    {
        // A play session has already mapped the game view and dispatched UI.
        if (supplied)
        {
            supplied    = false;
            windowInput = {};
            return;
        }
        auto* window = Window();
        if (!window)
            return;
        int width, height;
        glfwGetWindowSize(window, &width, &height);
        if (width <= 0 || height <= 0 || !glfwGetWindowAttrib(window, GLFW_FOCUSED))
        {
            windowInput             = {};
            windowInput.GameFocused = false;
            previousPointer.reset();
        }
        else
            windowInput.GameFocused = true;
        UIViewport view;
        view.Size   = {float(width), float(height)};
        auto pixels = scene.GetViewportSize();
        if (pixels.x && pixels.y && width > 0 && height > 0)
            view.Scale = glm::vec2(pixels) / view.Size;
        Prepare(windowInput);
        scene.UpdateUI(windowInput, view, seconds);
        Route(scene.UI());
        ScriptMouseFrame mouse;
        mouse.Position = view.Map(windowInput.Pointer);
        mouse.Delta    = mouse.Position - previousPointer.value_or(mouse.Position);
        if (windowInput.GameFocused)
            previousPointer = mouse.Position;
        mouse.Scroll  = windowInput.Scroll;
        mouse.Buttons = windowInput.Buttons;
        Frame(windowInput, mouse, scene.UI().IsPointerOverUI());
        supplied = false;
        windowInput.NextFrame();
    }

    void Suspend()
    {
        baseline = true;
        pending = frame = {};
        suppressed |= held;
        held.reset();
        previousPointer.reset();
        ++ownership;
    }

    void Prepare(UIInputState& input, const Pad* simulated)
    {
        auto window = Window();
        if (!simulated && window && !glfwGetWindowAttrib(window, GLFW_FOCUSED))
            input.GameFocused = false;
        if (simulatedLast != bool(simulated) || window != previousWindow)
        {
            previousPads = {};
            baseline     = !simulated;
            pending      = {};
            ++ownership;
        }
        previousWindow = window;
        simulatedLast  = bool(simulated);
        input.Baseline = !simulated && (baseline || !input.GameFocused);
        input.Sampled  = true;
        baseline       = !input.GameFocused;
        for (int slot = 0; slot < 4; ++slot)
        {
            auto& pad = input.Pads[slot];
            pad       = simulated ? (slot == 0 ? *simulated : Pad {}) : provider(slot);
            if (!pad.Connected)
                pad = {};
            pad.Left  = Stick(pad.Left);
            pad.Right = Stick(pad.Right);
            auto old  = previousPads[slot].Buttons;
            pad.Down |= pad.Buttons & ~old;
            pad.Up |= old & ~pad.Buttons;
            previousPads[slot] = pad;
            if (input.Baseline)
                pad.Down = pad.Up = 0;
        }
        if (input.Baseline && input.GameFocused)
        {
            input.KeyDown.clear();
            input.ButtonDown.fill(false);
            input.Typed.clear();
            input.Scroll = {};
        }
    }

    void Route(const UIContext& ui)
    {
        if (blocked != ui.BlockGame)
        {
            if (ui.BlockGame)
            {
                suppressed |= held;
                for (size_t index = 0; index < held.size(); ++index)
                    if (index < PadBase || (index - PadBase) % PadStride != 15)
                        held.reset(index);
                frame   = {};
                s_Mouse = ScriptMouseFrame {s_Mouse.Position};
                for (auto& pad : pads)
                    pad.Left = pad.Right = pad.Triggers = {};
            }
            pending = {};
            ++ownership;
        }
        blocked    = ui.BlockGame;
        stacked    = ui.TopScreen() != UUID(0);
        navigation = ui.ConsumedNavigation;
        submit     = ui.ConsumedSubmit;
        back       = ui.ConsumedBack;
    }

    void SetProvider(Provider value) { provider = value ? value : Poll; }
    bool Held(int key) { return unsigned(key) < MouseBase && held[key]; }
    void Fixed(bool active)
    {
        fixedStep = active;
        delivered |= active;
    }
    static void Sample(const UIInputState& input, ScriptMouseFrame mouse, bool overUI, const Pad* device)
    {
        if (!input.Sampled)
        {
            auto snapshot = input;
            Prepare(snapshot, device);
            Sample(snapshot, mouse, overUI, device);
            return;
        }
        ++frameNumber;
        supplied = true;
        if (delivered)
            pending = {};
        delivered = false;
        frame     = {};
        Buttons next;
        auto*   window = Window();
        focused        = device || (input.GameFocused && (!window || glfwGetWindowAttrib(window, GLFW_FOCUSED)));
        if (!focused)
        {
            pending = {};
            mouse   = {};
            Cursor(0);
        }
        else
        {
            auto*       scene    = ScriptEngine::GetSceneContext();
            const auto* focus    = scene ? &scene->UI().Focus() : nullptr;
            auto        instance = focus ? focus->Instance.lock() : nullptr;
            auto*       widget   = instance ? instance->Find(focus->Path) : nullptr;
            if (!widget || widget->Data.Type != UIWidgetType::InputField || !widget->Editing)
            {
                for (auto key : input.Keys)
                    if (int(key) < MouseBase)
                        next.set(size_t(key));
                for (auto key : input.KeyDown)
                    if (int(key) < MouseBase && (!held[size_t(key)] || input.KeyUp.count(key)))
                        frame.Down.set(size_t(key));
                for (auto key : input.KeyUp)
                    if (int(key) < MouseBase)
                        frame.Up.set(size_t(key));
                frame.Text = input.Typed;
            }
            if (input.KeyDown.count(KeyCode::Escape))
                Cursor(0);
            if (!device && cursor == 2 && window)
            {
                double x, y;
                glfwGetCursorPos(window, &x, &y);
                glm::vec2 position {float(x), float(y)};
                mouse.Delta = (position - lastCursor) * (scene ? scene->GetUIViewport().Scale : glm::vec2(1));
                lastCursor  = position;
            }
            if (overUI)
                mouse.Scroll = {};
            for (int i = 0; i < 8; ++i)
            {
                int  bit         = MouseBase + i;
                bool accepted    = held[bit] || (!overUI && input.ButtonDown[i]);
                next[bit]        = mouse.Buttons[i] && accepted;
                frame.Down[bit]  = !overUI && input.ButtonDown[i];
                frame.Up[bit]    = accepted && input.ButtonUp[i];
                mouse.Buttons[i] = next[bit];
            }
        }
        Buttons mask, connections;
        if (stacked)
        {
            if (navigation && !input.KeyDown.empty())
                for (auto code : {KeyCode::Tab, KeyCode::Up, KeyCode::Down, KeyCode::Left, KeyCode::Right})
                    if (input.KeyDown.count(code))
                        mask.set(size_t(code));
            if (submit)
            {
                mask.set(size_t(KeyCode::Enter));
                mask.set(size_t(KeyCode::KPEnter));
            }
            if (back)
                mask.set(size_t(KeyCode::Escape));
        }
        for (int i = 0; i < 4; ++i)
        {
            auto& pad              = pads[i];
            pad                    = focused ? input.Pads[i] : Pad {};
            int base               = PadBase + i * PadStride;
            connections[base + 15] = true;
            next[base + 15]        = pad.Connected;
            for (int j = 0; j < 15; ++j)
            {
                next[base + j] = (pad.Buttons & (1u << j)) != 0;
                frame.Down[base + j] = (pad.Down & (1u << j)) != 0;
                frame.Up[base + j]   = (pad.Up & (1u << j)) != 0;
                mask[base + j]       = (j == 0 && submit) || (j == 1 && back) || (j >= 11 && navigation);
            }
            auto&      axes      = blockedAxes[i];
            const bool resetAxes = blocked || input.Baseline;
            bool       usedStick = navigation && input.KeyDown.empty() && !(pad.Buttons >> 11) &&
                                   glm::max(std::abs(pad.Left.x), std::abs(pad.Left.y)) >= .55f;
            axes[0]              = (resetAxes || usedStick || axes[0]) && glm::length(pad.Left) >= .35f;
            axes[1]              = (resetAxes || axes[1]) && glm::length(pad.Right) >= .35f;
            if (resetAxes || axes[0])
                pad.Left = {};
            if (resetAxes || axes[1])
                pad.Right = {};
            for (int t = 0; t < 2; ++t)
            {
                axes[2 + t] = (resetAxes || axes[2 + t]) && pad.Triggers[t] >= .35f;
                if (resetAxes || axes[2 + t])
                    pad.Triggers[t] = 0;
            }
        }
        if (blocked)
        {
            mask  = ~connections;
            frame = pending = {};
            mouse           = ScriptMouseFrame {s_Mouse.Position};
        }
        if (input.Baseline && focused)
            mask |= next & ~connections;
        suppressed |= mask;
        frame.Down |= next & ~held;
        frame.Up |= held & ~next;
        frame.Down &= ~suppressed;
        frame.Up &= ~suppressed;
        suppressed &= next;
        next &= ~suppressed;
        held = next;
        SetMouse(mouse);
        // All fixed callbacks in this frame borrow the same accumulated edges.
        pending.Down |= frame.Down;
        pending.Up |= frame.Up;
        pending.Text += frame.Text;
        pending.Scroll += frame.Scroll;
        pending.Delta += frame.Delta;
    }
    void Frame(const UIInputState& input, ScriptMouseFrame mouse, bool overUI)
    {
        Sample(input, mouse, overUI, nullptr);
    }
    void GameFrame(const UIInputState& input, ScriptMouseFrame mouse, bool overUI, const Pad& pad)
    {
        Sample(input, mouse, overUI, &pad);
    }
    void SetMouse(const ScriptMouseFrame& mouse)
    {
        s_Mouse      = mouse;
        frame.Scroll = mouse.Scroll;
        frame.Delta  = mouse.Delta;
        for (int i = 0; i < 8; ++i)
            held[MouseBase + i] = mouse.Buttons[i];
    }
    const ScriptMouseFrame& Mouse() { return s_Mouse; }
    void RequestQuit() { s_Quit = true; }
    bool TakeQuit() { return std::exchange(s_Quit, false); }

    void                    Reset()
    {
        baseline    = baseline || (held << (held.size() - PadBase)).any() ||
                      std::any_of(previousPads.begin(), previousPads.end(), [](const Pad& p) {
                       return p.Buttons || p.Left != glm::vec2(0);
                      });
        blockedAxes = {};
        suppressed.reset();
        previousPads = {};
        blocked = navigation = submit = back = stacked = false;
        previousWindow                                 = Window();
        simulatedLast                                  = false;
        s_Quit = false;
        s_Ticket              = 0;
        allowCapture          = true;
        Cursor(0);
        supplied = false;
        previousPointer.reset();
        windowInput = {};
        held.reset();
        frame = pending = {};
        fixedStep = delivered = false;
        focused               = true;
        pads                  = {};
        s_Mouse               = {};
        s_SceneLoad.reset();
    }
    void RequestSceneLoad(std::string path)
    {
        s_Ticket    = 0;
        s_SceneLoad = std::move(path);
    }
    int QueueAsync(const char* path, uint64_t ticket, bool activate)
    {
        if (LoadScene(path) != 1)
            return 0;
        s_Ticket   = ticket;
        s_Activate = activate;
        return 1;
    }
    uint64_t Ticket() { return s_Ticket; }
    bool     Activated() { return s_Activate; }
    void     Control(uint64_t ticket, bool activate)
    {
        if (!ticket || ticket != s_Ticket)
            return;
        if (activate)
            s_Activate = true;
        else
        {
            s_SceneLoad.reset();
            s_Ticket = 0;
        }
    }
    std::optional<std::string> TakeSceneLoad()
    {
        auto r = std::move(s_SceneLoad);
        s_SceneLoad.reset();
        return r;
    }
    void Install(Scripting::NativeApi& api)
    {
        api.MouseState = &MouseState;
        api.LoadScene  = &LoadScene;
    }
} // namespace Kans::ScriptInput
