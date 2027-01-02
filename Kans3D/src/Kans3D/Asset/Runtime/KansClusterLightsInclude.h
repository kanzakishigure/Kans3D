R"(#ifndef KANS3D_CLUSTER_LIGHTS_GLSL
#define KANS3D_CLUSTER_LIGHTS_GLSL
#define KANS_CLUSTER_SIZE ivec3(16,9,24)
#define KANS_CLUSTER_POINT_LIMIT 256
#define KANS_CLUSTER_LEGACY_POINTS 16
#define KANS_CLUSTER_EXTRA_POINTS (KANS_CLUSTER_POINT_LIMIT-KANS_CLUSTER_LEGACY_POINTS)
struct KansExtraPoint {
    vec4 PositionRange;
    vec4 Radiance;
    vec4 Specular;
    vec4 Scales; // Diffuse scale and point-shadow slot.
};
#ifdef KANS_CLUSTER_BUILD
#define KANS_CLUSTER_ACCESS writeonly
#else
#define KANS_CLUSTER_ACCESS readonly
#endif
layout(set=0,binding=40,std430) KANS_CLUSTER_ACCESS buffer KansClusterLights {
    mat4 ViewProjection;
    vec4 CameraDepth;
    vec4 Depth; // First depth, logarithmic step, inverse step, grid enabled.
    ivec4 Counts;
    KansExtraPoint Extra[KANS_CLUSTER_EXTRA_POINTS];
    int Lists[];
} kans_ClusterLights;
#ifndef KANS_CLUSTER_BUILD
int KansClusterCellAt(vec2 uv, float depth)
{
    if (kans_ClusterLights.Depth.w == 0.0 || depth < kans_ClusterLights.Depth.x - 1e-4) return -1;
    float slice = log(1.0 + max(depth - kans_ClusterLights.Depth.x, 0.0) * 10.0) * kans_ClusterLights.Depth.z;
    if (slice > float(KANS_CLUSTER_SIZE.z) + 1e-4) return -1;
    ivec3 cell = clamp(ivec3(uv * vec2(KANS_CLUSTER_SIZE.xy), slice), ivec3(0), KANS_CLUSTER_SIZE - 1);
    return (cell.z * KANS_CLUSTER_SIZE.y + cell.y) * KANS_CLUSTER_SIZE.x + cell.x;
}
int KansClusterCell(vec3 worldPos)
{
    if (kans_ClusterLights.Depth.w == 0.0) return -1;
    vec4 position = vec4(worldPos, 1);
    vec4 clip = kans_ClusterLights.ViewProjection * position;
    if (clip.w <= 0.0 || any(greaterThan(abs(clip.xy), vec2(clip.w)))) return -1;
    vec2 uv = clip.xy / clip.w * .5 + .5;
    return KansClusterCellAt(uv, dot(kans_ClusterLights.CameraDepth, position));
}
struct KansLightList { int Offset; int Count; };
KansLightList KansClusterList(int cell, int type, int total)
{
    if (cell < 0 || total == 0) return KansLightList(-1, total);
    ivec3 counts = kans_ClusterLights.Counts.xyz;
    int start = cell * (3 + counts.x + counts.y + counts.z);
    int offset = type == 0 ? 0 : type == 1 ? counts.x : counts.x + counts.y;
    return KansLightList(start + 3 + offset, kans_ClusterLights.Lists[start + type]);
}
int KansLightIndex(KansLightList lights, int entry)
{
    return lights.Offset < 0 ? entry : kans_ClusterLights.Lists[lights.Offset + entry];
}
#endif
#endif
)"
