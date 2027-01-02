R"(
const uint W=128,H=64,N=W*H;
vec3 environment(vec3 d){
    if(options.y==0.) return background.rgb;
    vec3 r=vec3(env.z*d.x-env.w*d.z,d.y,env.w*d.x+env.z*d.z);
    return textureLod(sky,r,0.).rgb;
}
vec3 cellDirection(uint i,vec2 jitter){
    vec2 uv=(vec2(i%W,i/W)+jitter)/vec2(W,H);
    float a=2.*PI*uv.x,y=2.*uv.y-1.,s=sqrt(max(0.,1.-y*y));
    return vec3(cos(a)*s,y,sin(a)*s);
}
float probability(uint offset,uint i,uint count){
    float total=cdf[offset+count-1];
    return total>0.?(cdf[offset+i]-(i==0?0.:cdf[offset+i-1]))/total:0.;
}
uint selectIndex(uint offset,uint count){
    float x=random01()*cdf[offset+count-1];
    uint lo=0,hi=count-1;
    while(lo<hi){
        uint i=(lo+hi)/2;
        if(cdf[offset+i]<=x)lo=i+1;else hi=i;
    }
    return lo;
}
float skyPDF(vec3 d){
    float u=fract(atan(d.z,d.x)/(2.*PI));
    uint i=min(W-1,uint(u*W))+W*min(H-1,uint((d.y*.5+.5)*H));
    return probability(0,i,N)*N/(4.*PI);
}
vec3 triangle(Light a,vec3 w,out vec3 normal,out float area){
    uint k=a.info.y,i=a.info.z*3;
    vec3 x=vertex(k,i),y=vertex(k,i+1),z=vertex(k,i+2);
    normal=cross(y-x,z-x);
    area=length(normal)*.5;
    normal/=max(1e-20,2.*area);
    return x*w.x+y*w.y+z*w.z;
}
vec3 emitted(Light a,vec3 w,bool average){
    vec3 e=a.energy.rgb;
#ifdef MATERIALS
    uint k=a.info.y;
    if(surfaces[k].data.x!=0xffffffffu && sections[k].emissionTexture!=0xffffffffu){
        uint id=sections[k].emissionTexture;
        vec2 uv=coords(k,a.info.z*3,w);
        if(average) e*=textureLod(kans_MaterialTextures[nonuniformEXT(id)],vec2(.5),32.).rgb;
        else {
            e*=TEX(id,uv).rgb;
            KansGeometry g=sections[k];
            if(g.alphaMaterial!=0xffffffffu){
                float opacity=TEX(kans_Materials[g.alphaMaterial].Textures.x,uv).a*g.factor;
                e*=g.cutoff<0.?opacity:step(g.cutoff,opacity);
            }
        }
    }
#endif
    return e;
}
void buildDistribution(){
    float sum=0.;
    if(phase==1){
        for(uint i=0;i<N;i++){
            sum+=options.z>0.?1.:max(0.,luminance(environment(cellDirection(i,vec2(.5)))))+.000001;
            cdf[i]=sum;
        }
    }
    sum=0.;
    for(uint j=0;j<counts.x;j++){
        Light a=lights[j];
        float power=a.energy.w;
        if(a.info.x==4){
            vec3 n;
            float area;
            triangle(a,vec3(1,0,0),n,area);
            power=2.*PI*area*max(.000001,luminance(emitted(a,vec3(1./3.),true)));
        }
        sum+=power;
        cdf[N+j]=sum;
    }
}
#ifdef KANS_CDF
void main(){if(gl_LocalInvocationIndex==0)buildDistribution();}
#else
float mis(float p,float q){
    if(counts.z==1)return 1.;
    if(counts.z==2)return 0.;
    return 1./(1.+square(q/max(p,1e-20)));
}
vec3 direct(BSDF b,vec3 x,vec3 v,vec3 d,float t,vec3 energy,vec2 scale,float p,bool delta,bool unshadowed){
    if(p<=0.||(!delta&&counts.z==2)||(!unshadowed&&KansAnyHit(scene,11u,x,EPS,d,t-EPS)))return vec3(0);
    vec3 spec;
#ifdef PATH_FOG
    energy*=transmission(x,d,t);
    if(b.alpha<0.){
        float phaseP=phasePDF(v,d);
        return energy*scale.x*phaseP*((delta?1.:mis(p,phaseP))/p);
    }
#endif
    float q;
    vec3 diffuse=evalBSDF(b,v,d,spec,q);
    return energy*(scale.x*diffuse+scale.y*spec)*((delta?1.:mis(p,q))/p);
}
// Analytic sources are additive. Evaluate the same solid-angle density
// for a generated direction and for a ray that intersects the source.
vec3 source(uint i,uint layers,BSDF b,vec3 x,vec3 v,bool generate,vec3 d,float limit,
            vec3 diffuse,vec3 spec,float q){
    Light a=lights[i];
    uint kind=a.info.x;
    if(kind!=4u && (a.info.y&layers)==0u)return vec3(0);
    float p=probability(N,i,counts.x),t=1e25;
    vec3 e=a.energy.rgb;
    bool delta=false;
    if(kind==0){
        float width=a.dir.w;
        delta=width==0.;
        if(generate)d=cone(a.dir.xyz,width);
        else if(delta||dot(d,a.dir.xyz)<1.-width)return vec3(0);
        if(!delta)p/=2.*PI*width;
    }else{
        vec3 r=a.pos.xyz-x;
        float dist=length(r);
        if(kind<4&&a.pos.w>0.)e*=square(max(0.,1.-pow(dist/a.pos.w,4.)));
        if(kind==1){
            float radius=a.axisX.w;
            if(dist==0.)return vec3(0);
            vec3 axis=r/dist;
            if(a.dir.w>=0.)e*=smoothstep(a.dir.w,a.axisY.w,dot(-axis,a.dir.xyz));
            delta=radius<=0.;
            if(delta){
                if(!generate)return vec3(0);
                d=axis;t=dist;e/=dist*dist;
            }else{
                float s=min(1.,radius/dist);
                float width=s*s/(1.+sqrt(1.-s*s));
                if(generate)d=cone(axis,width);
                float z=dot(r,d),h=radius*radius-dot(r-d*z,r-d*z);
                if(h<0.||z<=0.)return vec3(0);
                t=z-sqrt(h);
                p/=2.*PI*width;
                e/=PI*radius*radius;
            }
        }else{
            float area=a.axisX.w;
            vec3 normal=a.dir.xyz;
            if(kind==4){
                float u=sqrt(random01()),y=random01()*u;
                vec3 w=vec3(1.-u,y,u-y);
                r=triangle(a,w,normal,area)-x;
                e=emitted(a,w,false);
            }
            if(generate){
                if(kind!=4){
                    vec2 uv=kind==3?disk():2.*vec2(random01(),random01())-1.;
                    r+=a.axisX.xyz*uv.x+a.axisY.xyz*uv.y;
                }
                t=length(r);d=r/t;
            }else{
                t=dot(normal,r)/dot(normal,d);
                vec3 h=t*d-r;
                vec2 uv=vec2(dot(h,a.axisX.xyz)/dot(a.axisX.xyz,a.axisX.xyz),
                             dot(h,a.axisY.xyz)/dot(a.axisY.xyz,a.axisY.xyz));
                if(kind==3?dot(uv,uv)>1.:any(greaterThan(abs(uv),vec2(1))))return vec3(0);
            }
            float cosine=-dot(normal,d);
            if(a.info.w!=0)cosine=abs(cosine);
            if(cosine<=0.||area<=0.)return vec3(0);
            p*=t*t/(cosine*area);
        }
    }
    // Both light and continuation samples need a valid segment to the source.
    // Volumetric shadows only control blockers along that segment.
    if(!(t>2.*EPS)||isinf(t))return vec3(0);
    bool unshadowed=false;
#ifdef PATH_FOG
    unshadowed=b.alpha<0.&&kind<2&&a.scales.w>0.;
    if(b.alpha<0.&&kind!=4)a.scales.xy=vec2(a.scales.z);
#endif
    if(generate)return direct(b,x,v,d,t,e,a.scales.xy,p,delta,unshadowed);
    if(!unshadowed&&t>limit)return vec3(0);
#ifdef PATH_FOG
    e*=transmission(x,d,t);
#endif
    return (diffuse*a.scales.x+spec*a.scales.y)*e*(1.-mis(p,q))/q;
}
vec3 trace(vec3 x,vec3 d){
    vec3 sum=vec3(0),throughput=vec3(1);
    float previous=0.;
    vec3 skyWeight=vec3(background.w);
    KansRayHit hit;
#ifdef PATH_PAYLOAD
    pathBounce=0;
    rayOrdinal=0;
#endif
    bool found=KansClosestHit(scene,7u,x,EPS,d,1e30,0u,hit);
    for(uint depth=0;depth<=samples.z;depth++){
        vec3 v=-d;
        BSDF b;
        uint layers=0xffffffffu;
        float skyDiffuse=env.x;
#ifdef PATH_SUBSURFACE
        localDiffuse=1.;
#endif
#ifdef PATH_FOG
        float endT=found?hit.t:1e30,t=endT;
        vec3 tint;
        if(depth!=0||!found||f.scroll.w<=0.||
           random01()<smoothstep(0.,1.,length(x+d*t-f.eye.xyz)-f.scroll.w))
            track(x,d,t,false,tint);
        bool collision=t<endT;
        if(collision){
            if(depth==samples.z)break;
            throughput*=tint;
            if(all(equal(throughput,vec3(0))))break;
            x+=t*d;
            b.alpha=-1.;
            b.skyScale=env.x;
        }else
#endif
        {
            if(!found){
                vec3 miss=skyWeight*environment(d)*(depth==0?1.:1.-mis(skyPDF(d),previous));
                if(depth>1&&options.x>0.)miss*=min(1.,options.x/max(1e-9,luminance(miss)));
                sum+=miss;
                break;
            }
            uint k=hit.geometry;
            layers=records[surfaces[k].data.w>>1].w;
            b=pathBSDF(v);
            float weight=1.;
            if(depth>0&&surfaces[k].data.z!=0xffffffffu){
                uint i=surfaces[k].data.z+hit.primitive;
                vec3 n;
                float area;
                triangle(lights[i],vec3(1,0,0),n,area);
                weight=1.-mis(probability(N,i,counts.x)*hit.t*hit.t/max(1e-20,area*abs(dot(n,v))),previous);
            }
            vec3 emission=throughput*b.emission*weight;
            if(depth>1&&options.x>0.)emission*=min(1.,options.x/max(1e-9,luminance(emission)));
            sum+=emission;
            if(depth==samples.z)break;
            x+=hit.t*d;
#ifdef PATH_SUBSURFACE
            if(!subsurface(hit,x,v,b,throughput))break;
#endif
        }
        vec3 local=vec3(0);
        if(counts.x>0)local+=source(selectIndex(N,counts.x),layers,b,x,v,true,d,0.,vec3(0),vec3(0),0.);
        if(counts.w!=0&&counts.z!=2){
            vec3 l=cellDirection(selectIndex(0,N),vec2(random01(),random01()));
            local+=direct(b,x,v,l,1e25,environment(l),vec2(skyDiffuse,b.skyScale),skyPDF(l),false,false);
        }
        vec3 spec,diffuse;
#ifdef PATH_FOG
        if(collision){
            d=phaseDirection(v);
            previous=phasePDF(v,d);
            diffuse=vec3(previous);
            spec=vec3(0);
        }else
#endif
        {
            d=scatter(b,v);
            diffuse=evalBSDF(b,v,d,spec,previous);
        }
        if(previous>0.){
#ifdef PATH_PAYLOAD
            pathBounce=depth+1;
#endif
            found=KansClosestHit(scene,7u,x,EPS,d,1e30,0u,hit);
            // A camera/continuation ray may see a non-caster. Analytic
            // light visibility on the same direction uses the shadow mask.
            float limit=found?hit.t:1e30;
            if(found&&(surfaces[hit.geometry].data.w&1u)==0u){
                limit=uintBitsToFloat(kansPayload.value.a.z);
                bool blocked=limit<1e30;
                if(!blocked&&counts.w!=0)
                    local+=
#ifdef PATH_FOG
                        transmission(x,d,1e25)*
#endif
                        (skyDiffuse*diffuse+b.skyScale*spec)*environment(d)*(1.-mis(skyPDF(d),previous))/previous;
            }
            if(counts.z!=1)
                for(uint j=0;j<counts.y;j++)
                    local+=source(j,layers,b,x,v,false,d,limit,diffuse,spec,previous);
        }
        vec3 contribution=throughput*local;
        if(depth>0&&options.x>0.)contribution*=min(1.,options.x/max(1e-9,luminance(contribution)));
        sum+=contribution;
        if(previous<=0.)break;
        skyWeight=throughput*(skyDiffuse*diffuse+b.skyScale*spec)/previous;
        throughput*=(diffuse+spec)/previous;
        if(depth>=2){
            float survive=clamp(max(throughput.x,max(throughput.y,throughput.z)),.05,.95);
            if(random01()>=survive)break;
            throughput/=survive;
            skyWeight/=survive;
        }
    }
    return sum;
}
void main(){
    ivec2 pixel=ivec2(gl_GlobalInvocationID.xy),size=imageSize(history);
    if(any(greaterThanEqual(pixel,size)))return;
    vec3 total=samples.x==0?vec3(0):imageLoad(history,pixel).rgb;
    for(uint i=0;i<samples.y;i++){
        rng=pcg(pcg(uint(pixel.y*size.x+pixel.x)^samples.w)^pcg(samples.x+i));
        vec2 ndc=(vec2(pixel)+vec2(random01(),random01()))*2./vec2(size)-1.;
        vec4 a=invVP*vec4(ndc,0,1),b=invVP*vec4(ndc,1,1);
        vec3 origin=a.xyz/a.w;
#ifdef PATH_FOG
        vec3 direction=normalize(b.xyz/b.w-origin);
        origin-=direction*dot(origin-f.eye.xyz,direction);
        total+=trace(origin,direction);
#else
        total+=trace(origin,normalize(b.xyz/b.w-origin));
#endif
    }
    float count=float(samples.x+samples.y);
    imageStore(history,pixel,vec4(total,count));
    imageStore(hdr,pixel,vec4(clamp(total/count,0.,32736.),1));
}
#endif
)"
