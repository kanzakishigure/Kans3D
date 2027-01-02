using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
using System.Text.Json;

namespace Kans;

public enum InputValueType { Button, Axis, Vector2 }
public enum InputControl { Key, Mouse, Gamepad, LeftStick, RightStick, LeftTrigger, RightTrigger, MouseDelta, Scroll }

public readonly record struct InputBinding(InputControl Control, int Code, Vector2 Scale, float DeadZone = 0, int Pad = 0)
{
    internal Vector2 Sample(int phase, bool current = false)
    {
        int offset = current ? 100 : 0;
        Vector2 raw;
        switch (Control)
        {
            case InputControl.Key:
                raw = new Vector2(Input.Query(offset + 6 + phase, Code));
                break;
            case InputControl.Mouse:
                raw = new Vector2(Input.Query(offset + 3 + phase, Code));
                break;
            case InputControl.Gamepad:
                raw = new Vector2(Input.Query(offset + 6 + phase, 358 + Pad * 16 + Code));
                break;
            default:
                if (phase != 0) return default;
                var pad = new Gamepad(Pad);
                raw = Control switch
                {
                    InputControl.LeftStick => pad.LeftStick,
                    InputControl.RightStick => pad.RightStick,
                    InputControl.LeftTrigger => new Vector2(pad.Triggers.X),
                    InputControl.RightTrigger => new Vector2(pad.Triggers.Y),
                    InputControl.MouseDelta => Input.Mouse(offset + 1),
                    InputControl.Scroll => Input.Mouse(offset + 2),
                    _ => default
                };
                if (DeadZone > 0)
                {
                    float magnitude = Control is InputControl.LeftTrigger or InputControl.RightTrigger ? raw.X : raw.Length();
                    if (magnitude <= DeadZone) return default;
                    raw *= (magnitude - DeadZone) / ((1 - DeadZone) * magnitude);
                }
                break;
        }
        return raw * Scale;
    }
}

/// <summary>Analogue button bindings press at a processed magnitude of 0.5 and
/// release at or below 0.4. The action stays held while any binding is active.</summary>
public sealed class InputAction
{
    private readonly List<InputBinding> bindings = new();
    // Sample live actions even on frames where no script reads them.
    private static readonly List<WeakReference<InputAction>> actions = new();
    private readonly List<bool> active = new();
    private int sampledFrame, ownership;
    // The host advances this generation on every Play transition, even before the first update.
    private int generation;
    private bool sampled, held, pressed, released, fixedPressed, fixedReleased, delivered;

    private void ResetSample()
    {
        generation = UI.Generation;
        sampled = held = pressed = released = fixedPressed = fixedReleased = delivered = false;
        for (int i = 0; i < active.Count; ++i) active[i] = false;
    }

    internal static string Mapping(string name)
    {
        string? match = null;
        foreach (var reference in actions)
        {
            if (!reference.TryGetTarget(out var action) || action.Name != name) continue;
            string json = action.ToJson();
            if (match != null && match != json) return "{}";
            match = json;
        }
        return match ?? "{}";
    }

    internal static void ResetState()
    {
        foreach (var reference in actions)
        {
            if (!reference.TryGetTarget(out var action)) continue;
            action.ResetSample();
        }
    }

    internal static void Advance(bool fixedStep)
    {
        if (actions.Count == 0) return;
        int frame = Input.Query(14, 0);
        for (int i = actions.Count - 1; i >= 0; --i)
        {
            if (!actions[i].TryGetTarget(out var action))
            {
                actions[i] = actions[^1];
                actions.RemoveAt(actions.Count - 1);
                continue;
            }
            if (fixedStep && action.delivered)
                action.fixedPressed = action.fixedReleased = false;
            action.SampleFrame(frame, fixedStep);
        }
    }

    private void SampleFrame(int frame, bool fixedStep)
    {
        int currentOwner = Input.Query(16, 0);
        if (generation != UI.Generation || ownership != currentOwner)
        {
            ownership = currentOwner;
            ResetSample();
        }
        if (!sampled || frame != sampledFrame)
        {
            if (delivered) fixedPressed = fixedReleased = false;
            delivered = false;
            bool wasHeld = false, nowHeld = false, tap = false, uninterrupted = false;
            for (int i = 0; i < bindings.Count; ++i)
            {
                var binding = bindings[i];
                bool previous = active[i];
                var value = binding.Sample(0, true);
                bool next;
                if (binding.Control <= InputControl.Gamepad)
                {
                    bool down = binding.Sample(1, true) != default;
                    bool up = binding.Sample(2, true) != default;
                    next = value != default;
                    if (!sampled) previous = up && (!down || next) || next && !down;
                    tap |= down && up;
                    uninterrupted |= previous && next && !up;
                }
                else
                {
                    float magnitude = value.Length();
                    next = previous ? magnitude > .4f : magnitude >= .5f;
                    uninterrupted |= previous && next;
                }
                active[i] = next;
                wasHeld |= previous;
                nowHeld |= next;
            }
            held = nowHeld;
            pressed = !wasHeld && (nowHeld || tap);
            released = !nowHeld && (wasHeld || tap);
            if (wasHeld && nowHeld && tap && !uninterrupted) pressed = released = true;
            fixedPressed |= pressed;
            fixedReleased |= released;
            sampled = true;
            sampledFrame = frame;
        }
        delivered |= fixedStep;
    }

