#include <ToonLighting/ToonSurface.glsl>

// A material can replace this graph with its own ramps and light maps.
vec3 MyGraph(vec3 N, vec3 lightDirection)
{
    ToonLightParams ramp = ToonDefaultParams();
    ramp.Steps = 2;
    return mix(u_Toon.ShadeColour, u_Toon.LitColour, ToonDiffuseRamp(dot(N, lightDirection), ramp));
}

vec3 Lighting(KansSurface s, KansLightingContext context)
{
    vec3 WorldPosition = context.Input.WorldPosition;
    vec3 N = s.Normal;
    vec3 viewDir = context.ViewVector;
    vec3 referencePoint = context.ReferencePoint;
    ToonSurfaceParams p = ToonSurfaceDefaultParams();
    p.MaxElevation = 40.0;
    p.MaxBrightness = 2.0;
    ToonMainLight m = ToonSelectMainLight(referencePoint, p);
    vec3 lit = MyGraph(N, m.Direction);
    vec3 shade = m.Found ? MyGraph(N, -m.Direction) : u_Toon.ShadeColour;
    float vis = ToonMainLightVisibility(m, WorldPosition, N);
    vec3 ambient = max(shade * p.AmbientStrength * KansAmbientIrradiance(WorldPosition,N,normalize(viewDir)), shade * p.ShadeFloor);
    vec3 base = ambient + mix(shade * dot(m.Radiance, TOON_SURFACE_LUMA), lit * m.Radiance, vis);
    vec3 colour = base + ToonFillLift(WorldPosition, N, viewDir, base, lit, m, p);
    return ToonSurfaceCapBrightness(colour, p.MaxBrightness);
}
