#version 450
#include <Kans3D/PostProcess.glsl>
layout(set=1,binding=0,std140) uniform Parameters {
    vec4 Ink, Shade, Light, Paper;
    float Pattern;
} p;
layout(location=0) out vec4 color;
void main()
{
    const int bayer[16] = int[16](0,8,2,10,12,4,14,6,3,11,1,9,15,7,13,5);
    ivec2 cell = ivec2(gl_FragCoord.xy) & 3;
    float threshold = (float(bayer[cell.y*4+cell.x])+0.5)/16.0;
    float luminance = dot(KansSceneColor(KansPostUV()).rgb,vec3(0.2126,0.7152,0.0722));
    int index = int(clamp(floor(3.0*luminance+mix(0.5,threshold,p.Pattern)),0.0,3.0));
    color = index == 0 ? p.Ink : index == 1 ? p.Shade : index == 2 ? p.Light : p.Paper;
}
