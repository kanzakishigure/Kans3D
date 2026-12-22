using System;
using System.Runtime.InteropServices;
using N = System.Numerics;

namespace Kans;

[StructLayout(LayoutKind.Sequential)]
public struct Vector2 : IEquatable<Vector2>
{
    public float X, Y;
    public Vector2(float x, float y)
    {
        X = x;
        Y = y;
    }
    public Vector2(float value) { X = Y = value; }
    public static implicit operator N.Vector2(Vector2 v) => new(v.X, v.Y);
    public static implicit operator Vector2(N.Vector2 v) => new(v.X, v.Y);
    public static Vector2 Zero => default;
    public static Vector2 One => new(1);
    public static Vector2 UnitX => N.Vector2.UnitX;
    public static Vector2 UnitY => N.Vector2.UnitY;
    public static float Cross(Vector2 a, Vector2 b) => a.X * b.Y - a.Y * b.X;
    public static Vector2 operator -(Vector2 a) => -(N.Vector2)a;
    public static Vector2 operator +(Vector2 a, Vector2 b) => (N.Vector2)a + (N.Vector2)b;
    public static Vector2 operator -(Vector2 a, Vector2 b) => (N.Vector2)a - (N.Vector2)b;
    public static Vector2 operator *(Vector2 a, Vector2 b) => (N.Vector2)a * (N.Vector2)b;
    public static Vector2 operator /(Vector2 a, Vector2 b) => (N.Vector2)a / (N.Vector2)b;
    public static Vector2 operator *(Vector2 a, float b) => (N.Vector2)a * b;
    public static Vector2 operator *(float b, Vector2 a) => a * b;
    public static Vector2 operator /(Vector2 a, float b) => (N.Vector2)a / b;
    public static bool operator ==(Vector2 a, Vector2 b) => a.Equals(b);
    public static bool operator !=(Vector2 a, Vector2 b) => !a.Equals(b);
    public bool Equals(Vector2 other) => ((N.Vector2)this).Equals((N.Vector2)other);
    public override bool Equals(object? other) => other is Vector2 v && Equals(v);
    public override int GetHashCode() => ((N.Vector2)this).GetHashCode();
    public static bool Approximately(Vector2 a, Vector2 b, float tolerance = 1e-5f) => Distance(a, b) <= tolerance;
    public static float Dot(Vector2 a, Vector2 b) => N.Vector2.Dot(a, b);
    public float Length() => ((N.Vector2)this).Length();
    public static float Length(Vector2 a) => a.Length();
    public Vector2 Normalized => Normalize(this);
    public static Vector2 Normalize(Vector2 a)
    {
        float length = a.Length();
        return length > 0 ? a / length : Zero;
    }
    public static float Distance(Vector2 a, Vector2 b) => (a - b).Length();
    public static Vector2 Lerp(Vector2 a, Vector2 b, float t) => a + (b - a) * Mathf.Clamp01(t);
    public static Vector2 ClampMagnitude(Vector2 a, float limit) => a.Length() > limit ? a.Normalized * limit : a;
    public static Vector2 Project(Vector2 a, Vector2 b) => Dot(b, b) > 0 ? b * (Dot(a, b) / Dot(b, b)) : Zero;
    public static Vector2 Reflect(Vector2 a, Vector2 normal) => a - 2 * Project(a, normal);
    public static float Angle(Vector2 a, Vector2 b)
    {
        float divisor = a.Length() * b.Length();
        return divisor == 0 ? 0 : MathF.Acos(Math.Clamp(Dot(a, b) / divisor, -1, 1)) * Mathf.Rad2Deg;
    }
    public static Vector2 MoveTowards(Vector2 a, Vector2 b, float step) => a + ClampMagnitude(b - a, step);
    public static Vector2 SmoothDamp(Vector2 a, Vector2 b, ref Vector2 velocity, float smoothTime,
                                     float maxSpeed = float.PositiveInfinity, float? deltaTime = null)
    {
        float dt = deltaTime ?? Time.DeltaTime;
        float duration = MathF.Max(.0001f, smoothTime), omega = 2 / duration;
        var change = ClampMagnitude(a - b, maxSpeed * duration);
        var temp = (velocity + omega * change) * dt;
        float decay = MathF.Exp(-omega * dt);
        velocity = (velocity - omega * temp) * decay;
        var result = a - change + (change + temp) * decay;
        if (Dot(b - a, result - b) <= 0)
            return result;
        velocity = Zero;
        return b;
    }
}

