#pragma once
namespace Kans::RayShadowShaders
{
    constexpr char Common[] = R"(
layout(local_size_x=8,local_size_y=8) in;
struct Light {
    vec4 positionRange, directionCone, rightWidth, upHeight;
    vec4 settings; // kind, source radius (tan for sun), normal offset, distance limit
    ivec4 history;
};
layout(set=0,binding=4,std430) readonly buffer Lights { Light lights[]; };
layout(set=0,binding=5) uniform sampler2D Depth;
layout(set=0,binding=6) uniform sampler2D Normal;
layout(push_constant) uniform Camera { mat4 inverseVP; vec4 eye; ivec4 params; };
// Low 16 bits retain the exact half visibility, next 5 encode age 1..32.
// Width code 0 is invalid. Preserve 1/64 pixel steps up to 16 pixels
// (the spatial kernel saturates by then), then 1/16 through 64 pixels.
uint encodeHistory(float value,float age,float width) {
    uint code=width<0.?0u:1u+uint(round(min(width,16.)*64.+max(width-16.,0.)*16.));
    return packHalf2x16(vec2(value,0)) | (uint(age-1.)<<16) | (code<<21);
}
float historyWidth(uint data) {
    int q=int(data>>21)-1;
    return q<0?-1.:float(min(q,1024))/64.+float(max(q-1024,0))/16.;
}
vec3 decode(vec2 v) {
    vec2 f=v*2-1; vec3 n=vec3(f,1-abs(f.x)-abs(f.y));
    float t=clamp(-n.z,0,1); n.xy+=mix(vec2(t),vec2(-t),greaterThanEqual(n.xy,vec2(0)));
    return normalize(n);
}
vec3 position(ivec2 p,float d) {
    vec2 uv=(vec2(p)+.5)/textureSize(Depth,0);
    vec4 h=inverseVP*vec4(uv*2-1,d,1);
    return h.xyz/h.w;
}
float footprint(ivec2 p,float d,vec3 P) {
    return max(length(position(p+ivec2(1,0),d)-P),1e-6);
}
)";
    constexpr char Trace[]    = R"(
