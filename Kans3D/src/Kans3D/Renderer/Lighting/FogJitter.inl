R"(
// A reset or animated light can expose a single frame indefinitely. Keep
// that frame's primary quadrature node at the centre, including for splats.
vec3 fogOffset(uint frame,ivec3 cell) {
    uvec3 v=uvec3(cell)*uvec3(1597334677u,3812015801u,2798796415u)+frame*747796405u;
    uint h=(v.x^v.y^v.z)*2891336453u; h=(h^(h>>16))*2246822519u;
    uvec3 midpoint=2u*(uvec3(h,h>>10,h>>20)&1023u)+1u;
    return vec3(frame==1024u ? uvec3(1024) : midpoint)/2048.;
}
)"
