using System;
using System.Text;

namespace Kans
{
    public enum KeyCode
    {
        // From glfw3.h
        Space = 32,
        Apostrophe = 39, /* ' */
        Comma = 44, /* , */
        Minus = 45, /* - */
        Period = 46, /* . */
        Slash = 47, /* / */

        D0 = 48, /* 0 */
        D1 = 49, /* 1 */
        D2 = 50, /* 2 */
        D3 = 51, /* 3 */
        D4 = 52, /* 4 */
        D5 = 53, /* 5 */
        D6 = 54, /* 6 */
        D7 = 55, /* 7 */
        D8 = 56, /* 8 */
        D9 = 57, /* 9 */

        Semicolon = 59, /* ; */
        Equal = 61, /* = */

        A = 65,
        B = 66,
        C = 67,
        D = 68,
        E = 69,
        F = 70,
        G = 71,
        H = 72,
        I = 73,
        J = 74,
        K = 75,
        L = 76,
        M = 77,
        N = 78,
        O = 79,
        P = 80,
        Q = 81,
        R = 82,
        S = 83,
        T = 84,
        U = 85,
        V = 86,
        W = 87,
        X = 88,
        Y = 89,
        Z = 90,

        LeftBracket = 91,  /* [ */
        Backslash = 92,  /* \ */
        RightBracket = 93,  /* ] */
        GraveAccent = 96,  /* ` */

        World1 = 161, /* non-US #1 */
        World2 = 162, /* non-US #2 */

        /* Function keys */
        Escape = 256,
        Enter = 257,
        Tab = 258,
        Backspace = 259,
        Insert = 260,
        Delete = 261,
        Right = 262,
        Left = 263,
        Down = 264,
        Up = 265,
        PageUp = 266,
        PageDown = 267,
        Home = 268,
        End = 269,
        CapsLock = 280,
        ScrollLock = 281,
        NumLock = 282,
        PrintScreen = 283,
        Pause = 284,
        F1 = 290,
        F2 = 291,
        F3 = 292,
        F4 = 293,
        F5 = 294,
        F6 = 295,
        F7 = 296,
        F8 = 297,
        F9 = 298,
        F10 = 299,
        F11 = 300,
        F12 = 301,
        F13 = 302,
        F14 = 303,
        F15 = 304,
        F16 = 305,
        F17 = 306,
        F18 = 307,
        F19 = 308,
        F20 = 309,
        F21 = 310,
        F22 = 311,
        F23 = 312,
        F24 = 313,
        F25 = 314,

        /* Keypad */
        KP0 = 320,
        KP1 = 321,
        KP2 = 322,
        KP3 = 323,
        KP4 = 324,
        KP5 = 325,
        KP6 = 326,
        KP7 = 327,
        KP8 = 328,
        KP9 = 329,
        KPDecimal = 330,
        KPDivide = 331,
        KPMultiply = 332,
        KPSubtract = 333,
        KPAdd = 334,
        KPEnter = 335,
        KPEqual = 336,

        LeftShift = 340,
        LeftControl = 341,
        LeftAlt = 342,
        LeftSuper = 343,
        RightShift = 344,
        RightControl = 345,
        RightAlt = 346,
        RightSuper = 347,
        Menu = 348
    };
    public enum MouseButton
    {
        Left = 0,
        Right = 1,
        Middle = 2,
        Button3 = 3,
        Button4 = 4,
        Button5 = 5,
        Button6 = 6,
        Button7 = 7
    }
    public enum CursorMode { Visible, Hidden, Locked }
    public enum GamepadButton { A, B, X, Y, LeftBumper, RightBumper, Back, Start, Guide, LeftStick, RightStick, Up, Right, Down, Left }
    /// <summary>Index 0 through 3. Sticks have a radial dead zone of 0.15 and positive Y points up. Triggers run from zero to one.</summary>
    public readonly struct Gamepad
    {
        public int Index { get; }
        public Gamepad(int index)
        {
            if ((uint)index >= 4) throw new ArgumentOutOfRangeException(nameof(index), "Choose a gamepad slot from 0 to 3.");
            Index = index;
        }
        private bool State(int query, int button) => Input.Query(query, 358 + Index * 16 + button) != 0;
        public bool Connected => State(6, 15);
        public bool ConnectedThisFrame => State(7, 15);
        public bool DisconnectedThisFrame => State(8, 15);
        public bool Held(GamepadButton button) => State(6, (int)button);
        public bool Pressed(GamepadButton button) => State(7, (int)button);
        public bool Released(GamepadButton button) => State(8, (int)button);
        public Vector2 LeftStick => Input.Mouse(11, Index);
        public Vector2 RightStick => Input.Mouse(12, Index);
        public Vector2 Triggers => Input.Mouse(13, Index);
    }
    static public class Input
    {
        private static readonly Signal<Gamepad> connected = new(), disconnected = new();

