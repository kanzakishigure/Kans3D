R"(
#version 460
#extension GL_EXT_buffer_reference2 : require
#define KANS_PATH
#include <Kans3D/RainExposure.glsl>
#define KANS_RAY_GEOMETRY
#ifdef MATERIALS
#define KANS_BINDLESS_STANDARD
#define KANS_RAY_ALPHA
#include <Kans3D/StandardMaterial.glsl>
#include <Kans3D/SurfaceDetail.glsl>
#endif
struct Surface { mat4 model; uvec4 data; };
layout(set=0,binding=4,std430) readonly buffer Instances { Surface surfaces[]; };
#ifdef KANS_CDF
)"
#include "PathRandom.inl"
    R"(
#endif
#include <Kans3D/RayQuery.glsl>
layout(local_size_x=8,local_size_y=8) in;
#ifndef KANS_CDF
layout(set=0,binding=0) uniform accelerationStructureEXT scene;
#endif
layout(set=0,binding=1,rgba16f) uniform writeonly image2D hdr;
layout(set=0,binding=5,rgba32f) uniform image2D history;
layout(set=0,binding=6) uniform samplerCube sky;
layout(set=0,binding=10) uniform sampler2D brdfLut;
struct Light {
    vec4 pos, dir, energy, axisX, axisY, scales;
    uvec4 info;
};
layout(set=0,binding=7,std430) readonly buffer Sources { Light lights[]; };
layout(set=0,binding=8,std430) buffer Distribution { float cdf[]; };
layout(set=0,binding=9,std140) uniform Camera {
    mat4 invVP;
    vec4 env, background;
    uvec4 samples, counts;
    vec4 options;
};
layout(push_constant) uniform Mode { uint phase; };
const float PI=3.14159265359;
const float EPS=.0001;
float luminance(vec3 c){return dot(c,vec3(.2126,.7152,.0722));}
float square(float x){return x*x;}
mat3 frame(vec3 n){
    vec3 t=normalize(cross(abs(n.z)<.99?vec3(0,0,1):vec3(1,0,0),n));
    return mat3(t,cross(n,t),n);
}
vec2 disk(){
    float a=2.*PI*random01();
    return sqrt(random01())*vec2(cos(a),sin(a));
}
vec3 cone(vec3 n,float width){
    float z=1.-width*random01(), a=2.*PI*random01();
    return frame(n)*vec3(sqrt(max(0.,1.-z*z))*vec2(cos(a),sin(a)),z);
}
vec3 read3(KansVertices v,uint i){return vec3(v.values[i],v.values[i+1],v.values[i+2]);}
vec3 vertex(uint k,uint i){
    KansGeometry g=sections[k];
    return (surfaces[k].model*vec4(read3(g.positions,KansVertex(g,i)*g.normalStride/4),1)).xyz;
}
struct BSDF {vec3 n,coatN,base,emission,sheen; float metal,alpha,coat,coatA,sheenR,puddle,transmission; vec3 backlight; float skyScale; vec3 f0;};
#ifdef MATERIALS
#define TEX(id,uv) textureLod(kans_MaterialTextures[nonuniformEXT(id)],uv,0.)
uint pathMaterial(uint k){
#ifdef PATH_STANDARD
    return materialIndex;
#else
    return surfaces[k].data.x;
#endif
}
vec2 coords(uint k,uint i,vec3 w){
    KansGeometry g=sections[k];
    vec2 uv=KansUV(g,i)*w.x+KansUV(g,i+1)*w.y+KansUV(g,i+2)*w.z;
    KansStandardParameters p=kans_Materials[pathMaterial(k)].Parameters;
    return KansStandardUV(KansHitUV(g,uv),p.UVTiling,p.UVOffset);
}
#endif
#if defined(PATH_STANDARD) || defined(PATH_SUBSURFACE)
BSDF surfaceAt(uint k,uint first,vec3 w,vec3 v,vec3 world){
    KansGeometry g=sections[k];
    vec3 n=vec3(0);
    vec4 tangent=vec4(0), color=vec4(0);
    for(uint j=0;j<3;j++){
        uint ix=KansVertex(g,first+j);
        n+=w[j]*read3(g.normals,ix*(g.normalStride/4));
        if(g.stride>=64){
            uint t=ix*(g.stride/4)+12;
            tangent+=w[j]*vec4(read3(g.vertices,t),g.vertices.values[t+3]);
            color+=w[j]*vec4(read3(g.vertices,t-4),g.vertices.values[t-1]);
        }
    }
    mat3 m=mat3(surfaces[k].model);
    n=normalize(transpose(inverse(m))*n);
    if(g.spriteRepeat.z!=0.) {
        vec2 flip=sign((g.spriteRect.zw-g.spriteRect.xy)*g.spriteRepeat.xy);
        tangent.xyz*=flip.x;
        tangent.w*=flip.x*flip.y;
        if(g.spriteNormal.w>0.) n=normalize(g.spriteNormal.xyz);
    }
    if(dot(n,v)<0.) n=-n;
    BSDF b=BSDF(n,n,g.baseColor.rgb,g.emission.rgb*g.emission.a,vec3(0),-1.,1.,0.,1.,1.,0.,1.,vec3(0),env.y,vec3(.04));
#ifdef MATERIALS
    if(pathMaterial(k)!=0xffffffffu){
        KansStandardMaterial r=kans_Materials[pathMaterial(k)];
        KansStandardParameters p=r.Parameters;
        vec2 uv=coords(k,first,w);
        if(p.TransmissionEnabled>=.5)
            b.backlight=p.TransmissionColor*p.TransmissionStrength*TEX(r.SurfaceTextures.w,uv).rgb;
        b.base=p.BaseColor.rgb*TEX(r.Textures.x,uv).rgb*(g.spriteRepeat.z!=0.?g.spriteColor.rgb:KansStandardTint(color,p.VertexColorStrength).rgb);
        if(g.spriteRepeat.z==2.) {
            b.emission=b.base;
            b.base=vec3(0);
            b.metal=1.;
            b.backlight=vec3(0);
            return b;
        }
        b.emission=p.EmissiveColor*p.EmissiveIntensity*TEX(r.EmissiveTexture.x,uv).rgb;
        vec4 mr=TEX(r.Textures.z,uv);
        b.metal=p.Metallic*mr.b;
        float roughness=p.Roughness*mr.g;
        vec3 t=m*tangent.xyz;
        t-=n*dot(n,t);
        t=length(t)>.00001?normalize(t):frame(n)[0];
        mat3 basis=mat3(t,cross(n,t)*(tangent.w<0.?-1.:1.),n);
        vec3 norm=TEX(r.Textures.y,uv).xyz*2.-1.;
        if(norm.z==-1.)norm.z=sqrt(max(0.,1.-dot(norm.xy,norm.xy)));
        norm.xy*=p.NormalStrength;
#ifdef PATH_STANDARD
        if(p.DetailNormalStrength>0.)
#endif
        {
            vec3 detail=TEX(r.SurfaceTextures.y,uv*p.DetailUVTiling).xyz*2.-1.;
            if(detail.z==-1.)detail.z=sqrt(max(0.,1.-dot(detail.xy,detail.xy)));
            detail.xy*=p.DetailNormalStrength;
            if(p.DetailNormalStrength>0.)norm=KansBlendDetailNormal(norm,detail);
        }
        b.n=normalize(basis*norm);
        float wet=clamp(p.Wetness+options.w*KansRainExposure(world)*p.ReceiveSceneWetness,0.,1.);
        b.puddle=smoothstep(min(p.PuddleLevel,.99999),1.,wet)*smoothstep(.6,.95,n.y)*TEX(r.SurfaceTextures.z,uv).r;
        KansApplyWetness(wet,b.puddle,b.metal,n,b.base,roughness,b.n);
        if(env.y!=background.w)
            b.skyScale=mix(env.y,background.w,1.-smoothstep(.045,.2,roughness));
        b.alpha=square(clamp(roughness,.045,1.));
#ifdef PATH_STANDARD
        if(p.ClearcoatStrength!=0.)
#endif
        {
            vec2 coat=TEX(r.EmissiveTexture.y,uv).rg;
            b.coat=p.ClearcoatStrength*coat.r;
            b.coatA=square(clamp(p.ClearcoatRoughness*coat.g,.045,1.));
            b.coatN=normalize(basis*(TEX(r.EmissiveTexture.z,uv).xyz*2.-1.));
        }
#ifdef PATH_STANDARD
        if(any(notEqual(p.SheenColor,vec3(0))))
#endif
        {
            vec4 sheen=TEX(r.EmissiveTexture.w,uv);
            b.sheen=p.SheenColor*sheen.rgb;
            b.sheenR=p.SheenRoughness*sheen.a;
        }
    }
#endif
    return b;
}
#endif
#ifdef PATH_STANDARD
#define KANS_EVALUATE pathSurface
KansSurface pathSurface(KansSurfaceInput i){
    uint k=records[i.InstanceIndex].z+gl_GeometryIndexEXT;
    vec3 w=vec3(1.-bary.x-bary.y,bary);
    BSDF b=surfaceAt(k,3u*gl_PrimitiveID,w,i.ViewDirection,i.WorldPosition);
    KansSurface s=KansDefaultSurface(i);
    s.Normal=b.n;
    s.CoatNormal=b.coatN;
    s.BaseColor=b.base;
    s.Emission=b.emission;
    s.Sheen=b.sheen;
    s.Metallic=b.metal;
    s.Roughness=sqrt(b.alpha);
    s.Coat=b.coat;
    s.CoatRoughness=sqrt(b.coatA);
    s.SheenRoughness=b.sheenR;
    s.Puddle=b.puddle;
    s.Transmission=b.backlight;
    KansStandardMaterial row=kans_Materials[materialIndex];
    s.Opacity=row.Parameters.BaseColor.a*TEX(row.Textures.x,coords(k,3u*gl_PrimitiveID,w)).a;
    return s;
}
#endif
#ifdef KANS_HIT_LIGHTING
BSDF pathBSDF(vec3 v){
    KansSurface s=KansUnpackSurface(kansPayload.value);
    vec3 n=normalize(s.Normal);
    float peak=max(max(s.Sheen.r,s.Sheen.g),s.Sheen.b);
    float attenuation=peak>0.?1.-peak*textureLod(brdfLut,vec2(max(dot(n,v),0.),s.SheenRoughness),0.).b:1.;
    float scale=mix(env.y,background.w,1.-smoothstep(.045,.2,s.Roughness));
    return BSDF(n,normalize(s.CoatNormal),s.BaseColor,s.Emission,s.Sheen,s.Metallic,
        square(clamp(s.Roughness,.045,1.)),s.Coat,square(clamp(s.CoatRoughness,.045,1.)),
        s.SheenRoughness,s.Puddle,attenuation,s.Transmission,scale,s.F0);
}
#endif
// Heitz visible GGX: stretch, sample the projected hemisphere, unstretch.
vec3 visible(vec3 n,vec3 v,float a){
    mat3 f=frame(n);
    vec3 h=normalize((v*f)*vec3(a,a,1));
    vec3 x=h.z<.99999?normalize(cross(vec3(0,0,1),h)):vec3(1,0,0);
    vec2 d=disk();
    d.y=mix(sqrt(1.-d.x*d.x),d.y,.5+.5*h.z);
    vec3 q=x*d.x+cross(h,x)*d.y+h*sqrt(max(0.,1.-dot(d,d)));
    return reflect(-v,f*normalize(vec3(a*q.xy,max(0.,q.z))));
}
float smith(float c,float a){return 2.*c/(c+sqrt(c*c+a*a*(1.-c*c)));}
float ggx(vec3 n,float a,vec3 v,vec3 l,vec3 h,out float pdf){
    float nv=dot(n,v),nl=dot(n,l);
    pdf=0.;
    if(nv<=0.||nl<=0.)return 0.;
    float nh=max(0.,dot(n,h));
    float D=square(a)/(PI*square(1.-nh*nh+square(a*nh)));
    pdf=D*smith(nv,a)/(4.*nv);
    return pdf*smith(nl,a);
}
vec3 probabilities(BSDF b){
    float c=b.coat*.25,s=b.metal<0.?0.:mix(.45,.95,b.metal);
    return vec3((1.-s)*(1.-c),s*(1.-c),c);
}
vec3 scatter(BSDF b,vec3 v){
    vec3 p=probabilities(b);
    float u=random01();
    if(any(greaterThan(b.backlight,vec3(0)))) {
        if(u<.5) {
            vec2 diskPoint=disk();
            return frame(-b.n)*vec3(diskPoint,sqrt(max(0.,1.-dot(diskPoint,diskPoint))));
        }
        u=2.*u-1.;
    }
    if(u<p.x){
        vec2 d=disk();
        return frame(b.n)*vec3(d,sqrt(1.-dot(d,d)));
    }
    return u<p.x+p.y?visible(b.n,v,b.alpha):visible(b.coatN,v,b.coatA);
}
#ifdef PATH_SUBSURFACE
float localDiffuse=1.;
vec3 exitPlane;
#endif
// Return f times projected cosine. Keep diffuse and specular separate for light scales.
vec3 evalBSDF(BSDF b,vec3 v,vec3 l,out vec3 spec,out float pdf){
    float nl=max(0.,dot(b.n,l)),nv=max(0.,dot(b.n,v));
    pdf=nl/PI;
    spec=vec3(0);
    #ifdef PATH_SUBSURFACE
    if(b.metal<0. && dot(exitPlane,l)<=0.){
        pdf=0.;
        return vec3(0);
    }
#endif
    if(b.metal<0.)return b.base*pdf;
    bool thin=any(greaterThan(b.backlight,vec3(0)));
    if(thin && dot(b.n,l)<0.) {
        pdf=-.5*dot(b.n,l)/PI;
        return b.backlight*(2.*pdf);
    }
    vec3 h=normalize(v+l);
    float a,c,f=pow(clamp(1.-dot(v,h),0.,1.),5.);
    vec3 f0=mix(mix(b.f0,b.base,b.metal),vec3(.02),b.puddle);
    vec3 F=mix(f0,vec3(1),f);
    float coat=b.coat*mix(.04,1.,f);
    spec=b.transmission*F*ggx(b.n,b.alpha,v,l,h,a);
    float inv=1./max(.001,square(b.sheenR));
    float charlie=(2.+inv)*pow(max(0.,1.-square(dot(b.n,h))),.5*inv)/(2.*PI);
    spec+=b.sheen*charlie*nl/max(.0001,4.*(nl+nv-nl*nv));
    spec=spec*(1.-coat)+coat*ggx(b.coatN,b.coatA,v,l,h,c);
    pdf=dot(probabilities(b),vec3(pdf,a,c));
    if(thin) pdf*=.5;
    return
#ifdef PATH_SUBSURFACE
        localDiffuse*
#endif
        b.transmission*b.base*(1.-b.metal)*(1.-F)*(1.-coat)*nl/PI;
}
)"
