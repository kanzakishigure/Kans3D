#version 450
#include <Kans3D/PostProcess.glsl>
layout(set=1,binding=0,std140) uniform Parameters {
    vec4 Colour;
    float Thickness, Depth, Normal, Stencil;
} p;
layout(location=0) out vec4 color;
void main()
{
    vec2 uv = KansPostUV();
    float z = KansLinearDepth(uv);
    vec3 n = KansWorldNormal(uv);
    uint id = KansCustomStencil(ivec2(gl_FragCoord.xy));
    float edge = 0.0;
    for (int i=0; i<8; ++i) {
        float angle = float(i)*0.7853981634;
        vec2 q = uv + round(vec2(cos(angle),sin(angle))*p.Thickness)*KansTexelSize();
        if (p.Depth > 0.0 && abs(z-KansLinearDepth(q)) > p.Depth*max(z,0.001)) edge = 1.0;
        if (p.Normal > 0.0 && 1.0-dot(n,KansWorldNormal(q)) > p.Normal) edge = 1.0;
        if (p.Stencil > 0.0 && id != KansCustomStencil(ivec2(q*KansViewportSize()))) edge = 1.0;
    }
    color = mix(KansSceneColor(uv),p.Colour,edge*p.Colour.a);
}