[StructLayout(LayoutKind.Sequential)]
public struct Vector3 : IEquatable<Vector3>
{
    public float X, Y, Z;
    public Vector3(float x, float y, float z)
    {
        X = x;
        Y = y;
        Z = z;
    }
    public Vector3(float value) { X = Y = Z = value; }
    public static implicit operator N.Vector3(Vector3 v) => new(v.X, v.Y, v.Z);
    public static implicit operator Vector3(N.Vector3 v) => new(v.X, v.Y, v.Z);
    public static Vector3 Zero => default;
    public static Vector3 One => new(1);
    public static Vector3 UnitX => N.Vector3.UnitX;
    public static Vector3 UnitY => N.Vector3.UnitY;
    public static Vector3 UnitZ => N.Vector3.UnitZ;
    public static Vector3 Up => UnitY;
    public static Vector3 Right => UnitX;
    public static Vector3 Forward => -UnitZ;
    public static Vector3 Cross(Vector3 a, Vector3 b) => N.Vector3.Cross(a, b);
    public static Vector3 operator -(Vector3 a) => -(N.Vector3)a;
    public static Vector3 operator +(Vector3 a, Vector3 b) => (N.Vector3)a + (N.Vector3)b;
    public static Vector3 operator -(Vector3 a, Vector3 b) => (N.Vector3)a - (N.Vector3)b;
    public static Vector3 operator *(Vector3 a, Vector3 b) => (N.Vector3)a * (N.Vector3)b;
    public static Vector3 operator /(Vector3 a, Vector3 b) => (N.Vector3)a / (N.Vector3)b;
    public static Vector3 operator *(Vector3 a, float b) => (N.Vector3)a * b;
    public static Vector3 operator *(float b, Vector3 a) => a * b;
    public static Vector3 operator /(Vector3 a, float b) => (N.Vector3)a / b;
    public static bool operator ==(Vector3 a, Vector3 b) => a.Equals(b);
    public static bool operator !=(Vector3 a, Vector3 b) => !a.Equals(b);
    public bool Equals(Vector3 other) => ((N.Vector3)this).Equals((N.Vector3)other);
    public override bool Equals(object? other) => other is Vector3 v && Equals(v);
    public override int GetHashCode() => ((N.Vector3)this).GetHashCode();
    public static bool Approximately(Vector3 a, Vector3 b, float tolerance = 1e-5f) => Distance(a, b) <= tolerance;
    public static float Dot(Vector3 a, Vector3 b) => N.Vector3.Dot(a, b);
    public float Length() => ((N.Vector3)this).Length();
    public static float Length(Vector3 a) => a.Length();
    public Vector3 Normalized => Normalize(this);
    public static Vector3 Normalize(Vector3 a)
    {
        float length = a.Length();
        return length > 0 ? a / length : Zero;
    }
    public static float Distance(Vector3 a, Vector3 b) => (a - b).Length();
    public static Vector3 Lerp(Vector3 a, Vector3 b, float t) => a + (b - a) * Mathf.Clamp01(t);
    public static Vector3 ClampMagnitude(Vector3 a, float limit) => a.Length() > limit ? a.Normalized * limit : a;
    public static Vector3 Project(Vector3 a, Vector3 b) => Dot(b, b) > 0 ? b * (Dot(a, b) / Dot(b, b)) : Zero;
    public static Vector3 Reflect(Vector3 a, Vector3 normal) => a - 2 * Project(a, normal);
    public static float Angle(Vector3 a, Vector3 b)
    {
        float divisor = a.Length() * b.Length();
        return divisor == 0 ? 0 : MathF.Acos(Math.Clamp(Dot(a, b) / divisor, -1, 1)) * Mathf.Rad2Deg;
    }
    public static Vector3 MoveTowards(Vector3 a, Vector3 b, float step) => a + ClampMagnitude(b - a, step);
    public static Vector3 SmoothDamp(Vector3 a, Vector3 b, ref Vector3 velocity, float smoothTime,
                                     float maxSpeed = float.PositiveInfinity, float? deltaTime = null)
    {
        float dt = deltaTime ?? Time.DeltaTime;
        float duration = MathF.Max(.0001f, smoothTime), omega = 2 / duration;
        var change = ClampMagnitude(a - b, maxSpeed * duration);
        var temp = (velocity + omega * change) * dt;
        float decay = MathF.Exp(-omega * dt);
        velocity = (velocity - omega * temp) * decay;
        var result = a - change + (change + temp) * decay;
        if (Dot(b - a, result - b) <= 0)
            return result;
        velocity = Zero;
        return b;
    }
}

