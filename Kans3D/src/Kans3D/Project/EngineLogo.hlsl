cbuffer View : register(b0)
{
    float2 resolution;
    float  frame;
};
#ifdef LOGO_VULKAN
RWTexture2D<float4> outputImage : register(u1);
#else
RWTexture2D<uint> outputImage : register(u0);
#endif
// Register. Three split exposures add on the silver and mask each other on the blade.
#define UNDERLAY_FRAME 72
#define RELIEF_FRAME 76
#define LIGHT(f) pulse(f, 69, 76, 77, 99)
float gauss(float x) { return exp2(-x * x); }
float ramp(float a, float b, float x)
{
    float t = saturate((x - a) / (b - a));
    return t * t * (3 - 2 * t);
}
float cut(float d, float width) { return ramp(-.63 * width, .63 * width, d); }
float hash(float2 p)
{
    float3 q = frac(p.xyx * float3(.1031, .1030, .0973));
    q += dot(q, q.yzx + 33.33);
    return frac((q.x + q.y) * q.z);
}

float rounded(float a, float b, float r)
{
    float2 q = r - float2(a, b);
    return r - min(0, max(q.x, q.y)) - length(max(q, 0));
}
// x = silhouette, y = signed front / side boundary, z = front / top,
// w = top / side. Silhouettes include the receding faces.
float4 upright(float2 p)
{
    float left = p.x - 54., side = 267. - p.x;
    float top  = p.y - 40. - .045 * (p.x - 100.);
    float cap  = p.y - 77. - .045 * (p.x - 54.);
    float base = 742. + .05 * (p.x - 54.) - p.y;
    float l    = .62 * left + .785 * (p.y - 77.);
    float r    = .64 * (220. - p.x) + .768 * (750. - p.y);
    float d    = min(rounded(left, base, 11.), rounded(side, top, 10.));
    d          = min(d, min(rounded(l, top, 4.5), rounded(r, side, 4.5)));
    d          = min(d, min(rounded(left, l, 4.), rounded(base, r, 4.)));
    return float4(d, 220. - p.x, cap, .62 * (220. - p.x) + .785 * (85. - p.y));
}
float4 upper(float2 p)
{
    float front  = .586 * (p.x - 220.) + .810 * (p.y - 430.);
    float bottom = .592 * (220. - p.x) + .806 * (645. - p.y);
    float top    = .60 * (p.x - 267.) + .80 * (p.y - 380.);
    float end    = 754. - p.x;
    float edge   = p.y - 44. + .08 * (p.x - 716.);
    float d      = min(rounded(p.x - 220., bottom, 7.),
                       min(rounded(top, edge, 3.5), min(rounded(end, edge, 8.), rounded(end, bottom, 4.))));
    float join   = .726 * (p.x - 220.) + .687 * (p.y - 430.);
    d            = min(d, rounded(p.x - 220., join, 4.));
    return float4(d, 716. - p.x, front, .61 * (716. - p.x) + .792 * (73. - p.y));
}
float4 lower(float2 p)
{
    float side   = 750. - p.x;
    float front  = .618 * (526. - p.x) + .786 * (p.y - 421.);
    float top    = .618 * (564. - p.x) + .786 * (p.y - 392.);
    float base   = .624 * (p.x - 380.) + .781 * (528. - p.y);
    float bottom = 766. - p.y + .038 * (p.x - 710.);
    float e      = .63 * (712. - p.x) + .777 * (766. - p.y);
    float d      = min(rounded(side, top, 4.), rounded(base, bottom, 3.75));
    d            = min(d, min(rounded(bottom, e, 4.), rounded(side, e, 4.)));
    d            = min(d, (p.x - 337.) * .806 + (p.y - 490.) * .592);
    return float4(d, 712. - p.x, front, .63 * (712. - p.x) + .777 * (568. - p.y));
}
float sideMask(float4 f, float w) { return cut(-f.y, w) * cut(-f.w, w); }
float capMask(float4 f, float w) { return cut(-f.z, w) * cut(f.w, w); }
float ridge(float4 f)
{
    float a = max(abs(f.y), -f.z);
    float b = max(abs(f.z), -f.y);
    float c = max(abs(f.w), min(f.y, f.z));
    return min(a, min(b, c));
}
float2 coords(float2 frag, float width) { return (frag - .5 * resolution) * width + float2(382, 409); }
float  lineY(float x) { return 740. + .037 * x; }
float  foot(float2 p) { return p.y - lineY(p.x); }
float  soft(float d, float r) { return ramp(-r, r, d); }
float  glow(float d, float r) { return exp2(-abs(d) / r); }
float  roll(float v)
{
    float h = max(0, v - .82);
    return min(v, .82) + .18 * h / (h + .18);
}
float contact(float2 p)
{
    float y     = foot(p);
    float left  = gauss((p.x - 146.) / 103.) * gauss(y / 17.);
    float right = gauss((p.x - 695.) / 51.) * gauss(y / 13.);
    return saturate(1.38 * (left + right));
}
float overlap(float2 p, float2 shift, float pen)
{
    float occlusion = soft(upper(p - shift).x, pen);
    float seam      = glow(upper(p).x, 16.);
    return (1. - .81 * occlusion) * (1. - .48 * seam);
}
float3 picture(float2 p, float w, float f, float grey);
float  oval(float2 q, float2 radius)
{
    q /= radius;
    return exp2(-dot(q, q));
}
float  band(float v, float a, float b, float w) { return soft(min(v - a, b - v), w * .6); }
float  pulse(float f, float a, float b, float c, float d) { return ramp(a, b, f) * ramp(d, c, f); }
float3 shoulder(float3 s)
{
    float3 h = max(0., s - .83);
    return min(s, .83) + .17 * h / (.17 + h);
}
float inkEdge(float4 m, float w) { return gauss((min(m.x, ridge(m) + 1.18) - 1.18) / max(w * .76, 1.64)); }
float silver(float2 p, float4 m, float w, int bar, float hit)
{
    float u      = p.x + .48 * p.y;
    float key    = gauss((u - 243.) / 223.);
    float tip    = gauss((u - 750.) / 108.);
    float tilt   = gauss((u - 870.) / 206.);
    float corner = gauss((p.y - 90.) / 150.);
    float face   = .624 + .287 * key + .057 * corner + .086 * gauss((u - 538.) / 86.);
    float side   = .19 + .27 * key + .075 * corner;
    float lid    = .94 + .12 * key;
    float rim    = .81 + .32 * key + .4 * tip;
    if (bar == 1)
    {
        face = .56 + .36 * gauss((u - 876.) / 169.) + .052 * tip;
        side = .183 + .123 * tilt;
        lid  = .48 + .326 * tilt;
    }
    if (bar == 2)
    {
        face = .066 + .152 * tilt + .035 * key + .046 * tip;
        side = .037 + .046 * corner;
        lid  = .39 + .33 * tip + .1 * key;
        rim  = .51 + .33 * tip + .16 * key;
    }
    float s = lerp(lerp(face, side, sideMask(m, w)), lid, capMask(m, w));
    float e = min(m.x, ridge(m) + 1.18);
    s += hit * ((bar == 2 ? .018 : .41 * (1. - .6 * sideMask(m, w))) + .32 * glow(e, 11.));
    if (bar == 1)
        s *= overlap(p, float2(12, 58), 19.);
    if (bar == 0)
        s *= 1. - .59 * sideMask(m, w) * soft(upper(p - float2(0, 25)).x, 14.);
    if (bar == 1)
        rim *= .36 + .64 * overlap(p, float2(12, 58), 19.);
    return lerp(s, rim + hit * .82, inkEdge(m, w));
}
// Stationary light reflected in charcoal glass, with soft contact at both feet.
float stage(float2 p, float w, float hit)
{
    float2 q          = p - float2(390, 405);
    float  y          = foot(p);
    float  air        = (.024 + .13 * hit) * oval(q, float2(443, 410));
    float  floorLight = (.052 + .19 * hit) * oval(float2(q.x, y), float2(433, 94));
    float  reflect    = 0;
    [branch] if (y > 0. && abs(q.x) < 500. && y < 338.)
    {
        float2 r = p - float2(0, 2.15 * y);
        reflect =
            (.095 + .2 * hit) * soft(max(upright(r).x, lower(r).x), w + abs(y) * .32) * glow(y, 53.) * ramp(0, 14, y);
    }
    return (air + floorLight + reflect) * (1. - .98 * contact(p));
}
float finishK(float2 p, float w, float hit)
{
    float2 q     = p - float2(402, 400);
    float  value = stage(p, w, hit);
    [branch] if (all(abs(q) < 555. + w))
    {
        float4 a = upright(p), b = lower(p), c = upper(p);
        float  d = max(a.x, max(b.x, c.x));
        value += hit * (.24 * glow(d, 32.) + .28 * glow(d, 5.)) * ramp(555., 410., max(abs(q.x), abs(q.y)));
        [branch] if (b.x > -.65 * w) value = lerp(value, silver(p, b, w, 1, hit), cut(b.x, w));
        [branch] if (a.x > -.65 * w) value = lerp(value, silver(p, a, w, 0, hit), cut(a.x, w));
        [branch] if (c.x > -.65 * w) value = lerp(value, silver(p, c, w, 2, hit), cut(c.x, w));
        value += hit * (.22 * glow(d, 6.) + .1 * glow(d, 39.)) * ramp(555., 410., max(abs(q.x), abs(q.y)));
    }
    return roll(value);
}
[numthreads(16, 16, 1)] void main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= uint2(resolution)))
        return;
    float2 px = float2(id.xy) + .5;
    // The mark spans 726 units, or 36.7 percent of the client height.
    float  w = 1980. / resolution.y;
    float2 p = coords(px, w) + float2(0, 18);
    // Retain the original light and colour curves. Lock on frame 60.
    float  f = clamp(frame * (76. / 60.), 0., 100.);
    float3 v = 0;
    float2 q = abs(p - float2(382, 427));
    // Skip the empty surround beyond the filaments.
    [branch] if (all(q < float2(1280., 1320.)))
    {
        float grey                            = 0.;
        [branch] if (f > UNDERLAY_FRAME) grey = finishK(p, w, LIGHT(f));
        [branch] if (f >= RELIEF_FRAME) v     = grey;
        else v                                = picture(p, w, f, grey);
        v *= ramp(1280., 1120., q.x) * ramp(1320., 975., q.y);
    }
    float d = frac(52.9829189 * frac(dot(px, float2(.06711056, .00583715))));