layout(set=0,binding=0) uniform accelerationStructureEXT scene;
layout(set=0,binding=1,r16f) uniform writeonly image2DArray Mask;
layout(set=0,binding=7,r16f) uniform writeonly image2DArray Width;
layout(set=0,binding=9,r16f) uniform writeonly image2DArray Thickness;
layout(set=0,binding=11,std430) readonly buffer Transport { float widths[]; };
layout(set=0,binding=8,std430) buffer Counter { uint rays; };
const float tau=6.283185307;
vec2 disk(vec2 u) { return sqrt(u.x)*vec2(cos(tau*u.y),sin(tau*u.y)); }
void tracePixel() {
    ivec3 p=ivec3(gl_GlobalInvocationID);
    if(any(greaterThanEqual(p,imageSize(Mask)))) return;
    if(params.z!=0) imageStore(Thickness,p,vec4(-1));
    vec4 nr=texelFetch(Normal,p.xy,0);
    float d=texelFetch(Depth,p.xy,0).r;
    Light l=lights[p.z];
    int kind=int(l.settings.x);
    vec3 P=position(p.xy,d);
    vec3 delta=l.positionRange.xyz-P;
    float dist=length(delta);
    if(d>=1 || (nr.a!=1 && nr.a!=3) || (kind!=0 && (dist<1e-5 ||
       (l.positionRange.w>0 && dist>l.positionRange.w) ||
       (kind==2 && dot(-delta/dist,l.directionCone.xyz)<l.directionCone.w)))) {
        imageStore(Mask,p,vec4(1)); imageStore(Width,p,vec4(-1)); return;
    }
    vec3 N=decode(nr.xy);
    float pixel=footprint(p.xy,d,P);
    if(nr.a==3 && dot(N,kind==0 ? -l.directionCone.xyz : delta)<0.) N=-N;
    precise vec3 origin=P+N*max(0.00005*max(1.,length(P-eye.xyz)),min(.25*pixel,l.settings.z));
    vec3 axis=kind==0 ? -l.directionCone.xyz : normalize(l.positionRange.xyz-origin);
    vec3 T=normalize(cross(axis,abs(axis.z)<.9?vec3(0,0,1):vec3(0,1,0)));
    vec3 B=cross(axis,T);
    precise vec2 seed=fract(vec2(dot(vec3(p),vec3(.06711056,.00583715,.413)),
                         dot(vec3(p),vec3(.75487766,.56984029,.317))));
    seed=fract(52.9829189*seed);
#ifdef WALL_QUERY
    if(params.z!=0 && dot(N,axis)<0. && (params.w==0 || ((p.x+p.y+params.x)&1)==0)){
        // Recover the receiver instance at the raster surface. Do not
        // infer ownership from the first hit towards the light.
        float bias=max(1e-5,pixel*.06);
        vec3 start=P-N*bias;
        rayQueryEXT query;
        rayQueryInitializeEXT(query,scene,gl_RayFlagsOpaqueEXT,0x0bu,start,0.,N,2.*bias);
        while(rayQueryProceedEXT(query)) {}
        if(rayQueryGetIntersectionTypeEXT(query,true)!=gl_RayQueryCommittedIntersectionNoneEXT){
            uint owner=rayQueryGetIntersectionInstanceCustomIndexEXT(query,true);
            float transport=widths[owner];
            float reach=16.*transport;
            // Decorrelate the checkerboard from the ordinary shadow sample.
            uint h=uint(p.x)+uint(p.y)*65537u+uint(p.z)*0x9e3779b9u;
            h=(h^(h>>16))*0x7feb352du;
            h=(h^(h>>15))*0x846ca68bu;
            h^=h>>16;
            vec2 shift=vec2(h&65535u,h>>16)/65536.;
            vec2 q=disk(fract(shift+vec2(.754877666,.569840296)*float(params.x)));
            float source=kind==0 ? l.settings.y : l.settings.y/max(dist,1e-5);
            float spread=min(.32,transport/max(pixel,1e-6));
            // Keep the scattering lobe inside the receiving surface. A ray
            // escaping immediately at grazing incidence produces a firefly.
            spread=min(spread,-.75*dot(axis,N));
            vec3 dir=normalize(axis+length(vec2(source,spread))*(T*q.x+B*q.y));
            float endT=kind==0 ? l.settings.w : min(dist,l.settings.w);
            float cursor=0., wall=0., transmission=0.;
            bool inside=true;
            for(int hit=0;hit<8 && cursor<endT && wall<reach;hit++){
                float stop=inside ? min(endT,cursor+reach-wall) : endT;
                rayQueryInitializeEXT(query,scene,gl_RayFlagsOpaqueEXT,0x0bu,start,cursor,dir,stop);
                while(rayQueryProceedEXT(query)) {}
                if(rayQueryGetIntersectionTypeEXT(query,true)==gl_RayQueryCommittedIntersectionNoneEXT){
                    if(!inside && wall>0.) transmission=.005/(.005+wall);
                    break;
                }
                if(rayQueryGetIntersectionInstanceCustomIndexEXT(query,true)!=owner) break;
                float t=rayQueryGetIntersectionTEXT(query,true);
                if(inside) wall+=t-cursor;
                if(wall>=reach) break;
                cursor=t+1e-6;
                inside=!inside;
            }
            imageStore(Thickness,p,vec4(transmission));
        }
    }
#endif
    float blocked=0, width=0;
    for(int i=0;i<params.y;++i) {
        vec2 u=fract(seed+vec2(.754877666,.569840296)*float(params.x*params.y+i));
        vec2 q=disk(u);
        float radius=l.settings.y;
        vec3 ray;
        if(kind==0) ray=axis+radius*(T*q.x+B*q.y);
        else {
            vec3 offset;
            if(kind<=2) {
                // Sample the solid angle subtended by the sphere.
                float cosine=sqrt(max(0.,1.-pow(min(radius/dist,1.),2.)));
                float z=mix(1.,cosine,u.x);
                vec3 dir=axis*z+sqrt(max(0.,1.-z*z))*(T*cos(tau*u.y)+B*sin(tau*u.y));
                offset=(dir-axis)*length(l.positionRange.xyz-origin);
            } else {
                if(kind==3) q=u*2-1;
                offset=l.rightWidth.xyz*l.rightWidth.w*q.x+l.upHeight.xyz*l.upHeight.w*q.y;
            }
            ray=l.positionRange.xyz+offset-origin;
        }
        float limit=kind==0 ? l.settings.w : min(length(ray),l.settings.w);
        // Only the denoiser consumes penumbra width. An unfiltered soft
        // sample needs the same binary visibility as a hard shadow.
        if(radius==0. || params.w==0) {
            if(KansAnyHit(scene,0x0bu,origin,0.,normalize(ray),limit)) blocked++;
            continue;
        }
        float hit;
        if(KansAnyHit(scene,0x0bu,origin,0.,normalize(ray),limit,hit)) {
            blocked++;
            width+=min(64.,hit*radius/(pixel*(kind==0 ? 1. : max(.001,dist-hit))));
        }
    }
    atomicAdd(rays,uint(params.y));
    imageStore(Mask,p,vec4(1.-blocked/params.y));
    imageStore(Width,p,vec4(width/max(blocked,1.)));
}
void main() {
    tracePixel();
}
)";
    constexpr char Temporal[] = R"(