[StructLayout(LayoutKind.Sequential)]
public struct Vector4 : IEquatable<Vector4>
{
    public float X, Y, Z, W;
    public Vector4(float x, float y, float z, float w)
    {
        X = x;
        Y = y;
        Z = z;
        W = w;
    }
    public Vector4(float value) { X = Y = Z = W = value; }
    public static implicit operator N.Vector4(Vector4 v) => new(v.X, v.Y, v.Z, v.W);
    public static implicit operator Vector4(N.Vector4 v) => new(v.X, v.Y, v.Z, v.W);
    public static Vector4 Zero => default;
    public static Vector4 One => new(1);
    public static Vector4 UnitX => N.Vector4.UnitX;
    public static Vector4 UnitY => N.Vector4.UnitY;
    public static Vector4 UnitZ => N.Vector4.UnitZ;
    public static Vector4 UnitW => N.Vector4.UnitW;
    public static Vector4 operator -(Vector4 a) => -(N.Vector4)a;
    public static Vector4 operator +(Vector4 a, Vector4 b) => (N.Vector4)a + (N.Vector4)b;
    public static Vector4 operator -(Vector4 a, Vector4 b) => (N.Vector4)a - (N.Vector4)b;
    public static Vector4 operator *(Vector4 a, Vector4 b) => (N.Vector4)a * (N.Vector4)b;
    public static Vector4 operator /(Vector4 a, Vector4 b) => (N.Vector4)a / (N.Vector4)b;
    public static Vector4 operator *(Vector4 a, float b) => (N.Vector4)a * b;
    public static Vector4 operator *(float b, Vector4 a) => a * b;
    public static Vector4 operator /(Vector4 a, float b) => (N.Vector4)a / b;
    public static bool operator ==(Vector4 a, Vector4 b) => a.Equals(b);
    public static bool operator !=(Vector4 a, Vector4 b) => !a.Equals(b);
    public bool Equals(Vector4 other) => ((N.Vector4)this).Equals((N.Vector4)other);
    public override bool Equals(object? other) => other is Vector4 v && Equals(v);
    public override int GetHashCode() => ((N.Vector4)this).GetHashCode();
    public static bool Approximately(Vector4 a, Vector4 b, float tolerance = 1e-5f) => Distance(a, b) <= tolerance;
    public static float Dot(Vector4 a, Vector4 b) => N.Vector4.Dot(a, b);
    public float Length() => ((N.Vector4)this).Length();
    public static float Length(Vector4 a) => a.Length();
    public Vector4 Normalized => Normalize(this);
    public static Vector4 Normalize(Vector4 a)
    {
        float length = a.Length();
        return length > 0 ? a / length : Zero;
    }
    public static float Distance(Vector4 a, Vector4 b) => (a - b).Length();
    public static Vector4 Lerp(Vector4 a, Vector4 b, float t) => a + (b - a) * Mathf.Clamp01(t);
    public static Vector4 ClampMagnitude(Vector4 a, float limit) => a.Length() > limit ? a.Normalized * limit : a;
    public static Vector4 Project(Vector4 a, Vector4 b) => Dot(b, b) > 0 ? b * (Dot(a, b) / Dot(b, b)) : Zero;
    public static Vector4 Reflect(Vector4 a, Vector4 normal) => a - 2 * Project(a, normal);
    public static float Angle(Vector4 a, Vector4 b)
    {
        float divisor = a.Length() * b.Length();
        return divisor == 0 ? 0 : MathF.Acos(Math.Clamp(Dot(a, b) / divisor, -1, 1)) * Mathf.Rad2Deg;
    }
    public static Vector4 MoveTowards(Vector4 a, Vector4 b, float step) => a + ClampMagnitude(b - a, step);
    public static Vector4 SmoothDamp(Vector4 a, Vector4 b, ref Vector4 velocity, float smoothTime,
                                     float maxSpeed = float.PositiveInfinity, float? deltaTime = null)
    {
        float dt = deltaTime ?? Time.DeltaTime;
        float duration = MathF.Max(.0001f, smoothTime), omega = 2 / duration;
        var change = ClampMagnitude(a - b, maxSpeed * duration);
        var temp = (velocity + omega * change) * dt;
        float decay = MathF.Exp(-omega * dt);
        velocity = (velocity - omega * temp) * decay;
        var result = a - change + (change + temp) * decay;
        if (Dot(b - a, result - b) <= 0)
            return result;
        velocity = Zero;
        return b;
    }
}

