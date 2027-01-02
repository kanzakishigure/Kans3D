// Compiled with GLM on the CPU and embedded into the particle expansion
// compute shader. Both paths sweep a pair of edges along each strip.
KANS_RIBBON_FUNCTION(
    vec3 RibbonSide(vec3 facing, vec3 tangent, vec3 fallback)
    {
        vec3 side = cross(facing, tangent);
        return dot(side, side) > 1e-12f ? normalize(side) : fallback;
    }
    vec3 RibbonEdge(vec3 center, vec3 side, float halfWidth, float across)
    {
        return center + side * ((2.0f * across - 1.0f) * halfWidth);
    }
)