layout(set=0,binding=10,std140) uniform PreviousCamera { mat4 oldInverseVP; vec4 jitter; };
layout(set=0,binding=0) uniform sampler2DArray Raw;
layout(set=0,binding=1) uniform sampler2DArray Width;
layout(set=0,binding=2) uniform sampler2D Velocity;
layout(set=0,binding=3) uniform usampler2DArray Previous;
layout(set=0,binding=7) uniform sampler2D OldSurface;
layout(set=0,binding=8,r32ui) uniform writeonly uimage2DArray History;
layout(set=0,binding=9,rgba16f) uniform writeonly image2D Surface;
void main() {
    ivec3 p=ivec3(gl_GlobalInvocationID);
    ivec2 extent=textureSize(Depth,0);
    if(any(greaterThanEqual(p.xy,extent))) return;
    float d=texelFetch(Depth,p.xy,0).r;
    vec3 P=position(p.xy,d);
    vec2 n=texelFetch(Normal,p.xy,0).rg;
    // Split depth so distant surfaces retain full reprojection precision.
    // The shadow dispatch already stored the shared surface for transmission.
    if(p.z==0 && params.z==0) {
        float high=unpackHalf2x16(packHalf2x16(vec2(d,0))).x;
        imageStore(Surface,p.xy,vec4(n,high,(d-high)*2048.));
    }
    float value=texelFetch(Raw,p,0).r;
    bool transmission=params.z!=0;
    float width=transmission ? (value<0.?-1.:1.) : texelFetch(Width,p,0).r;
    if(transmission) value=max(value,0.);
    float age=1.;
    int slice=params.z==2 ? -1 : lights[p.z].history.x;
    if(transmission && ((p.x+p.y+params.x)&1)!=0 && d<1.){
        float pixel=footprint(p.xy,d,P);
        vec3 normal=decode(n);
        // Fill the other half of the checkerboard before reprojection.
        float count=0.;
        bool horizontal=((p.x+params.x/2)&1)==0;
        for(int i=0;i<2;i++){
            ivec2 delta=(horizontal?ivec2(1,0):ivec2(0,1))*(1-2*i);
            ivec3 q=ivec3(clamp(p.xy+delta,ivec2(0),extent-1),p.z);
            float w=texelFetch(Raw,q,0).x;
            if(w<0.) continue;
            vec3 deltaP=position(q.xy,texelFetch(Depth,q.xy,0).x)-P;
            if(abs(dot(normal,deltaP))>pixel || dot(normal,decode(texelFetch(Normal,q.xy,0).xy))<.8) continue;
            value+=w;
            width=1.;
            count++;
        }
        value/=max(count,1.);
    }
    if(width>=0 && slice>=0) {
        vec2 motion=texelFetch(Velocity,p.xy,0).rg;
        vec2 uv=(vec2(p.xy)+.5)/extent+motion+jitter.xy;
        ivec2 prev=ivec2(floor(uv*extent));
        if(all(greaterThanEqual(prev,ivec2(0))) && all(lessThan(prev,extent))) {
            vec4 old=texelFetch(OldSurface,prev,0);
            old.z+=old.w/2048.;
            uint data=texelFetch(Previous,ivec3(prev,slice),0).r;
            vec3 h=vec3(unpackHalf2x16(data).x,1u+((data>>16)&31u),historyWidth(data));
            vec4 prevP=oldInverseVP*vec4((vec2(prev)+.5)/extent*2.-1.,old.z,1);
            if(old.z<1 && h.z>=0 && dot(decode(n),decode(old.xy))>.92 &&
               length(prevP.xyz/prevP.w-P)<(1.75+(transmission?min(4.,length(motion*extent)):0.))*footprint(p.xy,d,P)) {
                if(transmission){
                    age=min(8.,h.y+1.);
                    value=mix(h.x,value,1./age);
                }else{
                    float mean=0.;
                    for(int y=-1;y<=1;y++) for(int x=-1;x<=1;x++)
                        mean+=texelFetch(Raw,ivec3(clamp(p.xy+ivec2(x,y),ivec2(0),extent-1),p.z),0).x/9.;
                    float sigma=sqrt(max(0.,mean*(1.-mean)));
                    float span=2.*sigma+min(.35,.04*h.z);
                    age=min(32.,h.y+1.);
                    value=mix(clamp(h.x,mean-span,mean+span),value,1./age);
                    width=max(width,h.z*.9);
                }
            }
        }
    }
    imageStore(History,p,uvec4(encodeHistory(value,age,width)));
}
)";
    constexpr char Spatial[] = R"(
