R"(
// Explicitly disabling accumulation selects the centre node for media and splats.
vec3 fogOffset(uint frame,ivec3 cell) {
    // A per-cell phase scrambles a 3D additive recurrence (R3). Odd steps
    // on the 10-bit lattice visit every stratum before the frame index wraps.
    uvec3 v=uvec3(cell)*uvec3(1597334677u,3812015801u,2798796415u);
    uint h=(v.x^v.y^v.z)*2891336453u; h=(h^(h>>16))*2246822519u;
    uvec3 sampleIndex=uvec3(h,h>>10,h>>20)+frame*uvec3(839u,687u,563u);
    uvec3 midpoint=2u*(sampleIndex&1023u)+1u;
    return vec3(frame==1024u ? uvec3(1024) : midpoint)/2048.;
}
)"
