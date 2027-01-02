layout(set = 1, binding = 0, std140) uniform ToonMaterial
{
    vec3 LitColour;
    vec3 ShadeColour;
} u_Toon;

KansSurface Surface(KansSurfaceInput i)
{
    KansSurface s = KansDefaultSurface(i);
    s.BaseColor = u_Toon.LitColour;
    s.ShadingModel = 1u;
    return s;
}