layout(set=0,binding=0) uniform sampler2DArray InputMask;
layout(set=0,binding=1) uniform usampler2DArray History;
layout(set=0,binding=2,r16f) uniform writeonly image2DArray Result;
void main() {
    ivec3 p=ivec3(gl_GlobalInvocationID);
    ivec2 extent=textureSize(Depth,0);
    if(any(greaterThanEqual(p.xy,extent))) return;
    uint data=texelFetch(History,p,0).r;
    float radius=historyWidth(data);
    if(radius<0.) { imageStore(Result,p,vec4(params.y==0?0.:1.)); return; }
    float v=params.z==0?unpackHalf2x16(data).x:texelFetch(InputMask,p,0).r;
    if(params.y==0){
        // Transmission is already diffused in screen space. Only suppress
        // the residual ray noise here, with a small depth-aware stencil.
        if(params.z==0){
            float center=texelFetch(Depth,p.xy,0).r;
            vec3 P=position(p.xy,center);
            vec3 normal=decode(texelFetch(Normal,p.xy,0).xy);
            float pixel=footprint(p.xy,center,P);
            float sum=1.;
            for(int i=0;i<4;i++){
                ivec2 delta=ivec2(i<2?1:0,i<2?0:1)*(1-2*(i&1));
                ivec3 q=ivec3(clamp(p.xy+delta,ivec2(0),extent-1),p.z);
                uint h=texelFetch(History,q,0).r;
                if(historyWidth(h)<0.) continue;
                vec3 deltaP=position(q.xy,texelFetch(Depth,q.xy,0).r)-P;
                if(abs(dot(normal,deltaP))>pixel) continue;
                v+=unpackHalf2x16(h).x;
                sum++;
            }
            v/=sum;
        }
        imageStore(Result,p,vec4(v));
        return;
    }
    for(int y=-1;y<=1;y++) for(int x=-1;x<=1;x++)
        radius=max(radius,historyWidth(texelFetch(History,ivec3(clamp(p.xy+ivec2(x,y),ivec2(0),extent-1),p.z),0).r));
    if(radius<.6) { imageStore(Result,p,vec4(v)); return; }
    float stepSize=clamp(radius*(params.z==0?.16:.32),1.,params.z==0?2.:5.);
    vec3 N=decode(texelFetch(Normal,p.xy,0).xy);
    float d=texelFetch(Depth,p.xy,0).x;
    vec3 P=position(p.xy,d);
    float scale=footprint(p.xy,d,P);
    float total=1.;
    for(int y=-2;y<=2;y++) for(int x=-2;x<=2;x++) {
        ivec3 q=p+ivec3(round(vec2(x,y)*stepSize),0);
        if((x==0 && y==0) || any(lessThan(q.xy,ivec2(0))) || any(greaterThanEqual(q.xy,extent))) continue;
        vec3 normal=decode(texelFetch(Normal,q.xy,0).xy);
        vec3 Q=position(q.xy,texelFetch(Depth,q.xy,0).x);
        float w=exp(-.5*float(x*x+y*y)-abs(dot(Q-P,N))/scale*4.)*pow(max(dot(normal,N),0.),32.);
        v+=(params.z==0?unpackHalf2x16(texelFetch(History,q,0).r).x:texelFetch(InputMask,q,0).r)*w;
        total+=w;
    }
    imageStore(Result,p,vec4(v/total));
}
)";
}
