using System;
using System.Runtime.InteropServices;
using N = System.Numerics;

namespace Kans;

[StructLayout(LayoutKind.Sequential)]
public struct Quaternion : IEquatable<Quaternion>
{
    // GLM stores W first. Constructors and Numerics conversions take XYZW.
    public float W, X, Y, Z;
    public Quaternion(float x, float y, float z, float w)
    {
        X = x;
        Y = y;
        Z = z;
        W = w;
    }
    public static Quaternion Identity => new(0, 0, 0, 1);
    public static implicit operator Vector4(Quaternion q) => new(q.X, q.Y, q.Z, q.W);
    public static implicit operator Quaternion(Vector4 q) => new(q.X, q.Y, q.Z, q.W);
    public static implicit operator N.Quaternion(Quaternion q) => new(q.X, q.Y, q.Z, q.W);
    public static implicit operator Quaternion(N.Quaternion q) => new(q.X, q.Y, q.Z, q.W);
    public static Quaternion operator *(Quaternion a, Quaternion b) => N.Quaternion.Multiply(a, b);
    public static Vector3 operator *(Quaternion a, Vector3 b) => N.Vector3.Transform(b, (N.Quaternion)a);
    public static Quaternion operator -(Quaternion a) => N.Quaternion.Negate(a);
    public static Quaternion operator +(Quaternion a, Quaternion b) => N.Quaternion.Add(a, b);
    public static Quaternion operator -(Quaternion a, Quaternion b) => N.Quaternion.Subtract(a, b);
    public static Quaternion operator *(Quaternion a, float b) => N.Quaternion.Multiply(a, b);
    public static Quaternion operator /(Quaternion a, Quaternion b) => N.Quaternion.Divide(a, b);
    public static bool operator ==(Quaternion a, Quaternion b) => a.Equals(b);
    public static bool operator !=(Quaternion a, Quaternion b) => !a.Equals(b);
    public bool Equals(Quaternion b) => ((N.Quaternion)this).Equals((N.Quaternion)b);
    public override bool Equals(object? o) => o is Quaternion q && Equals(q);
    public override int GetHashCode() => HashCode.Combine(X, Y, Z, W);
    public static bool Approximately(Quaternion a, Quaternion b, float tolerance = 1e-5f) =>
        Vector4.Approximately(a, b, tolerance) || Vector4.Approximately(a, -b, tolerance);
    public static float Dot(Quaternion a, Quaternion b) => N.Quaternion.Dot(a, b);
    public float Length() => ((N.Quaternion)this).Length();
    public static Quaternion Normalize(Quaternion q) => q.Length() > 0 ? N.Quaternion.Normalize(q) : Identity;
    public static Quaternion Inverse(Quaternion q) => N.Quaternion.Inverse(q);
    public static Quaternion Slerp(Quaternion a, Quaternion b, float t) => N.Quaternion.Slerp(a, b, Mathf.Clamp01(t));
    public static Quaternion Lerp(Quaternion a, Quaternion b, float t) => N.Quaternion.Lerp(a, b, Mathf.Clamp01(t));
    public static Quaternion AngleAxis(float degrees, Vector3 axis) =>
        axis == Vector3.Zero ? Identity : N.Quaternion.CreateFromAxisAngle(axis.Normalized, degrees * Mathf.Deg2Rad);
    public static Quaternion Euler(float x, float y, float z) => Euler(new Vector3(x, y, z));
    public static Quaternion Euler(Vector3 degrees) => FromRadians(degrees * Mathf.Deg2Rad);
    internal static Quaternion FromRadians(Vector3 r) =>
        N.Quaternion.CreateFromAxisAngle(N.Vector3.UnitZ, r.Z) *
        N.Quaternion.CreateFromAxisAngle(N.Vector3.UnitY, r.Y) * N.Quaternion.CreateFromAxisAngle(N.Vector3.UnitX, r.X);
    internal Vector3 Radians()
    {
        var q = Normalize(this);
        float x = q.X, y = q.Y, z = q.Z, w = q.W;
        float pitchY = 2 * (y * z + w * x), pitchX = w * w - x * x - y * y + z * z;
        float rollY = 2 * (x * y + w * z), rollX = w * w + x * x - y * y - z * z;
        return new(MathF.Abs(pitchY) + MathF.Abs(pitchX) < 2e-7f ? 2 * MathF.Atan2(x, w) : MathF.Atan2(pitchY, pitchX),
                   MathF.Asin(Math.Clamp(2 * (w * y - z * x), -1, 1)),
                   MathF.Abs(rollY) + MathF.Abs(rollX) < 2e-7f ? 0 : MathF.Atan2(rollY, rollX));
    }
    public Vector3 ToEuler() => Radians() * Mathf.Rad2Deg;
    public static Quaternion LookRotation(Vector3 forward) => LookRotation(forward, Vector3.Up);
    public static Quaternion LookRotation(Vector3 forward, Vector3 up)
    {
        if (forward == Vector3.Zero)
            return Identity;
        var z = -forward.Normalized;
        var x = Vector3.Cross(up, z);
        if (x.Length() < 1e-6f)
            x = Vector3.Cross(MathF.Abs(z.Y) < .99f ? Vector3.Up : Vector3.Right, z);
        x = x.Normalized;
        var y = Vector3.Cross(z, x);
        return Normalize(N.Quaternion.CreateFromRotationMatrix(
            new N.Matrix4x4(x.X, x.Y, x.Z, 0, y.X, y.Y, y.Z, 0, z.X, z.Y, z.Z, 0, 0, 0, 0, 1)));
    }
}