#ifdef LOGO_VULKAN
    outputImage[id.xy] = float4(floor(255. * saturate(v) + d) / 255., 1.);
#else
    uint3 b            = (uint3)min(255., floor(255. * saturate(v) + d));
    outputImage[id.xy] = b.z | (b.y << 8) | (b.x << 16);
#endif
}

struct Layer
{
    float light, ink, cover, bloom;
};
Layer plate(float2 p, float w, float fill)
{
    float4 a = upright(p), b = lower(p), c = upper(p);
    float  d = max(a.x, b.x), edge = max(d, c.x);
    float  plane = lerp(.9, .39, sideMask(a, w) * step(b.x, a.x) + sideMask(b, w) * step(a.x, b.x));
    float  rim   = a.x > b.x ? inkEdge(a, w) : inkEdge(b, w);
    Layer  s;
    s.cover = cut(c.x, w);
    s.light = cut(d, w) * (plane * fill + rim * .64 + .19 * glow(d, 9.)) * (1. - s.cover);
    s.ink   = s.cover * (fill * lerp(.66, .21, sideMask(c, w)) + .73 * inkEdge(c, w));
    s.bloom = .31 * glow(edge, 9.) + .129 * glow(edge, 62.);
    return s;
}
float3 picture(float2 p, float w, float f, float neutral)
{
    float2 q      = p - float2(391, 397);
    float  strike = LIGHT(f);

    float on    = ramp(0, 11, f);
    float form  = ramp(4, 28, f);
    float pull  = ramp(44, 59, f);
    float lock  = ramp(64, 76, f);
    float split = (1. - lock) * (1.37 - .73 * form + .64 * pull);
    float shake = pulse(f, 0, 6, 19, 33);
    float tick  = floor(f / 4.);
    // Major breaks are held on their own beats. Thin dropouts share their displacement.
    float y      = q.y;
    float slab   = band(y, -267, -160, w) - .73 * band(y, 38, 183, w) + .42 * band(y, 313, 344, w);
    float h      = hash(float2(floor(y / 19.), tick));
    float j      = hash(float2(floor(y / 4.), tick + 21));
    float glitch = slab * (1. - 1.67 * step(14., f));
    glitch += step(.86, h) * (h - .93) * 10. + step(.955, j) * (j - .977) * 51.;
    float  dx      = shake * (368. * clamp(glitch, -1.21, 1.21) + 31. * (j - .5) * step(.8, h));
    float2 r       = p - float2(dx, 0);
    float2 offset1 = float2(-122, -52), offset2 = float2(113, -73), offset3 = float2(22, 112);
    float  jitter = (h - .5) * shake * step(.71, h);
    float2 v1     = offset1 * split + float2(98, 18) * jitter;
    float2 v2     = offset2 * split - float2(172, 0) * jitter;
    float2 v3     = offset3 * split + float2(19, -26) * jitter;
    float  fill   = ramp(4. + 7. * h, 22. + 6. * h, f);
    Layer  a = plate(r - v1, w, fill), b = plate(r - v2, w, fill), c = plate(r - v3, w, fill);
    float3 film  = float3(a.light, b.light, c.light);
    float3 dye   = float3(a.ink * (1. - .91 * b.cover) * (1. - c.cover),
                          b.ink * (1. - .91 * c.cover) * (1. - a.cover),
                          c.ink * (1. - .91 * a.cover) * (1. - b.cover));
    float3 value = film + 1.12 * dye + float3(a.bloom, b.bloom, c.bloom);
    float3 amber = float3(1., .52, .016), ice = float3(.01, .88, 1.), iris = float3(.48, .052, 1.);
    float3 rgb = value.x * amber + value.y * ice + value.z * iris;
    // White point is set by the three emitters occupying the same location.
    rgb /= lerp(1.25, amber + ice + iris, ramp(.75, 0., split));
    float3 fog = amber * oval(q - v1, float2(328, 303)) + ice * oval(q - v2, float2(342, 312)) +
                 iris * oval(q - v3, float2(385, 333));
    rgb += .058 * fog;
    float ground = gauss((foot(p) - 13.) / 67.);
    rgb += ground * .11 *
           (amber * gauss((q.x + 254.) / 207.) + ice * gauss((q.x - 252.) / 202.) + iris * gauss(q.x / 189.));
    float needle = band(y, 38., 41., w) + band(y, -168., -164., w) + band(y, 179., 181., w);
    rgb += shake * needle * gauss((q.x - dx * .61) / 533.) * lerp(ice, amber, step(y, 0.)) * .76;
    rgb *= ramp(1280., 1040., abs(q.x));
    rgb *= 1. - shake * step(.982, j) * .87;
    float3 exposure = shoulder(rgb * on * (.9 + .34 * strike));
    return lerp(exposure, neutral, ramp(72., 76., f));
}
