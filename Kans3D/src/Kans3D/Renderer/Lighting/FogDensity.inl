R"(
const float noisePeak=2.;
const float heightFloor=-40., heightCeiling=12.;
float globalNoise(vec3 p){
    return f.noise.z>0 ? mix(1.0,textureLod(densityNoise,p*f.noise.x+f.scroll.xyz,0).r*noisePeak,f.noise.y) : 1;
}
float volumeDensity(int i,vec3 p,float n){
    vec3 q=(volumes[i].worldToLocal*vec4(p,1)).xyz*2;
    float edge=volumes[i].shapeFalloff.x>0.5 ? length(q) : max(abs(q.x),max(abs(q.y),abs(q.z)));
    float fade=volumes[i].shapeFalloff.y>0 ? clamp((1-edge)/volumes[i].shapeFalloff.y,0,1) : float(edge<=1);
    vec4 vn=volumes[i].noise;
    float volumeNoise=vn.z<0 ? n : vn.z>0 ? mix(1.0,textureLod(densityNoise,p*vn.x+volumes[i].scroll.xyz,0).r*noisePeak,vn.y) : 1;
    return volumes[i].albedoDensity.w*fade*volumeNoise;
}
)"