// GLM columns occupy Numerics rows. Reverse products for row-vector multiplication.
[StructLayout(LayoutKind.Sequential)]
public struct Matrix4x4 : IEquatable<Matrix4x4>
{
    private N.Matrix4x4 rows;
    public static implicit operator N.Matrix4x4(Matrix4x4 m) => m.rows;
    public static implicit operator Matrix4x4(N.Matrix4x4 m) => new() { rows = m };
    public static Matrix4x4 Identity => N.Matrix4x4.Identity;
    public float this[int row, int column]
    {
        get => rows[column, row];
        set => rows[column, row] = value;
    }
    public static Matrix4x4 TRS(Vector3 position, Quaternion rotation, Vector3 scale) =>
        N.Matrix4x4.CreateScale(scale) * N.Matrix4x4.CreateFromQuaternion(rotation) *
        N.Matrix4x4.CreateTranslation(position);
    public static Matrix4x4 Inverse(Matrix4x4 m) => N.Matrix4x4.Invert(m, out var result) ? result : default;
    public Matrix4x4 Inverse() => Inverse(this);
    public static Matrix4x4 operator *(Matrix4x4 a, Matrix4x4 b) => b.rows * a.rows;
    public static Vector4 operator *(Matrix4x4 a, Vector4 b) => N.Vector4.Transform(b, a.rows);
    public static Matrix4x4 operator +(Matrix4x4 a, Matrix4x4 b) => a.rows + b.rows;
    public static Matrix4x4 operator -(Matrix4x4 a, Matrix4x4 b) => a.rows - b.rows;
    public static Matrix4x4 operator *(Matrix4x4 a, float b) => a.rows * b;
    public static bool operator ==(Matrix4x4 a, Matrix4x4 b) => a.rows == b.rows;
    public static bool operator !=(Matrix4x4 a, Matrix4x4 b) => a.rows != b.rows;
    public bool Equals(Matrix4x4 b) => rows.Equals(b.rows);
    public override bool Equals(object? o) => o is Matrix4x4 m && Equals(m);
    public override int GetHashCode() => rows.GetHashCode();
    public static bool Approximately(Matrix4x4 a, Matrix4x4 b, float tolerance = 1e-5f)
    {
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
                if (!Mathf.Approximately(a[i, j], b[i, j], tolerance))
                    return false;
        return true;
    }
    public Vector3 MultiplyPoint(Vector3 v) => N.Vector3.Transform(v, rows);
    public Vector3 MultiplyVector(Vector3 v) => N.Vector3.TransformNormal(v, rows);
}

public static class Mathf
{
    public const float PI = MathF.PI, Deg2Rad = PI / 180, Rad2Deg = 180 / PI;
    public static float Abs(float x) => MathF.Abs(x);
    public static float Sqrt(float x) => MathF.Sqrt(x);
    public static float Sin(float x) => MathF.Sin(x);
    public static float Cos(float x) => MathF.Cos(x);
    public static float Tan(float x) => MathF.Tan(x);
    public static float Asin(float x) => MathF.Asin(x);
    public static float Acos(float x) => MathF.Acos(x);
    public static float Atan(float x) => MathF.Atan(x);
    public static float Floor(float x) => MathF.Floor(x);
    public static float Ceil(float x) => MathF.Ceiling(x);
    public static float Round(float x) => MathF.Round(x);
    public static float Exp(float x) => MathF.Exp(x);
    public static float Log(float x) => MathF.Log(x);
    public static float Min(float a, float b) => MathF.Min(a, b);
    public static float Max(float a, float b) => MathF.Max(a, b);
    public static float Atan2(float a, float b) => MathF.Atan2(a, b);
    public static float Pow(float a, float b) => MathF.Pow(a, b);
    public static float Clamp(float x, float lower, float upper) => Math.Clamp(x, lower, upper);
    public static float Clamp01(float x) => Clamp(x, 0, 1);
    public static float Lerp(float a, float b, float t) => a + (b - a) * Clamp01(t);
    public static float MoveTowards(float a, float b, float step) => a + Clamp(b - a, -step, step);
    public static bool Approximately(float a, float b, float tolerance = 1e-5f) => Abs(a - b) <= tolerance;
    public static float SmoothDamp(float a, float b, ref float velocity, float smoothTime,
                                   float maxSpeed = float.PositiveInfinity, float? deltaTime = null)
    {
        var v = new Vector2(velocity, 0);
        var result = Vector2.SmoothDamp(new(a, 0), new(b, 0), ref v, smoothTime, maxSpeed, deltaTime);
        velocity = v.X;
        return result.X;
    }
}

public static class Random
{
    private static System.Random generator = new();
    public static void InitState(int seed) => generator = new(seed);
    public static float Value => generator.NextSingle();
    public static int Range(int lower, int upper) => generator.Next(lower, upper);
    public static float Range(float lower, float upper) => lower + Value * (upper - lower);
}
