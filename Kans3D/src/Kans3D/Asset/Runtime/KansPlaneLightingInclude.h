R"(#ifndef KANS_PLANE_LIGHTING
#define KANS_PLANE_LIGHTING
#include <Kans3D/ClusterLights.glsl>
// Offsets are relative to the start of the optional plane section of Lists.
int planeWord(int i) { return kans_ClusterLights.Lists[kans_ClusterLights.Counts.w - 1 + i]; }
float planeReal(int i) { return intBitsToFloat(planeWord(i)); }
vec2 planePair(int i) { return vec2(planeReal(i),planeReal(i+1)); }
int KansPlaneFlags(int slot) {
    return kans_ClusterLights.Counts.w == 0 ? 0 : planeWord(5+4*(slot-1));
}
bool planeReaches(int table, int layer) {
    if (table == 0) return true;
    int count = planeWord(table);
    for (int j=1;j<=count;++j) if (planeWord(table+j)==layer) return true;
    return false;
}
float planePolygon(int first,int count,vec2 p,float fade) {
    bool inside=false;
    float d=1e30;
    vec2 a=planePair(first+2*(count-1));
    for(int j=0;j<count;++j) {
        vec2 b=planePair(first+2*j), edge=b-a;
        vec2 v=p-a;
        if ((a.y>p.y)!=(b.y>p.y) && v.x < edge.x*v.y/edge.y) inside=!inside;
        vec2 sep=v-edge*clamp(dot(v,edge)/max(dot(edge,edge),1e-20),0.,1.);
        d=min(d,dot(sep,sep));
        a=b;
    }
    return inside || d==0. ? 1. : (fade>0. ? 1.-smoothstep(0.,fade,sqrt(d)) : 0.);
}
float planeTexel(int first,ivec2 size,ivec2 coord) {
    coord=clamp(coord,ivec2(0),size-1);
    int index=coord.x+size.x*coord.y;
    return float((planeWord(first+(index>>2)) >> (8*(index&3))) & 255)/255.;
}
float planeWeight(int k,vec2 p,vec2 v,float dist) {
    int shape=planeWord(k);
    if(shape==1) return 1.;
    if(shape==2) return planePolygon(planeWord(k+15),planeWord(k+16),p,planeReal(k+14));
    if(shape==3) {
        vec2 uv=vec2(dot(v,planePair(k+25)),dot(v,planePair(k+27)))+.5;
        if(any(greaterThan(abs(uv-.5),vec2(.5)))) return 0.;
        ivec2 size=ivec2(planeWord(k+23),planeWord(k+24));
        vec2 pt=uv*vec2(size)-.5;
        ivec2 q=ivec2(floor(pt));
        int m=planeWord(k+15);
        vec2 f=fract(pt);
        return mix(mix(planeTexel(m,size,q),planeTexel(m,size,q+ivec2(1,0)),f.x),
                   mix(planeTexel(m,size,q+ivec2(0,1)),planeTexel(m,size,q+1),f.x),f.y);
    }
    float radius=planeReal(k+8);
    if(dist>=radius) return 0.;
    float inner=planeReal(k+9);
    float weight=inner>=radius ? 1. : 1.-smoothstep(inner,radius,dist);
    float edge=planeReal(k+12);
    if(edge > -1. && dist>0.) {
        float cone=dot(v/dist,planePair(k+10)), full=planeReal(k+13);
        weight*=full<=edge ? step(edge,cone) : smoothstep(edge,full,cone);
    }
    return weight;
}
float planeCross(vec2 a,vec2 b) { return a.x*b.y-a.y*b.x; }
float planeBlocked(int bins,vec2 ray,int owner) {
    int sector=int(floor(atan(ray.y,ray.x)*(64./6.28318530718)));
    int list=planeWord(bins+((sector+64)&63)), count=planeWord(list);
    for(int i=1;i<=count;++i) {
        int edge=planeWord(list+i);
        if(owner!=0 && planeWord(edge+4)==owner) continue;
        vec2 a=planePair(edge), d=planePair(edge+2);
        float det=planeCross(ray,d);
        if(abs(det)<1e-12) continue;
        float t=planeCross(a,d)/det;
        float u=planeCross(a,ray)/det;
        if(t>0. && t<1. && u>=0. && u<=1.) return 1.;
    }
    return 0.;
}
float planeShadow(int k,vec2 v,int owner) {
    int bins=planeWord(k+21);
    float width=planeReal(k+20);
    float result=planeBlocked(bins,v,owner);
    if(width>0.) {
        vec2 stepRay=vec2(-v.y,v.x)*(width*.25);
        for(int i=1;i<=4;++i)
            result+=planeBlocked(bins,v+stepRay*i,owner)+planeBlocked(bins,v-stepRay*i,owner);
        result/=9.;
    }
    return 1.-result*planeReal(k+19);
}
vec3 KansPlaneShade(int slot,int flags,vec2 p,vec3 n,vec3 base,float mask) {
    if(kans_ClusterLights.Counts.w==0) return vec3(0);
    int receiver=5+4*(slot-1);
    int layer=planeWord(receiver+1), owner=planeWord(receiver+2), glow=planeWord(receiver+3);
    ivec2 cell=ivec2(clamp((p-planePair(1))*planePair(3),vec2(0),vec2(31,17)));
    int list=planeWord(planeWord(0)+cell.x+32*cell.y);
    int count=glow==0 ? planeWord(list) : 1;
    vec3 sum=vec3(0),factor=vec3(1),ambient=vec3(1);
    bool dark=false;
    for(int i=1;i<=count;++i) {
        int k=glow==0 ? planeWord(list+i) : glow;
        if(glow==0 && !planeReaches(planeWord(k+17),layer)) continue;
        vec2 v=p-planePair(k+2);
        float dist=length(v);
        float w=planeWeight(k,p,v,dist);
        if(w<=0.) continue;
        if((flags&1)!=0 && planeWord(k)!=1) {
            vec3 ray=vec3(-v,planeReal(k+7));
            w*=max(dot(n,ray)*inversesqrt(max(dot(ray,ray),1e-12)),0.);
        }
        if(planeWord(k+21)!=0 && dist>0. && planeReaches(planeWord(k+18),layer))
            w*=planeShadow(k,v,owner);
        vec3 light=vec3(planePair(k+4),planeReal(k+6));
        if(glow!=0) return light*w*planeReal(k+22);
        if(planeWord(k+1)!=0 && planeWord(k)==1) { ambient*=light; dark=true; }
        else if(planeWord(k+1)!=0) factor*=mix(vec3(1),light,w);
        else sum+=light*w;
    }
    return base*mix(vec3(1),(sum+(dark?ambient:vec3(0)))*factor,mask);
}
#endif
)"