    private bool State(int phase)
    {
        bool fixedStep = Input.Query(15, 0) != 0;
        SampleFrame(Input.Query(14, 0), fixedStep);
        if (phase == 0) return held;
        return phase == 1 ? (fixedStep ? fixedPressed : pressed) : (fixedStep ? fixedReleased : released);
    }

    public string Name { get; }
    public InputValueType Type { get; }
    public IReadOnlyList<InputBinding> Bindings => bindings;
    public InputAction(string name, InputValueType type = InputValueType.Button) => (Name, Type) = (name, type);
    private static InputBinding Validate(InputBinding b)
    {
        if ((uint)b.Pad > 3 || !(b.DeadZone >= 0 && b.DeadZone < 1) ||
            !float.IsFinite(b.Scale.X) || !float.IsFinite(b.Scale.Y) ||
            (uint)b.Control > (uint)InputControl.Scroll ||
            (uint)b.Code >= (b.Control switch { InputControl.Key => 350u, InputControl.Mouse => 8u, InputControl.Gamepad => 15u, _ => 1u }))
            throw new ArgumentOutOfRangeException(nameof(b), "Check the control code, pad slot (0–3), finite scale and dead zone (0 inclusive to 1 exclusive).");
        return b;
    }
    public InputAction Bind(InputBinding binding)
    {
        bindings.Add(Validate(binding));
        active.Add(false);
        if (bindings.Count == 1) actions.Add(new(this));
        sampled = false;
        return this;
    }
    public InputAction Bind(KeyCode key) => Bind(new InputBinding(InputControl.Key,(int)key,Vector2.UnitX));
    public InputAction Bind(MouseButton button) => Bind(new InputBinding(InputControl.Mouse,(int)button,Vector2.UnitX));
    public InputAction Bind(GamepadButton button, int pad = 0) => Bind(new InputBinding(InputControl.Gamepad,(int)button,Vector2.UnitX,0,pad));
    public InputAction Composite(KeyCode left, KeyCode right, KeyCode down, KeyCode up) =>
        Bind(new InputBinding(InputControl.Key,(int)left,-Vector2.UnitX))
        .Bind(new InputBinding(InputControl.Key,(int)right,Vector2.UnitX))
        .Bind(new InputBinding(InputControl.Key,(int)down,-Vector2.UnitY))
        .Bind(new InputBinding(InputControl.Key,(int)up,Vector2.UnitY));
    public void Rebind(int index, InputBinding binding)
    {
        bindings[index] = Validate(binding);
        active[index] = false;
        sampled = false;
    }
    public Vector2 ReadVector2()
    {
        if (Type == InputValueType.Button) return State(0) ? Vector2.UnitX : default;
        Vector2 result = default;
        foreach (var b in bindings) result += b.Sample(0);
        return Type switch
        {
            InputValueType.Axis => new Vector2(result.X,0),
            _ => result
        };
    }
    public float ReadAxis() => ReadVector2().X;
    public bool Held => ReadVector2() != default;
    public bool Pressed => State(1);
    public bool Released => State(2);

    public void Save(string path) => File.WriteAllText(path, ToJson());
    public static InputAction Load(string path) => FromJson(File.ReadAllText(path));

    public string ToJson()
    {
        using var stream = new MemoryStream();
        using (var json = new Utf8JsonWriter(stream))
        {
            json.WriteStartObject();
            json.WriteString("name",Name);
            json.WriteNumber("type",(int)Type);
            json.WriteStartArray("bindings");
            foreach (var b in bindings)
            {
                json.WriteStartObject();
                json.WriteNumber("control",(int)b.Control);
                json.WriteNumber("code",b.Code);
                json.WriteNumber("pad",b.Pad);
                json.WriteNumber("x",b.Scale.X);
                json.WriteNumber("y",b.Scale.Y);
                json.WriteNumber("deadZone",b.DeadZone);
                json.WriteEndObject();
            }
            json.WriteEndArray();
            json.WriteEndObject();
        }
        return Encoding.UTF8.GetString(stream.GetBuffer(),0,(int)stream.Length);
    }
    public static InputAction FromJson(string text)
    {
        using var doc = JsonDocument.Parse(text);
        var root = doc.RootElement;
        var action = new InputAction(root.GetProperty("name").GetString() ?? throw new JsonException("Provide an action name."),
                                     (InputValueType)root.GetProperty("type").GetInt32());
        if ((uint)action.Type > 2) throw new JsonException("Choose a defined InputValueType.");
        foreach (var b in root.GetProperty("bindings").EnumerateArray())
            action.Bind(new InputBinding((InputControl)b.GetProperty("control").GetInt32(), b.GetProperty("code").GetInt32(),
                new Vector2(b.GetProperty("x").GetSingle(), b.GetProperty("y").GetSingle()),
                b.GetProperty("deadZone").GetSingle(), b.GetProperty("pad").GetInt32()));
        return action;
    }
}
