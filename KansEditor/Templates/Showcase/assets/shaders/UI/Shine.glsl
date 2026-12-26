// A band of light that runs over the picture. Right for buttons that ask for a press.
layout(set = 1, binding = 0, std140) uniform Parameters
{
    vec4 ShineColor;
    float Interval;
    float Width;
    float Slant;
    float HoverLift;
};

vec4 KansUI(KansUIInput i)
{
    vec4 c = i.Picture;
    // Square coordinates, so that the band keeps its angle on wide buttons.
    float aspect = i.Size.x / max(i.Size.y, 1.0);
    float across = i.LocalUV.x * aspect + (i.LocalUV.y - 0.5) * Slant;
    float travel = aspect + 2.0 * Width + abs(Slant);
    float phase = fract(i.Time / max(Interval, 0.01));
    // The band needs 40 % of the interval, then it rests.
    float centre = -Width - 0.5 * abs(Slant) + travel * clamp(phase / 0.4, 0.0, 1.0);
    float band = 1.0 - smoothstep(0.0, Width, abs(across - centre));
    c.rgb += ShineColor.rgb * ShineColor.a * band * band;
    c.rgb *= 1.0 + HoverLift * (1.0 - i.LocalUV.y);
    return c;
}
