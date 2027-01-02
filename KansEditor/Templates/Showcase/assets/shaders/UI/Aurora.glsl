// A calm moving background from three colours, for cards and title screens.
layout(set = 1, binding = 0, std140) uniform Parameters
{
    vec4 ColorA;
    vec4 ColorB;
    vec4 ColorC;
    float Speed;
    float Grain;
};

float Hash(ivec2 p)
{
    uvec2 q = uvec2(p) * uvec2(1597334677u, 3812015801u);
    uint n = (q.x ^ q.y) * 1597334677u;
    return float(n >> 8) / 16777215.0;
}

vec4 KansUI(KansUIInput i)
{
    float aspect = i.Size.x / max(i.Size.y, 1.0);
    vec2 p = vec2(i.LocalUV.x * aspect, i.LocalUV.y);
    float t = i.Time * Speed;
    // Bend the coordinates twice: soft folds without a visible repeat.
    p += 0.35 * vec2(sin(p.y * 2.3 + t), cos(p.x * 1.7 - t * 0.8));
    p += 0.18 * vec2(sin(p.y * 4.1 - t * 1.3), cos(p.x * 3.7 + t));
    float u = 0.5 + 0.5 * sin(p.x * 1.4 + p.y * 1.9);
    float v = 0.5 + 0.5 * sin(p.x * 0.9 - p.y * 2.6 + t * 0.6);
    vec4 c = mix(ColorA, ColorB, u);
    c = mix(c, ColorC, v * v * 0.75);
    // One step of an 8 bit display is wider than these slopes; grain hides the bands.
    c.rgb += (Hash(ivec2(gl_FragCoord.xy)) - 0.5) * Grain;
    return c * i.Picture;
}
