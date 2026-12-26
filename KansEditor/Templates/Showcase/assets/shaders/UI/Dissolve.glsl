// The picture burns away along a noise pattern. Amount 0 = whole, 1 = gone.
layout(set = 1, binding = 0, std140) uniform Parameters
{
    float Amount;
    float CellSize;
    float EdgeWidth;
    vec4 EdgeColor;
};

float Hash(ivec2 p)
{
    uvec2 q = uvec2(p) * uvec2(1597334677u, 3812015801u);
    uint n = (q.x ^ q.y) * 1597334677u;
    return float(n >> 8) / 16777215.0;
}

float Noise(vec2 p)
{
    ivec2 cell = ivec2(floor(p));
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(Hash(cell), Hash(cell + ivec2(1, 0)), f.x),
               mix(Hash(cell + ivec2(0, 1)), Hash(cell + ivec2(1, 1)), f.x), f.y);
}

vec4 KansUI(KansUIInput i)
{
    // Canvas pixels: the grain has the same size on every widget.
    vec2 p = i.LocalUV * i.Size / max(CellSize, 1.0);
    float n = 0.62 * Noise(p) + 0.26 * Noise(p * 2.1 + 17.0) + 0.12 * Noise(p * 4.3 + 41.0);
    // Both ends are reached exactly: nothing burns at 0, nothing is left at 1.
    float line = mix(-EdgeWidth, 1.0, clamp(Amount, 0.0, 1.0));
    float rest = n - line;
    float pixel = max(fwidth(rest), 0.0001);
    vec4 c = i.Picture;
    float edge = 1.0 - smoothstep(0.0, max(EdgeWidth, 0.0001), rest);
    c.rgb = mix(c.rgb, EdgeColor.rgb, edge * EdgeColor.a * step(0.0001, Amount));
    c.a *= clamp(rest / pixel + 0.5, 0.0, 1.0);
    return c;
}
