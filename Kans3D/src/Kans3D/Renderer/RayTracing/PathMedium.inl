R"(
#ifndef KANS_CDF
#define PATH_FOG
struct Volume { mat4 worldToLocal; vec4 albedoDensity; vec4 shapeFalloff; vec4 noise; vec4 scroll; };
layout(set=0,binding=12,std140) uniform PathFog {
    vec4 medium,albedoG,noise,scroll,eye;
} f;
layout(set=0,binding=13,std140) uniform FogVolumes { Volume volumes[32]; };
layout(set=0,binding=14) uniform sampler3D densityNoise;
)"
#include "../Lighting/FogDensity.inl"
    R"(
float phasePDF(vec3 v,vec3 l){
    float g=f.albedoG.w,h=1.+g*g+2.*g*clamp(dot(v,l),-1.,1.);
    return (1.-g*g)/(4.*PI*h*sqrt(h));
}
vec3 phaseDirection(vec3 v){
    float g=f.albedoG.w,u=2.*random01()-1.;
    // Inverse HG CDF with the common factor g cancelled.
    float z=(2.*u+g*(3.+u*u+g*(2.*u+g*(u*u-1.))))/(2.*square(1.+g*u));
    float a=2.*PI*random01();
    return frame(-v)*vec3(sqrt(max(0.,1.-z*z))*vec2(cos(a),sin(a)),clamp(z,-1.,1.));
}
float opticalSample(){
    return -log(max(5.96046448e-8,random01()));
}
bool clipVolume(int i,vec3 x,vec3 d,inout float a,inout float b){
    mat4 m=volumes[i].worldToLocal;
    vec3 p=2.*(m*vec4(x,1)).xyz,r=2.*mat3(m)*d;
    if(volumes[i].shapeFalloff.x>.5){
        float rr=dot(r,r),t=-dot(p,r)/rr;
        float h=1.-dot(p+t*r,p+t*r);
        if(h<=0.)return false;
        float w=sqrt(h/rr);
        a=max(a,t-w);b=min(b,t+w);
    }else for(int k=0;k<3;k++){
        if(r[k]==0.){
            if(abs(p[k])>1.)return false;
        }else{
            vec2 t=(vec2(-1,1)-p[k])/r[k];
            a=max(a,min(t.x,t.y));b=min(b,max(t.x,t.y));
        }
    }
    return b>a;
}
// sigma(t)=s exp(k t), tau(t)=s expm1(k t)/k, t=log1p(k tau/s)/k.
float depthIntegral(float s,float k,float len){
    if(k==0.)return s*min(len,1e30/max(s,1.));
    float z=k*len;
    if(abs(z)<.001)return s*len*(1.+z*(.5+z/6.));
    return s*(exp(z)-1.)/k;
}
float invertDepth(float s,float k,float tau){
    float t=tau/s,z=k*t;
    if(abs(z)<.001)return t*(1.-z*(.5-z/3.));
    return log(max(1e-30,1.+z))/k;
}
float nullWeight(float tr,float accept){
    tr*=1.-accept;
    if(tr>=.001)return tr;
    return random01()<tr*1000.?.001:0.;
}
float track(vec3 x,vec3 d,inout float limit,bool shadow,out vec3 tint){
    float tr=1.,base=f.medium.x*f.medium.w;
    tint=vec3(0);
    if(base>0.){
        float k=-f.medium.y*d.y,h=-f.medium.y*(x.y-f.medium.z);
        bool noisy=f.noise.z>0.;
        if(shadow&&limit>=1e25&&k>=0.)return 0.;
        float a=0.;
        for(int part=0;part<3&&a<limit;part++){
            float b=limit,slope=k;
            if(h>heightCeiling||(h==heightCeiling&&k>=0.)){
                slope=0.;
                if(k<0.)b=min(b,a+(heightCeiling-h)/k);
            }else if(h<heightFloor||(h==heightFloor&&k<=0.)){
                if(k<0.&&limit>=1e25)break;
                slope=0.;
                if(k>0.)b=min(b,a+(heightFloor-h)/k);
            }else if(k!=0.)b=min(b,a+((k>0.?heightCeiling:heightFloor)-h)/k);
            float s=base*exp(clamp(h,heightFloor,heightCeiling))*(noisy?noisePeak:1.);
            float tau=depthIntegral(s,slope,b-a);
            if(shadow&&!noisy)tr*=exp(-tau);
            else{
                float u=opticalSample();
                while(u<tau){
                    float t=a+invertDepth(s,slope,u);
                    float accept=noisy?globalNoise(x+d*t)/noisePeak:1.;
                    if(shadow)tr=nullWeight(tr,accept);
                    else if(!noisy||random01()<accept){
                        limit=t;tint=f.albedoG.rgb;break;
                    }
                    if(tr==0.)return 0.;
                    u+=opticalSample();
                }
            }
            h=h<heightFloor?heightFloor:h>heightCeiling?heightCeiling:k>0.?heightCeiling:heightFloor;
            a=b;
        }
    }
    for(int i=0;i<int(f.noise.w);i++){
        float a=0.,b=limit;
        if(!clipVolume(i,x,d,a,b))continue;
        vec4 vn=volumes[i].noise;
        bool noisy=vn.z<0.?f.noise.z>0.:vn.z>0.;
        float bound=volumes[i].albedoDensity.w*(noisy?noisePeak:1.);
        float rate=bound*f.medium.w;
        if(shadow&&!noisy&&volumes[i].shapeFalloff.y==0.){
            tr*=exp(-rate*(b-a));continue;
        }
        float tau=rate*(b-a),u=opticalSample();
        while(u<tau){
            float t=a+u/rate;
            vec3 p=x+d*t;
            float accept=volumeDensity(i,p,vn.z<0.?globalNoise(p):1.)/bound;
            if(shadow)tr=nullWeight(tr,accept);
            else if(random01()<accept){
                limit=t;tint=volumes[i].albedoDensity.rgb;break;
            }
            if(tr==0.)return 0.;
            u+=opticalSample();
        }
    }
    return tr;
}
float transmission(vec3 x,vec3 d,float t){
    vec3 ignored;
    return track(x,d,t,true,ignored);
}
#endif
)"