[StructLayout(LayoutKind.Sequential)]
public struct Color : IEquatable<Color>
{
    public float R, G, B, A;
    public Color(float r, float g, float b, float a = 1)
    {
        R = r;
        G = g;
        B = b;
        A = a;
    }
    public Color(float value) { R = G = B = A = value; }
    public static implicit operator N.Vector4(Color v) => new(v.R, v.G, v.B, v.A);
    public static implicit operator Color(N.Vector4 v) => new(v.X, v.Y, v.Z, v.W);
    public static Color Zero => default;
    public static Color One => new(1);
    public static Color White => One;
    public static Color Black => new(0, 0, 0);
    public static Color Red => new(1, 0, 0);
    public static Color Green => new(0, 1, 0);
    public static Color Blue => new(0, 0, 1);
    public static Color operator -(Color a) => -(N.Vector4)a;
    public static Color operator +(Color a, Color b) => (N.Vector4)a + (N.Vector4)b;
    public static Color operator -(Color a, Color b) => (N.Vector4)a - (N.Vector4)b;
    public static Color operator *(Color a, Color b) => (N.Vector4)a * (N.Vector4)b;
    public static Color operator /(Color a, Color b) => (N.Vector4)a / (N.Vector4)b;
    public static Color operator *(Color a, float b) => (N.Vector4)a * b;
    public static Color operator *(float b, Color a) => a * b;
    public static Color operator /(Color a, float b) => (N.Vector4)a / b;
    public static bool operator ==(Color a, Color b) => a.Equals(b);
    public static bool operator !=(Color a, Color b) => !a.Equals(b);
    public bool Equals(Color other) => ((N.Vector4)this).Equals((N.Vector4)other);
    public override bool Equals(object? other) => other is Color v && Equals(v);
    public override int GetHashCode() => ((N.Vector4)this).GetHashCode();
    public static bool Approximately(Color a, Color b, float tolerance = 1e-5f) => Distance(a, b) <= tolerance;
    public static float Dot(Color a, Color b) => N.Vector4.Dot(a, b);
    public float Length() => ((N.Vector4)this).Length();
    public static float Length(Color a) => a.Length();
    public Color Normalized => Normalize(this);
    public static Color Normalize(Color a)
    {
        float length = a.Length();
        return length > 0 ? a / length : Zero;
    }
    public static float Distance(Color a, Color b) => (a - b).Length();
    public static Color Lerp(Color a, Color b, float t) => a + (b - a) * Mathf.Clamp01(t);
    public static Color ClampMagnitude(Color a, float limit) => a.Length() > limit ? a.Normalized * limit : a;
    public static Color Project(Color a, Color b) => Dot(b, b) > 0 ? b * (Dot(a, b) / Dot(b, b)) : Zero;
    public static Color Reflect(Color a, Color normal) => a - 2 * Project(a, normal);
    public static float Angle(Color a, Color b)
    {
        float divisor = a.Length() * b.Length();
        return divisor == 0 ? 0 : MathF.Acos(Math.Clamp(Dot(a, b) / divisor, -1, 1)) * Mathf.Rad2Deg;
    }
    public static Color MoveTowards(Color a, Color b, float step) => a + ClampMagnitude(b - a, step);
    public static Color SmoothDamp(Color a, Color b, ref Color velocity, float smoothTime,
                                   float maxSpeed = float.PositiveInfinity, float? deltaTime = null)
    {
        float dt = deltaTime ?? Time.DeltaTime;
        float duration = MathF.Max(.0001f, smoothTime), omega = 2 / duration;
        var change = ClampMagnitude(a - b, maxSpeed * duration);
        var temp = (velocity + omega * change) * dt;
        float decay = MathF.Exp(-omega * dt);
        velocity = (velocity - omega * temp) * decay;
        var result = a - change + (change + temp) * decay;
        if (Dot(b - a, result - b) <= 0)
            return result;
        velocity = Zero;
        return b;
    }
}
