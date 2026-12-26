// A ring that fills clockwise from the top, for cooldowns and progress. The picture lies inside.
layout(set = 1, binding = 0, std140) uniform Parameters
{
    float Amount;
    float Thickness;
    vec4 FillColor;
    vec4 TrackColor;
    float Shade;
};

vec4 KansUI(KansUIInput i)
{
    float side = min(i.Size.x, i.Size.y);
    vec2 p = (i.LocalUV - 0.5) * i.Size;
    float r = length(p), outer = 0.5 * side - 1.0, inner = outer - Thickness;
    float pixel = max(fwidth(r), 0.0001);
    float disc = clamp((outer - r) / pixel + 0.5, 0.0, 1.0);
    float ring = disc * clamp((r - inner) / pixel + 0.5, 0.0, 1.0);

    const float turn = 6.28318530718;
    float angle = fract(atan(p.x, -p.y) / turn + 1.0);
    float amount = clamp(Amount, 0.0, 1.0);
    // Distance along the circle, in pixels, keeps both ends of the arc smooth.
    float ahead = (amount - angle) * turn * max(r, 1.0);
    float behind = angle * turn * max(r, 1.0);
    float arc = amount >= 1.0 ? 1.0 : amount <= 0.0 ? 0.0 :
        clamp(ahead / pixel + 0.5, 0.0, 1.0) * clamp(behind / pixel + 0.5, 0.0, 1.0);

    // What is not ready yet is darker, so the picture tells the same as the ring.
    vec3 picture = i.Picture.rgb * mix(Shade, 1.0, arc);
    vec4 bar = mix(TrackColor, FillColor, arc);
    vec4 c = vec4(picture, i.Picture.a * disc);
    c.rgb = mix(c.rgb, bar.rgb, ring * bar.a);
    c.a = max(c.a, ring * bar.a);
    return c;
}
