R"glsl(
vec3 sampleVectorField(int g,vec3 p,bvec3 repeatAxis){
vec3 loBounds=meshStatic(g,0).xyz,hiBounds=meshStatic(g,1).xyz;
vec3 dimensions=meshStatic(g,2).xyz,extent=hiBounds-loBounds;
if(any(isnan(p))||any(isinf(p))||any(isnan(dimensions))||any(isinf(dimensions))||
any(lessThan(dimensions,vec3(2)))||any(greaterThan(dimensions,vec3(128)))||
any(notEqual(dimensions,floor(dimensions)))||any(isnan(extent))||any(isinf(extent))||
any(lessThanEqual(extent,vec3(0))))return vec3(0);
ivec3 res=ivec3(dimensions);
vec3 uv;
for(int a=0;a<3;++a){
if(!repeatAxis[a]&&p[a]<=loBounds[a])uv[a]=0;
else if(!repeatAxis[a]&&p[a]>=hiBounds[a])uv[a]=1;
else{
float coordinate=(p[a]-loBounds[a])/extent[a];
if(isnan(coordinate)||isinf(coordinate))return vec3(0);
uv[a]=repeatAxis[a]?fract(coordinate):clamp(coordinate,0.0,1.0);
}}
vec3 grid=uv*vec3(res-1),f=clamp(fract(grid),0.0,1.0);
ivec3 lo=clamp(ivec3(floor(grid)),ivec3(0),res-1),hi=min(lo+1,res-1);vec3 value=vec3(0);
for(int z=0;z<2;++z)for(int y=0;y<2;++y)for(int x=0;x<2;++x){
ivec3 cell=ivec3(x!=0?hi.x:lo.x,y!=0?hi.y:lo.y,z!=0?hi.z:lo.z);
value+=meshStatic(g,3+cell.x+res.x*(cell.y+res.y*cell.z)).xyz*
(x!=0?f.x:1-f.x)*(y!=0?f.y:1-f.y)*(z!=0?f.z:1-f.z);}
return value;}
)glsl"
