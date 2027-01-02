// A bar filled with a liquid: two waves at the surface, a bright line and light from above.
layout(set = 1, binding = 0, std140) uniform Parameters
{
    float Amount;
    vec4 FillColor;
    vec4 DeepColor;
    vec4 EmptyColor;
    float WaveHeight;
    float WaveSpeed;
};

vec4 KansUI(KansUIInput i)
{
    float amount = clamp(Amount, 0.0, 1.0);
    vec2 p = i.LocalUV * i.Size;
    // The waves calm down near empty and full, so that both ends are exact.
    float calm = smoothstep(0.0, 0.06, amount) * (1.0 - smoothstep(0.94, 1.0, amount));
    float t = i.Time * WaveSpeed, high = max(i.Size.y, 1.0);
    float front = sin(p.y / high * 5.0 + t) * 0.65 + sin(p.y / high * 9.0 - t * 1.7) * 0.35;
    float back = sin(p.y / high * 4.0 - t * 0.8 + 2.0);
    float edge = amount * i.Size.x;
    float d = edge + front * WaveHeight * calm - p.x;
    float db = edge + (back + 0.6) * WaveHeight * calm - p.x;
    float pixel = max(fwidth(d), 0.0001), pixelBack = max(fwidth(db), 0.0001);
    float a = amount <= 0.0 ? 0.0 : clamp(d / pixel + 0.5, 0.0, 1.0);
    float b = amount <= 0.0 ? 0.0 : clamp(db / pixelBack + 0.5, 0.0, 1.0);

    vec4 body = mix(FillColor, DeepColor, smoothstep(0.15, 1.0, i.LocalUV.y));
    body.rgb *= 1.0 + 0.5 * (1.0 - smoothstep(0.0, 0.28, abs(i.LocalUV.y - 0.24)));
    body.rgb += FillColor.rgb * (1.0 - smoothstep(0.0, 3.0, d)) * calm;
    vec4 c = mix(EmptyColor, vec4(mix(EmptyColor.rgb, DeepColor.rgb, 0.55), max(EmptyColor.a, 0.75)), b);
    c = mix(c, body, a);
    return c * i.Picture;
}