        /// <summary>Raised on the play thread when a pad becomes available.</summary>
        public static event Action<Gamepad> GamepadConnected
        {
            add => connected.Add(value);
            remove => connected.Remove(value);
        }
        /// <summary>Raised when a pad is removed. Its index identifies the vacated slot.</summary>
        public static event Action<Gamepad> GamepadDisconnected
        {
            add => disconnected.Add(value);
            remove => disconnected.Remove(value);
        }
        /// <summary>Waits for the first connection, returning the pad on the play thread.</summary>
        public static System.Threading.Tasks.Task<Gamepad> GamepadConnectedAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen<Gamepad>(h => GamepadConnected += h, h => GamepadConnected -= h, token);
        /// <summary>Waits for the first disconnection, returning the vacated slot.</summary>
        public static System.Threading.Tasks.Task<Gamepad> GamepadDisconnectedAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen<Gamepad>(h => GamepadDisconnected += h, h => GamepadDisconnected -= h, token);

        internal static void DispatchConnections()
        {
            if (!connected.Any && !disconnected.Any) return;
            for (int i=0;i<4;i++)
            {
                var pad = new Gamepad(i);
                if (pad.ConnectedThisFrame) connected.Invoke(pad);
                if (pad.DisconnectedThisFrame) disconnected.Invoke(pad);
            }
        }
        internal static unsafe int Query(int query, int button)
        {
            Interop.PropertyValue v = default;
            return InternalCalls.Api.MouseState(query, button, &v) > 0 ? (int)v.Integer : 0;
        }
        public static CursorMode Cursor { get => (CursorMode)Query(10,-1); set => Query(10,(int)value); }
        public static bool WasKeyPressed(KeyCode key) => Query(7,(int)key) != 0;
        public static bool WasKeyReleased(KeyCode key) => Query(8,(int)key) != 0;
        public static bool WasMouseButtonPressed(MouseButton button) => Query(4,(int)button) != 0;
        public static bool WasMouseButtonReleased(MouseButton button) => Query(5,(int)button) != 0;
        public static string Text
        {
            get
            {
                int count = Query(9,-1);
                if (count == 0) return string.Empty;
                var result = new StringBuilder(count);
                for (int i=0;i<count;i++) result.Append(char.ConvertFromUtf32(Query(9,i)));
                return result.ToString();
            }
        }
        public static bool IsKeyPressed(KeyCode keycode) => InternalCalls.Input_IsKeyPressed(keycode);

        // The mouse over the game view this frame: position in game-view pixels (origin top-left,
        // Y down), the movement since the previous frame, and this frame's wheel (Y vertical,
        // X horizontal). All zero outside play.
        public static Vector2 MousePosition => Mouse(0);
        public static Vector2 MouseDelta => Mouse(1);
        public static Vector2 MouseScroll => Mouse(2);
        public static unsafe bool IsMouseButtonPressed(MouseButton button)
        {
            Interop.PropertyValue value = default;
            return InternalCalls.Api.MouseState(3, (int)button, &value) > 0 && value.Integer != 0;
        }
        internal static unsafe Vector2 Mouse(int query, int index = 0)
        {
            Interop.PropertyValue value = default;
            return InternalCalls.Api.MouseState(query, index, &value) > 0 ? new Vector2(value.X, value.Y) : new Vector2(0, 0);
        }
    }
}
