R"(
#if defined(PATH_SUBSURFACE) && !defined(KANS_CDF)
vec3 skinVertex(uint k,uint i){
    KansGeometry g=sections[k];
    vec3 p=read3(g.positions,KansVertex(g,i)*g.normalStride/4);
    return (surfaces[k].model*vec4(p,1)).xyz;
}
vec3 boundaryNormal(uint k,uint i,vec3 outward){
    vec3 a=skinVertex(k,i);
    vec3 n=cross(skinVertex(k,i+1)-a,skinVertex(k,i+2)-a);
    return dot(n,n)>1e-30?normalize(n)*(dot(n,outward)<0.?-1.:1.):outward;
}
vec3 turnDirection(vec3 d,float g){
    float u=random01();
    float z=abs(g)<.001?2.*u-1.:
        clamp((1.+g*g-square((1.-g*g)/(1.-g+2.*g*u)))/(2.*g),-1.,1.);
    float phi=2.*PI*random01();
    return frame(d)*vec3(sqrt(max(0.,1.-z*z))*vec2(cos(phi),sin(phi)),z);
}
bool subsurface(KansRayHit h,inout vec3 x,vec3 v,inout BSDF b,inout vec3 beta){
    uint k=h.geometry,i=h.primitive*3u;
    if((surfaces[k].data.y>>31)==0u)return true;
    KansStandardMaterial row=kans_Materials[pathMaterial(k)];
    KansStandardParameters p=row.Parameters;
    if(p.SubsurfaceWeight<=0.||p.TransmissionEnabled>=.5||b.metal>=1.)return true;
    vec3 a=skinVertex(k,i),e=skinVertex(k,i+1)-a,fEdge=skinVertex(k,i+2)-a;
    vec3 plane=cross(e,fEdge);
    vec2 uvWeights=vec2(dot(cross(x-a,fEdge),plane),dot(cross(e,x-a),plane))/max(1e-30,dot(plane,plane));
    vec2 uv=coords(k,i,vec3(1.-uvWeights.x-uvWeights.y,uvWeights));
    float w=clamp(p.SubsurfaceWeight*TEX(row.Coverage.x,uv).r,0.,1.);
    vec3 radius=clamp(p.SubsurfaceRadius,0.,1.)*clamp(p.SubsurfaceScale,.0001,1.);
    if(w<=0.||max(radius.x,max(radius.y,radius.z))<1e-6)return true;
    float chance=.75*w*(1.-b.metal);
    if(random01()>=chance){
        beta/=1.-chance;
        localDiffuse=1.-w;
        return true;
    }
    vec3 n=boundaryNormal(k,i,v);
    vec3 m=normalize(v+visible(b.n,v,b.alpha));
    vec3 d=refract(-v,m,1./1.4);
    if(!(dot(d,n)<0.))d=refract(-v,n,1./1.4);
    vec3 color=clamp(b.base,0.,1.);
    float g=clamp(p.SubsurfaceAnisotropy,-.9,.9);
    // Inverse thick-slab response for GGX entry (IOR 1.4), HG scattering
    // and a diffuse exit. Fit log absorption with the 512-event fallback.
    float z=-log(1.-g);
    vec3 c=max(color,vec3(.05));
    vec3 low=1./(c+.08),high=1./(1.01-c);
    vec3 a0=-.571279+c*(-2.200943-1.789090*c)+.070364*low-.042409*high;
    vec3 a1=.055433+c*(-1.995652+2.425266*c)+.085377*low+.006091*high;
    vec3 a2=.019396+c*(.317710-.205241*c)-.022548*low-.006676*high;
    vec3 albedo=clamp(1.-(1.-c)*exp(a0+z*(a1+z*a2-1.)),0.,1.)*(color/c);
    vec3 sigma=1./max(radius,vec3(.000001));
    vec3 weight=vec3(1);
    vec3 pos=x;
    uint owner=surfaces[k].data.w>>1;
    uint ownerMask=8u<<(owner%5u);
    // A missing first boundary returns local colour. Later misses are free
    // flights. At the cap return remaining throughput at the entry plane.
    exitPlane=n;
    for(int eventIndex=0;eventIndex<512;++eventIndex){
        // Balance the three exponential proposals, including the discrete exit probability.
        vec3 prob=weight/dot(weight,vec3(1));
        float u=random01();
        float rate=u<prob.x?sigma.x:u<prob.x+prob.y?sigma.y:sigma.z;
        float flight=-log(1.-random01())/rate;
        rayQueryEXT q;
        rayQueryInitializeEXT(q,scene,gl_RayFlagsNoOpaqueEXT,ownerMask,pos,eventIndex==0?1e-6:0.,d,eventIndex==0?1e30:flight);
        while(rayQueryProceedEXT(q)){
            if(rayQueryGetIntersectionInstanceCustomIndexEXT(q,false)==owner)
                rayQueryConfirmIntersectionEXT(q);
        }
        bool hit=rayQueryGetIntersectionTypeEXT(q,true)!=gl_RayQueryCommittedIntersectionNoneEXT;
        if(!hit && eventIndex==0){
            weight=color;
            break;
        }
        float t=hit?rayQueryGetIntersectionTEXT(q,true):flight;
        vec3 density=exp(-sigma*min(t,flight));
        if(hit && t<=flight){
            weight*=density/max(1e-30,dot(prob,density));
            x=pos+d*t;
            uint section=records[owner].z+rayQueryGetIntersectionGeometryIndexEXT(q,true);
            uint first=3u*rayQueryGetIntersectionPrimitiveIndexEXT(q,true);
            vec2 uvw=rayQueryGetIntersectionBarycentricsEXT(q,true);
            exitPlane=boundaryNormal(section,first,d);
            vec3 shading=surfaceAt(section,first,vec3(1.-uvw.x-uvw.y,uvw),exitPlane,x).n;
            n=dot(shading,exitPlane)>0.?shading:exitPlane;
            // The allowed hemisphere contains (1 + cos tilt)/2 of the
            // projected cosine lobe. Restore its integral after clipping.
            weight*=2./(1.+dot(n,exitPlane));
            break;
        }
        density*=sigma;
        weight*=albedo*density/max(1e-30,dot(prob,density));
        float peak=max(weight.x,max(weight.y,weight.z));
        if(!(peak>0.))return false;
        if(eventIndex>=5){
            float survival=clamp(peak,.05,.995);
            if(random01()>=survival)return false;
            weight/=survival;
        }
        pos+=d*flight;
        d=turnDirection(d,g);
    }
    b.base=weight*(w*(1.-b.metal)*b.transmission*(1.-.04*b.coat)/chance)*(1.-b.f0);
    b.n=n;
    b.metal=-1.;
    b.coat=0.;
    return true;
}
#endif
)"
